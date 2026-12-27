// dsp/safety_limiter.h - End-of-chain stereo-linked hearing & speaker safety limiter.
//
// SPDX-License-Identifier: MIT
//
// Signal chain per stereo sample (zero dynamic allocations, RT-safe):
//   1. Bit-exact IEEE-754 finite guard & extreme spike clamp (immune to /fp:fast, -ffast-math)
//   2. Stereo ~12 Hz first-order DC blocker (per-channel, state-guarded)
//   3. Short lookahead (~1.5 ms) stereo-linked brickwall peak limiter (-1.0 dBFS ceiling)
//      using an O(1) fixed-size monotonic max deque + zero-overshoot safety floor
//   4. Gentle stereo-linked sustained-RMS guard (-9 dBFS threshold, 4:1 ratio, 250ms/600ms)
//      to prevent painful sustained full-scale overload while leaving transients transparent
//   5. Final bit-exact finite guard & hard clamp at -1.0 dBFS (0.8912509f)

#ifndef MPC_DSP_SAFETY_LIMITER_H
#define MPC_DSP_SAFETY_LIMITER_H

#include "math.h"
#include <cmath>
#include <cstdint>
#include <cstring>

namespace mpc {
namespace dsp {

class StereoSafetyLimiter
{
public:
    static constexpr float  kPeakCeiling    = 0.8912509f; // -1.0 dBFS
    static constexpr double kLookaheadSec   = 0.0015;     // 1.5 ms lookahead
    static constexpr float  kDcCutoffHz     = 12.0f;      // 12 Hz DC blocker
    static constexpr float  kRmsThreshold   = 0.3548134f; // -9.0 dBFS sustained RMS guard
    static constexpr float  kRmsRatioSlope  = 0.75f;      // 4:1 compression above RMS threshold
    static constexpr float  kRmsMinGain     = 0.25f;      // Max -12 dB gentle sustained RMS pull-down
    static constexpr int    kMaxLookahead   = 512;        // Supports full 1.5 ms up to 341 kHz
    static constexpr int    kRingSize       = 1024;       // Power of two > kMaxLookahead + 1
    static constexpr int    kRingMask       = kRingSize - 1;

    static int computeLookaheadSamples(double sampleRate) noexcept
    {
        const double safeSr = (isFiniteDouble(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 768000.0)
            ? sampleRate : 44100.0;
        const int samps = (int)std::lround(kLookaheadSec * safeSr);
        return clamp(samps, 1, kMaxLookahead);
    }

    static double computeLatencySeconds(double sampleRate) noexcept
    {
        const double safeSr = (isFiniteDouble(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 768000.0)
            ? sampleRate : 44100.0;
        return (double)computeLookaheadSamples(safeSr) / safeSr;
    }

    StereoSafetyLimiter() { prepare(44100.0); }

    void prepare(double sampleRate) noexcept
    {
        const double safeSr = (isFiniteDouble(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 768000.0)
            ? sampleRate : 44100.0;
        sr_ = safeSr;
        lookahead_ = computeLookaheadSamples(safeSr);

        dcR_ = sanitizeClamp(std::exp(-kTwoPi * kDcCutoffHz / (float)safeSr), 0.90f, 0.9995f);

        // Peak attack reaches >99.3% within lookahead window; 80 ms smooth release.
        peakAttackAlpha_  = sanitizeClamp(1.0f - std::exp(-5.0f / (float)lookahead_), 0.01f, 1.0f);
        peakReleaseAlpha_ = sanitizeClamp(1.0f - std::exp(-1.0f / (0.080f * (float)safeSr)), 1.0e-5f, 1.0f);

        // Sustained RMS guard: 300 ms power integration, 250 ms attack, 600 ms release.
        rmsAlpha_        = sanitizeClamp(1.0f - std::exp(-1.0f / (0.300f * (float)safeSr)), 1.0e-5f, 1.0f);
        rmsAttackAlpha_  = sanitizeClamp(1.0f - std::exp(-1.0f / (0.250f * (float)safeSr)), 1.0e-5f, 1.0f);
        rmsReleaseAlpha_ = sanitizeClamp(1.0f - std::exp(-1.0f / (0.600f * (float)safeSr)), 1.0e-5f, 1.0f);

        reset();
    }

    void reset() noexcept
    {
        std::memset(delayL_, 0, sizeof(delayL_));
        std::memset(delayR_, 0, sizeof(delayR_));
        writePos_      = 0;
        dequeHead_     = 0;
        dequeTail_     = 0;
        dequeCount_    = 0;
        sampleCounter_ = 0;

        dcX1L_ = dcY1L_ = 0.0f;
        dcX1R_ = dcY1R_ = 0.0f;

        peakGain_ = 1.0f;
        rmsPower_ = 0.0f;
        rmsGain_  = 1.0f;
    }

    int latencySamples() const noexcept { return lookahead_; }
    double latencySeconds() const noexcept { return (double)lookahead_ / sr_; }
    float currentPeakGain() const noexcept { return peakGain_; }
    float currentRmsGain() const noexcept { return rmsGain_; }

    inline void processSample(float& ioL, float& ioR) noexcept
    {
        // 1. Bit-exact IEEE-754 finite guard & extreme input clamp
        const float xL = sanitizeClamp(ioL, -64.0f, 64.0f);
        const float xR = sanitizeClamp(ioR, -64.0f, 64.0f);

        // 2. Stereo DC blocker (~12 Hz)
        const float cL = flushDenormal(sanitizeClamp(xL - dcX1L_ + dcR_ * dcY1L_, -64.0f, 64.0f));
        dcX1L_ = xL;
        dcY1L_ = cL;

        const float cR = flushDenormal(sanitizeClamp(xR - dcX1R_ + dcR_ * dcY1R_, -64.0f, 64.0f));
        dcX1R_ = xR;
        dcY1R_ = cR;

        // 3. Lookahead delay line (exact latency = lookahead_ samples)
        delayL_[writePos_] = cL;
        delayR_[writePos_] = cR;
        const int readPos = (writePos_ - lookahead_) & kRingMask;
        const float dL = delayL_[readPos];
        const float dR = delayR_[readPos];
        writePos_ = (writePos_ + 1) & kRingMask;

        // O(1) sliding-window stereo peak max across [t - lookahead_ .. t]
        const float instPeak = std::fmax(std::fabs(cL), std::fabs(cR));
        const uint64_t t = sampleCounter_++;

        while (dequeCount_ > 0)
        {
            const int backIdx = (dequeTail_ - 1) & kRingMask;
            if (deque_[backIdx].peak <= instPeak)
            {
                dequeTail_ = backIdx;
                --dequeCount_;
            }
            else
            {
                break;
            }
        }
        if (dequeCount_ < kRingSize)
        {
            deque_[dequeTail_] = { t, instPeak };
            dequeTail_ = (dequeTail_ + 1) & kRingMask;
            ++dequeCount_;
        }
        while (dequeCount_ > 0 && deque_[dequeHead_].idx + (uint64_t)lookahead_ < t)
        {
            dequeHead_ = (dequeHead_ + 1) & kRingMask;
            --dequeCount_;
        }

        const float winPeak = (dequeCount_ > 0) ? deque_[dequeHead_].peak : instPeak;
        const float targetPeakGain = (winPeak > kPeakCeiling) ? (kPeakCeiling / winPeak) : 1.0f;
        const float pAlpha = (targetPeakGain < peakGain_) ? peakAttackAlpha_ : peakReleaseAlpha_;
        peakGain_ = safeClamp(peakGain_ + pAlpha * (targetPeakGain - peakGain_), 0.0f, 1.0f, 1.0f);

        // Zero-overshoot brickwall check on exiting delayed sample (stereo-linked)
        const float delayedPeak = std::fmax(std::fabs(dL), std::fabs(dR));
        const float hardGain = (delayedPeak > kPeakCeiling) ? (kPeakCeiling / delayedPeak) : 1.0f;
        if (hardGain < peakGain_) peakGain_ = hardGain;

        const float pL = dL * peakGain_;
        const float pR = dR * peakGain_;

        // 4. Gentle stereo-linked sustained-RMS guard
        const float instPow = std::fmax(pL * pL, pR * pR);
        rmsPower_ = flushDenormal(sanitizeClamp(rmsPower_ + rmsAlpha_ * (instPow - rmsPower_), 0.0f, 4.0f));
        const float rms = std::sqrt(rmsPower_);
        float targetRmsGain = 1.0f;
        if (rms > kRmsThreshold)
        {
            targetRmsGain = safeClamp(std::pow(kRmsThreshold / rms, kRmsRatioSlope), kRmsMinGain, 1.0f, 1.0f);
        }
        const float rAlpha = (targetRmsGain < rmsGain_) ? rmsAttackAlpha_ : rmsReleaseAlpha_;
        rmsGain_ = safeClamp(rmsGain_ + rAlpha * (targetRmsGain - rmsGain_), kRmsMinGain, 1.0f, 1.0f);

        // 5. Final bit-exact finite guard & brickwall hard clamp at -1.0 dBFS
        ioL = sanitizeClamp(pL * rmsGain_, -kPeakCeiling, kPeakCeiling);
        ioR = sanitizeClamp(pR * rmsGain_, -kPeakCeiling, kPeakCeiling);
    }

    void processBlock(float* L, float* R, int numFrames) noexcept
    {
        if (!L || !R || numFrames <= 0) return;
        for (int i = 0; i < numFrames; ++i)
            processSample(L[i], R[i]);
    }

private:
    struct PeakEntry
    {
        uint64_t idx = 0;
        float    peak = 0.0f;
    };

    double sr_ = 44100.0;
    int    lookahead_ = 66;
    float  dcR_ = 0.9983f;
    float  peakAttackAlpha_  = 0.073f;
    float  peakReleaseAlpha_ = 0.00028f;
    float  rmsAlpha_         = 0.000075f;
    float  rmsAttackAlpha_   = 0.00009f;
    float  rmsReleaseAlpha_  = 0.000038f;

    float     delayL_[kRingSize] = {};
    float     delayR_[kRingSize] = {};
    PeakEntry deque_[kRingSize]  = {};
    int       writePos_   = 0;
    int       dequeHead_  = 0;
    int       dequeTail_  = 0;
    int       dequeCount_ = 0;
    uint64_t  sampleCounter_ = 0;

    float dcX1L_ = 0.0f, dcY1L_ = 0.0f;
    float dcX1R_ = 0.0f, dcY1R_ = 0.0f;

    float peakGain_ = 1.0f;
    float rmsPower_ = 0.0f;
    float rmsGain_  = 1.0f;
};

} // namespace dsp
} // namespace mpc

#endif // MPC_DSP_SAFETY_LIMITER_H
