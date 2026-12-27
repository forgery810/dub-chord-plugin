// dsp/math.h - small numeric helpers shared by the other dsp headers.
//
// SPDX-License-Identifier: MIT
//
// Usage (for an AI coding agent writing MPC plugins):
//   #include "dsp/math.h"
//   using namespace mpc::dsp;
//   float g = dbToGain(-6.0f);            // 0.501
//   float y = fastTanh(x * drive);        // cheap saturation, |y| < 1
//   float v = lerp(a, b, 0.25f);          // a + (b - a) * t
//   float c = clamp(v, 0.0f, 1.0f);
//   float s = msToSamples(10.0f, sr);     // 441 at 44.1 kHz
//   x = flushDenormal(x);                 // keep feedback paths cheap (the framework also
//                                         // sets FTZ around process(); this is belt-and-braces)
// Everything here is constexpr/inline, allocation free and safe on the audio thread.

#ifndef MPC_DSP_MATH_H
#define MPC_DSP_MATH_H

#include <cmath>
#include <cstdint>
#include <cstring>

namespace mpc {
namespace dsp {

constexpr float kPi      = 3.14159265358979323846f;
constexpr float kTwoPi   = 6.28318530717958647692f;
constexpr float kHalfPi  = 1.57079632679489661923f;
constexpr float kSqrt2   = 1.41421356237309504880f;
constexpr float kInvSqrt2 = 0.70710678118654752440f;

// ---------------------------------------------------------------------------
// Bit-exact IEEE-754 finite guards (immune to /fp:fast and -ffast-math)
// ---------------------------------------------------------------------------
inline uint32_t floatToBitsExact(float x) noexcept
{
    uint32_t bits = 0;
    std::memcpy(&bits, &x, sizeof(bits));
#if defined(__clang__) || defined(__GNUC__)
    // Zero-overhead register barrier: prevents -ffast-math / -ffinite-math-only
    // from propagating nnan/ninf assumptions past bitcast and eliding the exponent mask.
    __asm__("" : "+r"(bits));
#else
    const volatile uint32_t vbits = bits;
    bits = vbits;
#endif
    return bits;
}

inline uint64_t doubleToBitsExact(double x) noexcept
{
    uint64_t bits = 0;
    std::memcpy(&bits, &x, sizeof(bits));
#if defined(__clang__) || defined(__GNUC__)
    __asm__("" : "+r"(bits));
#else
    const volatile uint64_t vbits = bits;
    bits = vbits;
#endif
    return bits;
}

inline bool isFiniteFloat(float x) noexcept
{
    return (floatToBitsExact(x) & 0x7F800000u) != 0x7F800000u;
}

inline bool isFiniteDouble(double x) noexcept
{
    return (doubleToBitsExact(x) & 0x7FF0000000000000ULL) != 0x7FF0000000000000ULL;
}

// Replace NaN/inf with 0 using bit-exact exponent inspection.
inline float sanitize(float x) noexcept { return isFiniteFloat(x) ? x : 0.0f; }
inline double sanitize(double x) noexcept { return isFiniteDouble(x) ? x : 0.0; }
inline bool isBad(float x) noexcept { return !isFiniteFloat(x); }
inline bool isBad(double x) noexcept { return !isFiniteDouble(x); }

// Finite-safe clamp: non-finite values map to fallback (default lo) instead of passing NaN through.
inline float safeClamp(float v, float lo, float hi, float fallback) noexcept
{
    if (!isFiniteFloat(v)) return fallback;
    return v < lo ? lo : (v > hi ? hi : v);
}
inline float sanitizeClamp(float v, float lo, float hi) noexcept
{
    if (!isFiniteFloat(v)) return 0.0f < lo ? lo : (0.0f > hi ? hi : 0.0f);
    return v < lo ? lo : (v > hi ? hi : v);
}
inline double sanitizeClampDouble(double v, double lo, double hi) noexcept
{
    if (!isFiniteDouble(v)) return 0.0 < lo ? lo : (0.0 > hi ? hi : 0.0);
    return v < lo ? lo : (v > hi ? hi : v);
}

// ---------------------------------------------------------------------------
// Ranges
// ---------------------------------------------------------------------------
template <typename T> constexpr T clamp(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }
template <typename T> constexpr T lerp(T a, T b, T t) { return a + (b - a) * t; }
template <typename T> constexpr T sign(T v) { return v > T(0) ? T(1) : (v < T(0) ? T(-1) : T(0)); }
template <typename T> constexpr T sq(T v) { return v * v; }

// Map t in [0,1] to [lo,hi] and back.
inline float mapRange(float t, float lo, float hi) { return lo + (hi - lo) * t; }
inline float unmapRange(float v, float lo, float hi) { return hi == lo ? 0.0f : (v - lo) / (hi - lo); }

// Wrap a phase strictly to [0,1). Safe for NaN, +-Inf, tiny negatives, and huge magnitudes.
inline float wrapPhase(float p) noexcept
{
    if (!isFiniteFloat(p)) return 0.0f;
    // Use double reduction so tiny negatives (-1e-9f) and large values stay exact in [0, 1).
    double d = (double)p;
    d -= std::floor(d);
    if (!isFiniteDouble(d) || d < 0.0 || d >= 1.0) return 0.0f;
    const float out = (float)d;
    return (out >= 1.0f || out < 0.0f) ? 0.0f : out;
}

// ---------------------------------------------------------------------------
// Decibels, gain, pitch
// ---------------------------------------------------------------------------
inline float dbToGain(float db)
{
    const float d = sanitizeClamp(db, -144.0f, 48.0f);
    return std::pow(10.0f, d * 0.05f);
}
inline float gainToDb(float gain, float floorDb = -120.0f)
{
    if (!isFiniteFloat(gain) || gain <= 1.0e-6f) return floorDb;
    return 20.0f * std::log10(gain);
}
// 1 semitone = 2^(1/12).
inline float semitonesToRatio(float semitones)
{
    const float s = sanitizeClamp(semitones, -120.0f, 120.0f);
    return std::pow(2.0f, s * (1.0f / 12.0f));
}
inline float centsToRatio(float cents)
{
    const float c = sanitizeClamp(cents, -12000.0f, 12000.0f);
    return std::pow(2.0f, c * (1.0f / 1200.0f));
}
inline float hzToMidi(float hz, float a4 = 440.0f)
{
    if (!isFiniteFloat(hz) || hz <= 0.0f || !isFiniteFloat(a4) || a4 <= 0.0f) return 69.0f;
    return 69.0f + 12.0f * std::log2(hz / a4);
}
inline float midiToHz(float note, float a4 = 440.0f)
{
    const float n = sanitizeClamp(note, -24.0f, 150.0f);
    const float ref = safeClamp(a4, 20.0f, 2000.0f, 440.0f);
    return ref * std::pow(2.0f, (n - 69.0f) * (1.0f / 12.0f));
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
inline float msToSamples(float ms, double sampleRate)
{
    if (!isFiniteFloat(ms) || !isFiniteDouble(sampleRate) || sampleRate <= 0.0) return 0.0f;
    return ms * 0.001f * (float)sampleRate;
}
inline float samplesToMs(float samples, double sampleRate)
{
    if (!isFiniteFloat(samples) || !isFiniteDouble(sampleRate) || sampleRate <= 0.0) return 0.0f;
    return samples * 1000.0f / (float)sampleRate;
}

// One-pole coefficient that reaches ~63% of a step in `ms`. y += c * (target - y).
inline float onePoleCoeff(float ms, double sampleRate)
{
    if (!isFiniteFloat(ms) || ms <= 0.0f || !isFiniteDouble(sampleRate) || sampleRate <= 0.0) return 1.0f;
    const float denom = ms * 0.001f * (float)sampleRate;
    if (denom <= 1.0e-6f) return 1.0f;
    return sanitizeClamp(1.0f - std::exp(-1.0f / denom), 0.0f, 1.0f);
}

// ---------------------------------------------------------------------------
// Saturation
// ---------------------------------------------------------------------------
// Padé-style tanh approximation; max error ~1e-3 in [-3,3], clamps to +-1 beyond.
// Safe against NaN (returns 0) and +-Inf (returns +-1).
inline float fastTanh(float x) noexcept
{
    const uint32_t bits = floatToBitsExact(x);
    if ((bits & 0x7F800000u) == 0x7F800000u)
    {
        // Mantissa == 0 means +-Inf -> preserve sign saturation; mantissa != 0 means NaN -> 0.
        if ((bits & 0x007FFFFFu) == 0u)
            return (bits & 0x80000000u) ? -1.0f : 1.0f;
        return 0.0f;
    }
    if (x > 4.97f) return 1.0f;
    if (x < -4.97f) return -1.0f;
    const float x2 = x * x;
    const float a = x * (135135.0f + x2 * (17325.0f + x2 * (378.0f + x2)));
    const float b = 135135.0f + x2 * (62370.0f + x2 * (3150.0f + x2 * 28.0f));
    return a / b;
}
// Cubic soft clip: linear-ish near 0, saturates at +-1 for |x| >= 1.5.
inline float softClip(float x) noexcept
{
    if (!isFiniteFloat(x)) return 0.0f;
    if (x >= 1.5f) return 1.0f;
    if (x <= -1.5f) return -1.0f;
    return x - (4.0f / 27.0f) * x * x * x;
}
inline float hardClip(float x, float limit = 1.0f) noexcept
{
    const float lim = (isFiniteFloat(limit) && limit >= 0.0f) ? limit : 1.0f;
    return sanitizeClamp(x, -lim, lim);
}

// ---------------------------------------------------------------------------
// Denormals / NaN safety
// ---------------------------------------------------------------------------
// Add to filter/delay feedback paths to prevent subnormal CPU spikes and NaN/Inf latch-up.
inline float flushDenormal(float x) noexcept
{
    const uint32_t exp = floatToBitsExact(x) & 0x7F800000u;
    // Clear NaN/+-Inf (exp == 0x7F800000), subnormals (exp == 0), and tiny values (< 2^-49 ~ 1.8e-15).
    if (exp == 0x7F800000u || exp < (78u << 23)) return 0.0f;
    return x;
}

// ---------------------------------------------------------------------------
// Panning: equal-power. pan in [-1, 1].
// ---------------------------------------------------------------------------
inline void equalPowerPan(float pan, float& gainL, float& gainR)
{
    const float t = (clamp(pan, -1.0f, 1.0f) + 1.0f) * 0.25f * kPi; // 0..pi/2
    gainL = std::cos(t);
    gainR = std::sin(t);
}

// Fast sine for phase in [0,1) (parabolic approximation, ~1% THD; fine for LFOs).
inline float fastSin01(float phase)
{
    float x = 1.0f - 2.0f * wrapPhase(phase);   // 1..-1 so that phase 0.25 -> +1
    return 4.0f * x * (1.0f - std::fabs(x));    // parabola, peak +-1 at x = +-0.5
}

} // namespace dsp
} // namespace mpc

#endif // MPC_DSP_MATH_H
