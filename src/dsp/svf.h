// dsp/svf.h - Cytomic / Andy Simper topology-preserving state variable filter.
//
// SPDX-License-Identifier: MIT
//
// Stable under fast cutoff modulation (envelopes, LFOs), 12 dB/oct, self-oscillates
// near resonance 1.0. This is the filter to use inside synth voices.
//
// Usage:
//   mpc::dsp::SVF filt;
//   prepare(): filt.setSampleRate(sr);
//   per block (or every N samples when modulating):
//              filt.set(cutoffHz, resonance01);      // one tan() per call
//              filt.setDrive(1.0f .. 10.0f);          // optional input saturation
//   per sample:
//              y = filt.process(x, mpc::dsp::SVF::Mode::Lowpass);
//      or      filt.processAll(x, lp, bp, hp);        // all outputs at once
//   filt.reset() in reset().
// For stereo use two instances. No allocation.

#ifndef MPC_DSP_SVF_H
#define MPC_DSP_SVF_H

#include <cmath>
#include "math.h"

namespace mpc {
namespace dsp {

class SVF
{
public:
    enum class Mode { Lowpass = 0, Bandpass, Highpass, Notch, Peak };

    void setSampleRate(double sr)
    {
        const double safeSr = (isFiniteDouble(sr) && sr >= 8000.0 && sr <= 768000.0) ? sr : 44100.0;
        sr_ = (float)safeSr;
        nyq_ = 0.45f * sr_;
        if (nyq_ > 20000.0f) nyq_ = 20000.0f;
    }

    // cutoff in Hz, resonance 0..1 (0 = flat ~Q 0.5, 0.96 = near self-oscillation, strictly bounded).
    void set(float cutoffHz, float resonance)
    {
        cutoffHz = safeClamp(cutoffHz, 5.0f, nyq_, 1000.0f);
        resonance = safeClamp(resonance, 0.0f, 0.96f, 0.0f);
        g_ = std::tan(kPi * cutoffHz / sr_);
        if (!isFiniteFloat(g_) || g_ < 0.0f) g_ = 0.0f;
        k_ = 2.0f - 1.94f * resonance;              // k = 1/Q; 2 -> Q 0.5, >= 0.138 -> bounded peak Q
        a1_ = 1.0f / (1.0f + g_ * (g_ + k_));
        a2_ = g_ * a1_;
        a3_ = g_ * a2_;
    }
    // drive >= 1. Values above 1 saturate the input with a tanh curve.
    void setDrive(float drive) { drive_ = safeClamp(drive, 1.0f, 16.0f, 1.0f); }

    void copyCoeffsFrom(const SVF& other)
    {
        sr_ = other.sr_; nyq_ = other.nyq_;
        g_ = other.g_; k_ = other.k_;
        a1_ = other.a1_; a2_ = other.a2_; a3_ = other.a3_;
        drive_ = other.drive_;
    }

    void reset() { ic1eq_ = ic2eq_ = 0.0f; }

    // Compute lp/bp/hp in one go (notch = x - k*bp, peak = lp - hp).
    void processAll(float x, float& lp, float& bp, float& hp)
    {
        x = sanitizeClamp(x, -32.0f, 32.0f);
        if (drive_ > 1.0f)
        {
            const float denom = fastTanh(drive_);
            x = (denom > 1.0e-5f) ? (fastTanh(x * drive_) / denom) : fastTanh(x);
        }
        const float v3 = x - ic2eq_;
        const float v1 = a1_ * ic1eq_ + a2_ * v3;
        const float v2 = ic2eq_ + a2_ * ic1eq_ + a3_ * v3;
        const float next1 = 2.0f * v1 - ic1eq_;
        const float next2 = 2.0f * v2 - ic2eq_;
        if (!isFiniteFloat(next1) || !isFiniteFloat(next2))
        {
            ic1eq_ = 0.0f;
            ic2eq_ = 0.0f;
            lp = bp = hp = 0.0f;
            return;
        }
        ic1eq_ = flushDenormal(clamp(next1, -16.0f, 16.0f));
        ic2eq_ = flushDenormal(clamp(next2, -16.0f, 16.0f));
        lp = sanitizeClamp(v2, -16.0f, 16.0f);
        bp = sanitizeClamp(v1, -16.0f, 16.0f);
        hp = sanitizeClamp(x - k_ * v1 - v2, -16.0f, 16.0f);
    }

    float process(float x, Mode mode)
    {
        float lp, bp, hp;
        processAll(x, lp, bp, hp);
        switch (mode)
        {
            case Mode::Lowpass:  return lp;
            case Mode::Bandpass: return bp;
            case Mode::Highpass: return hp;
            case Mode::Notch:    return lp + hp;
            case Mode::Peak:     return lp - hp;
        }
        return lp;
    }

    // Convenience: mode as an int matching a choiceParam {"LP","BP","HP","Notch"}.
    float process(float x, int modeIndex) { return process(x, (Mode)clamp(modeIndex, 0, 4)); }

private:
    float sr_ = 44100.0f, nyq_ = 21609.0f;
    float g_ = 0.1f, k_ = 1.0f, a1_ = 1.0f, a2_ = 0.0f, a3_ = 0.0f;
    float ic1eq_ = 0.0f, ic2eq_ = 0.0f;
    float drive_ = 1.0f;
};

} // namespace dsp
} // namespace mpc

#endif // MPC_DSP_SVF_H
