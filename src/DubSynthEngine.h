// DubSynthEngine.h - DUB-01 Dub Techno Chord Synthesizer DSP Engine & Presets.
//
// SPDX-License-Identifier: MIT
//
// Matches the MPC Dub Synth (DUB-01) architecture 1:1:
//   1. 8-Voice Polyphonic Chord / Unison Stack Generator (4 Stereo-Spread Morphing
//      FM/PWM Oscillators + -1 Oct Sub Osc + Envelope-Gated PinkDust/Vinyl/TapeHiss)
//   2. Pre-Filter Non-Linear Waveshaper (Tape / TubeFold / BitCrush + Bias + 10Hz DC Block + 1/sqrt(drive) Comp)
//   3. Dual Filter Engine (24dB/oct ZDF Resonant Transistor Ladder LP + Parallel 12dB/oct Formant BP)
//   4. Full-Duration Convex Swell & Snappy Stab ADSR Envelopes (1ms .. 8000ms) + 3 Async Free LFOs
//   5. Integrated Dub FX Matrix: BBD Stereo Chorus -> Stereo Tape Delay (180Hz HP, LP Damp, Wow/Flutter,
//      >100% self-oscillating feedback) -> Dark 4-Tank FDN Plate/Hall Reverb with Delay-to-Reverb Cross-Send.

#ifndef DUB_SYNTH_ENGINE_H
#define DUB_SYNTH_ENGINE_H

#include "dsp/delay_line.h"
#include "dsp/math.h"
#include "dsp/midi_cc.h"
#include "dsp/noise.h"
#include "dsp/onepole.h"
#include "dsp/oscillator.h"
#include "dsp/safety_limiter.h"
#include "dsp/smoother.h"
#include "dsp/svf.h"
#include "dsp/tempo.h"
#include "dsp/voice.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace dubsynth {

using namespace mpc::dsp;

constexpr int kNumStabVoices = 8;  // 8 polyphonic voices (32 main oscs + 8 sub oscs)
constexpr int kChordNotes    = 4;  // 4 chord/unison tones per voice
constexpr int kControlRate   = 8;  // 8-sample control-rate filter/pitch update

enum ParamIndex : int
{
    // --- Parameter 0: Master Volume ---
    kMaster = 0,

    // --- Page 1: MAIN (4 Macros + Chord/Osc + Pre-Filter Shaper + Ladder LP) ---
    kMacroSubmerge,  // Scales LP Cutoff down, Reverb Wet up, Delay Damping down
    kMacroDubThrow,  // Spikes Delay Send & Feedback for dub echo throws
    kMacroDetDrift,  // Scales Voice Detune, Analog Drift, and Wow/Flutter
    kMacroSatGrit,   // Scales WS Drive, Filter Drive, and Noise Level

    kChordType,      // Unison, Min 7th, Min 9th, Min 11th, Sus2, Sus4, Min Triad, Custom
    kChordSpread,    // Close, Open 1 (+12 v2), Open 2 (+12 v2,3), Wide (+12 v2,4)
    kOscWave,        // Continuous morph: 0% Tri -> 50% Saw -> 100% Pulse
    kFmAmount,       // 2:1 / 3:1 metallic sine FM transient injection (0..100%)

    kWsType,         // Tape, TubeFold, BitCrush
    kWsDrive,        // Pre-filter waveshaper drive (1.0 .. 20.0)
    kCutoff,         // Filter 1 (24dB Ladder LP) cutoff (40 .. 12000 Hz)
    kResonance,      // Filter 1 resonance (0 .. 95%)

    kEnvToCutoff,    // Filter Env -> Cutoff (-100 .. +100%)

    // --- Page 2: CHORD/WS ---
    kVoiceDetune,    // Symmetrical 4-voice pitch spread (0 .. 50 cents)
    kAnalogDrift,    // Slow random-walk pitch drift (±12 ct) & random phase on note-on (0..100%)
    kStereoWidth,    // Pans chord voices 1-4 across L60, L20, R20, R60 (0..100%)
    kSubLevel,       // -1 Octave sub oscillator level (0..100%)

    kSubWave,        // Sub waveform: Sine / Square
    kNoiseType,      // PinkDust, Vinyl, TapeHiss
    kNoiseLevel,     // Envelope-gated texture noise level (0..100%)
    kRandomMod,      // Note-on S&H varying Cutoff, Pan, and Delay Send per hit (0..100%)

    kWsBias,         // Pre-shaper DC bias (-0.50 .. +0.50)
    kWsMix,          // Pre-filter shaper dry/wet mix (0..100%)
    kFilterDrive,    // Ladder filter internal input drive (0 .. 12 dB)
    kResoGrit,       // Resonance feedback asymmetry, self-FM & grit texture (0..100%)

    kCustomSt1,      // Custom chord voice 1 semitones (-12 .. +24 st)
    kCustomSt2,      // Custom chord voice 2 semitones (-12 .. +24 st)
    kCustomSt3,      // Custom chord voice 3 semitones (-12 .. +24 st)
    kCustomSt4,      // Custom chord voice 4 semitones (-12 .. +24 st)

    // --- Page 3: FILT/ENV ---
    kBpCutoff,       // Filter 2 (12dB Band-Pass) cutoff (150 .. 4000 Hz)
    kBpResonance,    // Filter 2 resonance (0 .. 95%)
    kBpMix,          // Filter 2 parallel formant mix (0 .. 100%)
    kLfo1ToCutoff,   // Free LFO 1 (0.03 Hz) -> LP Cutoff depth (0 .. 100%)

    kLfo1Rate,       // Free LFO 1 rate (0.01 .. 1.0 Hz, def 0.03 Hz)
    kLfo2ToPanDet,   // Free LFO 2 (0.07 Hz) -> Stereo Pan & Detune depth (0 .. 100%)
    kLfo2Rate,       // Free LFO 2 rate (0.01 .. 1.0 Hz, def 0.07 Hz)
    kLfo3ToDelay,    // Free LFO 3 (0.11 Hz) -> Tape Delay Wow & Flutter (0 .. 100%)

    kAmpAtk,         // Amp Attack (1 .. 8000 ms, def 2 ms)
    kAmpDec,         // Amp Decay (10 .. 8000 ms, def 220 ms)
    kAmpSust,        // Amp Sustain (0 .. 100%, def 0%)
    kAmpRel,         // Amp Release (10 .. 8000 ms, def 120 ms)

    kFiltAtk,        // Filter Attack (1 .. 8000 ms, def 5 ms)
    kFiltDec,        // Filter Decay (10 .. 8000 ms, def 180 ms)
    kFiltSust,       // Filter Sustain (0 .. 100%, def 0%)
    kFiltRel,        // Filter Release (10 .. 8000 ms, def 100 ms)

    // --- Page 4: DUB FX ---
    kChorusMix,      // BBD Stereo Chorus mix (0 .. 100%)
    kDelaySync,      // Free ms / Tempo Sync
    kDelayTimeL,     // Left delay time (10 .. 1500 ms)
    kDelayTimeR,     // Right delay time (10 .. 1500 ms)

    kDelayDivL,      // Left synced division (def 1/8)
    kDelayDivR,      // Right synced division (def 1/8D = 3/16 dotted)
    kDelayFeedback,  // Tape delay feedback (0 .. 105%, >100% self-oscillates smoothly)
    kDelayDamping,   // In-loop low-pass filter (800 .. 6000 Hz)

    kDelayMix,       // Tape delay wet level (0 .. 100%)
    kWowFlutter,     // Tape wow & flutter depth (0 .. 100%)
    kDelayToReverb,  // Cross-send from Tape Delay taps into Dark Reverb (0 .. 100%)

    kReverbMix,      // Dark Reverb wet level (0 .. 100%)
    kReverbDecay,    // Reverb decay time (1.5 .. 8.0 s)
    kReverbDamp,     // Reverb high-frequency damping (0 .. 100%)

    // --- PWM Controls ---
    kPwmDepth,       // Pulse width modulation LFO depth (0 .. 100%)
    kEnvToPwm,       // Filter/Mod Envelope -> Pulse Width (-100 .. +100%)

    // --- High-Pass Filter & Analog Slop ---
    kHpCutoff,       // 12dB/oct State-Variable High-Pass cutoff (20 .. 1200 Hz)
    kAnalogSlop,     // Voice component tolerances, VCO slew, thermal drift & CV bleed (0 .. 100%)

    // --- Per-Stage Gain Staging Trims (-12.0 .. +6.0 dB) ---
    kStage1Gain,     // Stage 1 (Osc + Sub + Noise) Gain Trim
    kStage2Gain,     // Stage 2 (Pre-Filter Shaper) Gain Trim
    kStage3Gain,     // Stage 3 (Filter Engine) Gain Trim
    kStage4Gain,     // Stage 4 (Envelopes / VCA Bus) Gain Trim
    kStage5Gain,     // Stage 5 (Dub FX Matrix) Gain Trim
    kLfoToMorph,     // Free LFO 2 -> Wave Morph depth (0..100%)

    // --- Desktop DAW Textures & Oversampling ---
    kChordStrum,     // Chord note stagger / humanize strum (0 .. 65 ms)
    kNoiseMode,      // Noise routing: Gate (0), Bed (1), Duck (2)
    kOversample,     // 1x Eco (0) / 2x HQ Oversampling on Shaper + Filter (1)
    kLfo1Mode,       // LFO 1 mode: Free (0), Sync (1), S&H Groove (2)
    kLfo1Div,        // LFO 1 synced division: 1/16 .. 1 Bar
    kDelayPhase,     // In-loop 4-stage stereo allpass phaser smear (0 .. 100%)
    kReverbType,     // Reverb engine: Plate (0) / Dub Spring (1)

    kNumParams
};

// Extra VST3-only parameter IDs for Program Change & MIDI Controller mapping
enum ExtraParamID : uint32_t
{
    kParamProgram   = 1000,
    kParamPitchBend = 1001,
    kParamSustain   = 1002,
    kParamModWheel  = 1003
};

struct ParamSpec
{
    enum class Kind { Float, Int, Bool, Choice };

    Kind kind = Kind::Float;
    std::string id;
    std::string name;
    std::string unit;
    float min = 0.0f;
    float max = 1.0f;
    float def = 0.0f;
    float skew = 1.0f;
    bool  logarithmic = false;
    int   decimals = 2;
    std::vector<std::string> choices;

    int stepCount() const
    {
        switch (kind)
        {
            case Kind::Bool:   return 1;
            case Kind::Choice: return choices.size() >= 2 ? (int)choices.size() - 1 : 0;
            case Kind::Int:    return (int)std::lround(max - min);
            default:           return 0;
        }
    }

    float toPlain(float norm) const
    {
        if (!isFiniteFloat(norm)) return def;
        norm = clamp(norm, 0.0f, 1.0f);
        switch (kind)
        {
            case Kind::Bool:
                return norm >= 0.5f ? 1.0f : 0.0f;
            case Kind::Choice:
            {
                int n = (int)choices.size();
                if (n < 2) return 0.0f;
                return (float)clamp((int)std::lround(norm * (float)(n - 1)), 0, n - 1);
            }
            case Kind::Int:
                return std::round(min + norm * (max - min));
            case Kind::Float:
            default:
                if (logarithmic && min > 0.0f && max > 0.0f)
                    return min * std::pow(max / min, norm);
                if (skew != 1.0f)
                    return min + (max - min) * std::pow(norm, 1.0f / skew);
                return min + (max - min) * norm;
        }
    }

    float toNormalised(float plain) const
    {
        if (!isFiniteFloat(plain)) plain = def;
        switch (kind)
        {
            case Kind::Bool:
                return plain >= 0.5f ? 1.0f : 0.0f;
            case Kind::Choice:
            {
                int n = (int)choices.size();
                if (n < 2) return 0.0f;
                return clamp(plain / (float)(n - 1), 0.0f, 1.0f);
            }
            case Kind::Int:
            case Kind::Float:
            default:
            {
                if (max == min) return 0.0f;
                plain = clamp(plain, std::fmin(min, max), std::fmax(min, max));
                if (kind == Kind::Float && logarithmic && min > 0.0f && max > 0.0f)
                    return clamp(std::log(plain / min) / std::log(max / min), 0.0f, 1.0f);
                float lin = (plain - min) / (max - min);
                if (kind == Kind::Float && skew != 1.0f)
                    return clamp(std::pow(lin, skew), 0.0f, 1.0f);
                return clamp(lin, 0.0f, 1.0f);
            }
        }
    }

    std::string display(float plain) const
    {
        char buf[64];
        switch (kind)
        {
            case Kind::Bool:
                return plain >= 0.5f ? "On" : "Off";
            case Kind::Choice:
            {
                int i = clamp((int)std::lround(plain), 0, (int)choices.size() - 1);
                return choices.empty() ? std::string() : choices[(size_t)i];
            }
            case Kind::Int:
            {
                int iv = (int)std::lround(plain);
                if (min < 0.0f && iv > 0)
                    std::snprintf(buf, sizeof(buf), "+%d", iv);
                else
                    std::snprintf(buf, sizeof(buf), "%d", iv);
                return buf;
            }
            case Kind::Float:
            default:
            {
                std::snprintf(buf, sizeof(buf), "%.*f", decimals, (double)plain);
                if (buf[0] == '-')
                {
                    bool allZero = true;
                    for (const char* q = buf + 1; *q; ++q)
                        if (*q != '0' && *q != '.') { allZero = false; break; }
                    if (allZero) return std::string(buf + 1);
                }
                return buf;
            }
        }
    }

    std::string displayWithUnit(float plain) const
    {
        std::string s = display(plain);
        if (!unit.empty() && kind != Kind::Choice && kind != Kind::Bool)
        {
            s += " ";
            s += unit;
        }
        return s;
    }
};

inline ParamSpec floatParam(const char* id, const char* name, float min, float max, float def,
                            const char* unit = "", int decimals = 2, float skew = 1.0f)
{
    ParamSpec p;
    p.kind = ParamSpec::Kind::Float;
    p.id = id; p.name = name; p.unit = unit;
    p.min = min; p.max = max; p.def = def;
    p.decimals = decimals; p.skew = skew;
    return p;
}

inline ParamSpec logParam(const char* id, const char* name, float min, float max, float def,
                          const char* unit = "", int decimals = 1)
{
    ParamSpec p = floatParam(id, name, min, max, def, unit, decimals);
    p.logarithmic = true;
    return p;
}

inline ParamSpec intParam(const char* id, const char* name, int min, int max, int def, const char* unit = "")
{
    ParamSpec p;
    p.kind = ParamSpec::Kind::Int;
    p.id = id; p.name = name; p.unit = unit;
    p.min = (float)min; p.max = (float)max; p.def = (float)def;
    p.decimals = 0;
    return p;
}

inline ParamSpec choiceParam(const char* id, const char* name, std::vector<std::string> choices, int def = 0)
{
    ParamSpec p;
    p.kind = ParamSpec::Kind::Choice;
    p.id = id; p.name = name;
    p.choices = std::move(choices);
    p.min = 0.0f;
    p.max = (float)(p.choices.empty() ? 0 : p.choices.size() - 1);
    p.def = (float)def;
    return p;
}

struct PresetProgram
{
    std::string name;
    std::vector<float> plainValues;
};

struct SynthMidiEvent
{
    int sampleOffset = 0;
    uint8_t data[3] = {0, 0, 0};

    uint8_t status()  const { return data[0] & 0xF0; }
    bool isNoteOn()   const { return status() == 0x90 && data[2] != 0; }
    bool isNoteOff()  const { return status() == 0x80 || (status() == 0x90 && data[2] == 0); }
    bool isController() const { return status() == 0xB0; }
    bool isPitchBend()  const { return status() == 0xE0; }
    bool isAftertouch() const { return status() == 0xD0; }
    int note()     const { return data[1]; }
    int velocity() const { return data[2]; }
    int controller() const { return data[1]; }
    int controllerValue() const { return data[2]; }
    int pitchBend() const { return (data[1] | (data[2] << 7)) - 8192; }
    bool isAllNotesOff() const { return isController() && (data[1] == 123 || data[1] == 120); }
};

// ---------------------------------------------------------------------------
// 2x Polyphase Half-Band IIR Up/Downsampler (Branch A & B ~60dB rejection)
// ---------------------------------------------------------------------------
struct HalfBand2x
{
    struct Ap
    {
        float x1 = 0.0f, y1 = 0.0f;
        void reset() { x1 = y1 = 0.0f; }
        inline float process(float x, float c)
        {
            x = sanitizeClamp(x, -32.0f, 32.0f);
            const float y = c * (x - y1) + x1;
            if (!isFiniteFloat(y)) { reset(); return 0.0f; }
            x1 = x;
            y1 = flushDenormal(clamp(y, -32.0f, 32.0f));
            return y1;
        }
    };

    Ap uA1, uA2, uB1, uB2;
    Ap dA1, dA2, dB1, dB2;

    void reset()
    {
        uA1.reset(); uA2.reset(); uB1.reset(); uB2.reset();
        dA1.reset(); dA2.reset(); dB1.reset(); dB2.reset();
    }

    inline void upsample(float x, float& out0, float& out1)
    {
        out0 = uA2.process(uA1.process(x, 0.0798664262f), 0.5453536510f);
        out1 = uB2.process(uB1.process(x, 0.2838293449f), 0.8344118915f);
    }

    inline float downsample(float in0, float in1)
    {
        const float a = dA2.process(dA1.process(in1, 0.0798664262f), 0.5453536510f);
        const float b = dB2.process(dB1.process(in0, 0.2838293449f), 0.8344118915f);
        return 0.5f * (a + b);
    }
};

// ---------------------------------------------------------------------------
// 24 dB/oct Zero-Delay-Feedback (TPT) Resonant Transistor Ladder Low-Pass
// ---------------------------------------------------------------------------
class LadderLP24
{
public:
    void setSampleRate(double sr, bool doReset = true)
    {
        const double safeSr = (isFiniteDouble(sr) && sr >= 8000.0 && sr <= 768000.0) ? sr : 44100.0;
        sr_ = (float)safeSr;
        nyq_ = std::min(18000.0f, 0.42f * sr_);
        const float gTop = std::tan(kPi * nyq_ / sr_);
        gMax_ = clamp(gTop / (1.0f + gTop), 0.05f, 0.85f);
        if (doReset) reset();
    }

    void reset()
    {
        s_[0] = s_[1] = s_[2] = s_[3] = 0.0f;
    }

    void set(float cutoffHz, float reso01, float driveGain)
    {
        cutoffHz = safeClamp(cutoffHz, 20.0f, nyq_, 1000.0f);
        reso01 = safeClamp(reso01, 0.0f, 0.95f, 0.0f);
        drive_ = safeClamp(driveGain, 1.0f, 6.0f, 1.0f);
        invDriveNorm_ = (1.0f / std::pow(drive_, 0.65f)) * (1.0f / (1.0f + 0.35f * reso01 * reso01));

        const float g = std::tan(kPi * cutoffHz / sr_);
        G_ = sanitizeClamp(g / (1.0f + g), 0.0005f, gMax_);
        G2_ = G_ * G_;
        G3_ = G2_ * G_;
        G4_ = G2_ * G2_;
        k_ = 3.85f * reso01;
        alpha_ = 1.0f / (1.0f + k_ * G4_);
    }

    void copyCoeffsFrom(const LadderLP24& o)
    {
        sr_ = o.sr_; nyq_ = o.nyq_; gMax_ = o.gMax_;
        G_ = o.G_; G2_ = o.G2_; G3_ = o.G3_; G4_ = o.G4_;
        k_ = o.k_; alpha_ = o.alpha_;
        drive_ = o.drive_; invDriveNorm_ = o.invDriveNorm_;
    }

    float process(float x, float cvBleed = 0.0f, float resoGrit = 0.0f)
    {
        x = sanitizeClamp(x, -32.0f, 32.0f);
        cvBleed = sanitizeClamp(cvBleed, -0.45f, 0.45f);
        resoGrit = sanitizeClamp(resoGrit, 0.0f, 1.0f);

        const float S = sanitizeClamp(G3_ * s_[0] + G2_ * s_[1] + G_ * s_[2] + s_[3], -8.0f, 8.0f);
        const float selfFm = resoGrit * (0.18f * S + 0.10f * fastTanh(S) * std::fabs(S));
        const float totalMod = cvBleed + selfFm;

        float gEff = G_;
        float alpha = alpha_;
        float fbS = S;
        if (std::fabs(totalMod) > 1.0e-5f)
        {
            gEff = clamp(G_ * clamp(1.0f + totalMod, 0.50f, 1.50f), 0.001f, gMax_);
            const float g2 = gEff * gEff;
            const float g3 = g2 * gEff;
            const float g4 = g2 * g2;
            alpha = 1.0f / (1.0f + k_ * g4);
            fbS = sanitizeClamp(g3 * s_[0] + g2 * s_[1] + gEff * s_[2] + s_[3], -8.0f, 8.0f);
        }

        const float xSat = fastTanh(x * drive_) * invDriveNorm_;
        float fbNl = fastTanh(fbS);
        if (resoGrit > 0.001f)
        {
            const float sd = clamp(fbS * (1.0f + 1.5f * resoGrit), -4.0f, 4.0f);
            // Gate asymmetry DC offset to zero at silence and keep feedback strictly bounded.
            const float envGate = fastTanh(sd * sd * 2.0f);
            const float asym = fastTanh(sd + 0.34f * resoGrit * sd * sd) - 0.12f * resoGrit * envGate;
            const float foldAmt = clamp(sd * sd - 0.4f, 0.0f, 1.0f);
            const float fold = fastTanh(asym - 0.16f * resoGrit * fastTanh(sd) * foldAmt);
            fbNl = lerp(fbNl, fold, resoGrit);
        }

        const float u = (xSat - k_ * fbNl) * alpha;
        float v = u;
        for (int i = 0; i < 4; ++i)
        {
            float y = gEff * (v - s_[i]) + s_[i];
            if (i == 1 && resoGrit > 0.001f)
            {
                y = fastTanh(y * (1.0f + 0.35f * resoGrit)) * (1.0f / (1.0f + 0.22f * resoGrit));
            }
            const float nextS = 2.0f * y - s_[i];
            if (!isFiniteFloat(nextS))
            {
                reset();
                return 0.0f;
            }
            s_[i] = flushDenormal(clamp(nextS, -8.0f, 8.0f));
            v = y;
        }
        return sanitizeClamp(v, -8.0f, 8.0f);
    }

private:
    float sr_ = 44100.0f, nyq_ = 18000.0f, gMax_ = 0.78f;
    float G_ = 0.1f, G2_ = 0.01f, G3_ = 0.001f, G4_ = 0.0001f;
    float k_ = 0.0f, alpha_ = 1.0f;
    float drive_ = 1.0f, invDriveNorm_ = 1.0f;
    float s_[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

// ---------------------------------------------------------------------------
// 10 Hz First-Order DC Blocker
// ---------------------------------------------------------------------------
struct TenHzDCBlocker
{
    float r = 0.9985f;
    float x1 = 0.0f, y1 = 0.0f;

    void setSampleRate(double sr, bool doReset = true)
    {
        const double safeSr = (isFiniteDouble(sr) && sr >= 8000.0) ? sr : 44100.0;
        r = sanitizeClamp(1.0f - (kTwoPi * 10.0f / (float)safeSr), 0.95f, 0.9997f);
        if (doReset) reset();
    }
    void reset() { x1 = y1 = 0.0f; }
    float process(float x)
    {
        x = sanitizeClamp(x, -32.0f, 32.0f);
        const float y = x - x1 + r * y1;
        if (!isFiniteFloat(y)) { reset(); return 0.0f; }
        x1 = x;
        y1 = flushDenormal(clamp(y, -32.0f, 32.0f));
        return y1;
    }
};

// ---------------------------------------------------------------------------
// Morphable Band-Limited Osc (Tri -> Saw -> Pulse) with FM Phase Modulation
// ---------------------------------------------------------------------------
struct MorphFmOsc
{
    float sr = 44100.0f;
    float phase = 0.0f;
    float inc = 440.0f / 44100.0f;
    float fmPhase = 0.0f;
    float fmInc = 880.0f / 44100.0f;
    float triState = 0.0f;
    float prevPm = 0.0f;

    void setSampleRate(double sampleRate)
    {
        sr = (isFiniteDouble(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 768000.0)
            ? (float)sampleRate : 44100.0f;
    }

    void resetPhase(float p01)
    {
        phase = wrapPhase(p01);
        fmPhase = wrapPhase(p01 * 2.0f);
        triState = phase < 0.5f ? 4.0f * phase - 1.0f : 3.0f - 4.0f * phase;
        prevPm = 0.0f;
    }

    void setFrequency(float hz, float fmRatio)
    {
        const float maxHz = std::min(18000.0f, 0.45f * sr);
        const float safeHz = safeClamp(hz, 1.0f, maxHz, 220.0f);
        const float safeRatio = safeClamp(fmRatio, 0.25f, 8.0f, 2.0f);
        inc = sanitizeClamp(safeHz / sr, 0.00001f, 0.45f);
        fmInc = sanitizeClamp(std::min(safeHz * safeRatio, maxHz) / sr, 0.00001f, 0.45f);
    }

    static float polyBlep(float t, float dt)
    {
        if (dt <= 0.0f) return 0.0f;
        if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
        if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
        return 0.0f;
    }

    float process(float morph01, float fmAmt, float pwmMod, float pwmActivity)
    {
        morph01     = sanitizeClamp(morph01, 0.0f, 1.0f);
        fmAmt       = sanitizeClamp(fmAmt, 0.0f, 1.0f);
        pwmMod      = sanitizeClamp(pwmMod, -0.8f, 0.8f);
        pwmActivity = sanitizeClamp(pwmActivity, 0.0f, 1.0f);

        float pm = 0.0f;
        if (fmAmt > 0.001f)
        {
            pm = WavetableSine::lookup(fmPhase) * (fmAmt * 0.42f);
            fmPhase = wrapPhase(fmPhase + fmInc);
        }
        float dPm = pm - prevPm;
        if (dPm > 0.5f) dPm -= 1.0f;
        else if (dPm < -0.5f) dPm += 1.0f;
        prevPm = pm;

        const float effInc = clamp(std::fabs(inc + dPm), 0.00001f, 0.45f);
        const float t = wrapPhase(phase + pm);
        float saw = 2.0f * t - 1.0f - polyBlep(t, effInc);

        const float morphPulseBlend = (morph01 > 0.5f) ? ((morph01 - 0.5f) * 2.0f) : 0.0f;
        const float basePw = lerp(0.5f, 0.22f, morphPulseBlend);
        const float pw = clamp(basePw + pwmMod, 0.06f, 0.94f);

        float pulse = 0.0f;
        if (morph01 > 0.5f || pwmActivity > 0.001f)
        {
            pulse = (t < pw ? 1.0f : -1.0f);
            pulse += polyBlep(t, effInc);
            pulse -= polyBlep(wrapPhase(t + 1.0f - pw), effInc);
        }

        float out;
        if (morph01 <= 0.5f)
        {
            const float tri = (t < 0.5f ? 4.0f * t - 1.0f : 3.0f - 4.0f * t);
            const float blend = morph01 * 2.0f;
            out = lerp(tri, saw, blend);
        }
        else
        {
            out = lerp(saw, pulse, morphPulseBlend);
        }

        if (pwmActivity > 0.001f && morphPulseBlend < 0.75f)
        {
            const float extraPulse = clamp(pwmActivity * (0.75f - morphPulseBlend), 0.0f, 0.75f);
            out = lerp(out, pulse, extraPulse);
        }

        phase = wrapPhase(phase + inc);
        return sanitizeClamp(out, -2.0f, 2.0f);
    }
};

// ---------------------------------------------------------------------------
// Custom ADSR with Full-Duration Convex Attack Swell (up to 8000 ms)
// ---------------------------------------------------------------------------
class DubADSR
{
public:
    enum class Stage { Idle = 0, Attack, Decay, Sustain, Release };

    void setSampleRate(double sr)
    {
        sr_ = (isFiniteDouble(sr) && sr >= 8000.0 && sr <= 768000.0) ? (float)sr : 44100.0f;
        coeffsValid_ = false;
        set(attackMs_, decayMs_, sustain_, releaseMs_);
    }

    void set(float attackMs, float decayMs, float sustain, float releaseMs)
    {
        attackMs  = safeClamp(attackMs, 0.5f, 30000.0f, 2.0f);
        decayMs   = safeClamp(decayMs, 1.0f, 30000.0f, 220.0f);
        releaseMs = safeClamp(releaseMs, 1.0f, 30000.0f, 120.0f);
        const float sustClamped = safeClamp(sustain, 0.0f, 1.0f, 0.0f);
        if (coeffsValid_ &&
            attackMs == attackMs_ &&
            decayMs == decayMs_ &&
            sustClamped == sustain_ &&
            releaseMs == releaseMs_)
        {
            return;
        }

        attackMs_  = attackMs;
        decayMs_   = decayMs;
        sustain_   = sustClamped;
        releaseMs_ = releaseMs;
        coeffsValid_ = true;

        const float atkSamples = std::max(1.0f, attackMs_ * 0.001f * sr_);
        attackInc_ = 1.0f / atkSamples;
        attackCurveBlend_ = clamp((attackMs_ - 10.0f) / 40.0f, 0.0f, 1.0f);

        decayCoef_   = expCoef(decayMs_,   kDecayRatio);
        decayBase_   = (sustain_ - kDecayRatio) * (1.0f - decayCoef_);
        releaseCoef_ = expCoef(releaseMs_, kDecayRatio);
        releaseBase_ = -kDecayRatio * (1.0f - releaseCoef_);
    }

    void noteOn()
    {
        if (stage_ == Stage::Idle || level_ <= 0.0005f)
        {
            attackPhase_ = 0.0f;
            level_ = 0.0f;
        }
        else
        {
            const float inv = (attackCurveBlend_ > 0.5f) ? std::sqrt(clamp(level_, 0.0f, 1.0f)) : level_;
            attackPhase_ = clamp(inv, 0.0f, 0.999f);
        }
        stage_ = Stage::Attack;
    }

    void noteOff()
    {
        if (stage_ != Stage::Idle) stage_ = Stage::Release;
    }

    void reset()
    {
        stage_ = Stage::Idle;
        attackPhase_ = 0.0f;
        level_ = 0.0f;
    }

    bool isActive() const { return stage_ != Stage::Idle; }
    bool isReleasing() const { return stage_ == Stage::Release || stage_ == Stage::Idle; }
    float level() const { return level_; }

    float process()
    {
        switch (stage_)
        {
            case Stage::Idle:
                break;
            case Stage::Attack:
            {
                attackPhase_ += attackInc_;
                if (attackPhase_ >= 1.0f)
                {
                    attackPhase_ = 1.0f;
                    level_ = 1.0f;
                    stage_ = Stage::Decay;
                }
                else
                {
                    const float p2 = attackPhase_ * attackPhase_;
                    const float curved = p2 * (0.35f + 0.65f * attackPhase_);
                    level_ = lerp(attackPhase_, curved, attackCurveBlend_);
                }
                break;
            }
            case Stage::Decay:
                level_ = flushDenormal(decayBase_ + level_ * decayCoef_);
                if (level_ <= sustain_) { level_ = sustain_; stage_ = Stage::Sustain; }
                break;
            case Stage::Sustain:
                level_ = sustain_;
                break;
            case Stage::Release:
                level_ = flushDenormal(releaseBase_ + level_ * releaseCoef_);
                if (level_ <= kSilence) { level_ = 0.0f; stage_ = Stage::Idle; }
                break;
        }
        return level_;
    }

private:
    static constexpr float kDecayRatio = 0.0002f;
    static constexpr float kSilence    = 0.0004f;

    float expCoef(float ms, float targetRatio) const
    {
        const float samples = ms * 0.001f * sr_;
        if (samples < 1.0f) return 0.0f;
        return std::exp(-std::log((1.0f + targetRatio) / targetRatio) / samples);
    }

    float sr_ = 44100.0f;
    float attackMs_ = 2.0f, decayMs_ = 220.0f, sustain_ = 0.0f, releaseMs_ = 120.0f;
    float attackInc_ = 0.01f, attackPhase_ = 0.0f, attackCurveBlend_ = 0.0f;
    float decayCoef_ = 0.0f, decayBase_ = 0.0f, releaseCoef_ = 0.0f, releaseBase_ = 0.0f;
    Stage stage_ = Stage::Idle;
    float level_ = 0.0f;
    bool coeffsValid_ = false;
};

// ---------------------------------------------------------------------------
// Pre-Filter Non-Linear Waveshaper (Tape / Tube-Fold / Bit-Crush)
// ---------------------------------------------------------------------------
inline float processWaveshaperSample(float x, int wsType, float drive, float bias,
                                     int& crushCount, int crushStep, float& crushHold, float quantSteps)
{
    x = sanitizeClamp(x, -32.0f, 32.0f);
    drive = safeClamp(drive, 1.0f, 20.0f, 1.0f);
    bias = sanitizeClamp(bias, -1.0f, 1.0f);
    crushStep = std::max(1, crushStep);
    quantSteps = safeClamp(quantSteps, 1.0f, 65536.0f, 64.0f);
    const float xb = clamp(x + bias, -32.0f, 32.0f);
    const float gx = drive * xb;
    switch (wsType)
    {
        case 0: // Tape (Soft Asymmetrical)
        {
            const float x2 = clamp(0.15f * xb * xb * drive, 0.0f, 32.0f);
            return fastTanh(gx + x2) - fastTanh(x2);
        }
        case 1: // Tube / Fold
        {
            const float folded = WavetableSine::lookup(0.25f * clamp(gx, -4.0f, 4.0f));
            return folded;
        }
        case 2: // Bit / Sample Crush (S950)
        default:
        {
            if (crushCount <= 0)
            {
                crushCount = crushStep;
                const float driven = fastTanh(gx * 0.45f);
                crushHold = sanitizeClamp(std::round(driven * quantSteps) / quantSteps, -1.0f, 1.0f);
            }
            --crushCount;
            return sanitizeClamp(crushHold, -1.0f, 1.0f);
        }
    }
}

struct EngineParams
{
    float submerge = 0.0f;
    float dubThrow = 0.0f;
    float detDriftMacro = 0.0f;
    float satGritMacro = 0.0f;

    int   chordType = 1;
    int   chordSpread = 1;
    int   customIntervals[4] = {0, 3, 7, 10};
    float oscWaveMorph = 0.5f;
    float fmAmount = 0.15f;
    float pwmDepth01 = 0.0f;
    float envToPwm = 0.0f;

    float voiceDetuneCents = 14.0f;
    float analogDrift01 = 0.35f;
    float stereoWidth01 = 0.75f;
    float subLevel01 = 0.55f;
    int   subWave = 0;

    int   noiseType = 0;
    float noiseLevel01 = 0.22f;
    float randomMod01 = 0.25f;

    int   wsType = 0;
    float wsDrive = 4.5f;
    float wsBias = 0.08f;
    float wsMix = 0.75f;

    float cutoffHz = 680.0f;
    float resonance01 = 0.42f;
    float filterDriveGain = 1.4f;
    float envToCutoff = 0.62f;
    float resoGrit01 = 0.20f;

    float bpCutoffHz = 950.0f;
    float bpReso01 = 0.45f;
    float bpMix01 = 0.28f;
    float hpCutoffHz = 20.0f;
    float analogSlop01 = 0.25f;

    float ampA = 2.0f, ampD = 220.0f, ampS = 0.0f, ampR = 120.0f;
    float fltA = 5.0f, fltD = 180.0f, fltS = 0.0f, fltR = 100.0f;

    float lfo1ModOct = 0.0f;
    float lfo2Mod = 0.0f;
    float lfoToMorph01 = 0.0f;
    float lfo2Phase = 0.0f;
    float pwmLfoPhase = 0.0f;
    float stageGain[5] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    float chordStrumMs = 0.0f;
    int   noiseMode = 0;       // 0: Gate, 1: Bed, 2: Duck
    bool  oversample2x = true; // 1x Eco / 2x HQ
};

struct ChordStabVoice
{
    double sr = 44100.0;
    int slotIdx = 0;
    float rootNote = 60.0f;
    float vel01 = 0.8f;
    int ctrl = 0;

    MorphFmOsc osc[kChordNotes];
    PolyBlepOsc subOsc;

    float driftPhase[kChordNotes] = {0, 0, 0, 0};
    float driftInc[kChordNotes] = {0, 0, 0, 0};
    float driftTarget[kChordNotes] = {0, 0, 0, 0};
    float driftCurrent[kChordNotes] = {0, 0, 0, 0};
    Xorshift32 rng;

    float noteRandom = 0.0f;
    float noteRandomPan = 0.0f;
    float noteRandomSend = 0.0f;

    PinkNoise pink;
    WhiteNoise white;
    OnePoleLP noiseLp;
    OnePoleHP noiseHp;
    float vinylCrack = 0.0f;

    TenHzDCBlocker dcL, dcR;
    int crushCountL = 0, crushCountR = 0;
    float crushHoldL = 0.0f, crushHoldR = 0.0f;

    LadderLP24 ladderL, ladderR;
    SVF bpL, bpR;
    SVF hpL, hpR;
    HalfBand2x hbL, hbR;
    bool voiceOs2x = false;

    // Analog Slop & Voice-Card Component Tolerances
    float voiceCutTrim = 0.0f;
    float voiceResoTrim = 0.0f;
    float voiceEnvTrim = 1.0f;
    float oscGainTrim[kChordNotes] = {1.0f, 1.0f, 1.0f, 1.0f};
    float oscPanTrim[kChordNotes]  = {0.0f, 0.0f, 0.0f, 0.0f};
    float fltDriftPhase = 0.0f, fltDriftInc = 0.0f, fltDriftTarget = 0.0f, fltDriftCurrent = 0.0f;
    float pitchSlewStartCents = 0.0f, pitchSlewEnv = 0.0f, pitchSlewCoef = 0.99f;

    DubADSR ampEnv, filtEnv;

    // 5ms De-click Voice-Steal Crossfade, Lowest-Note Sub Gate, Smooth Poly/Stage Gains & Strum
    int stealSamplesTotal = 220;
    int stealSamplesLeft = 0;
    float stealStartL = 0.0f, stealStartR = 0.0f;
    float lastOutL = 0.0f, lastOutR = 0.0f;
    float subGateSmooth = 1.0f;
    bool  polyInitDone = false;
    float polyGainSmooth = 1.0f;
    float stageGainSmooth[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    int   oscStrumLeft[kChordNotes] = {0, 0, 0, 0};
    float oscStrumGain[kChordNotes] = {1.0f, 1.0f, 1.0f, 1.0f};
    float oscStrumRampInc = 0.01f;

    void setFilterSampleRate(double fltSr, bool doReset)
    {
        dcL.setSampleRate(fltSr, doReset);
        dcR.setSampleRate(fltSr, doReset);
        ladderL.setSampleRate(fltSr, doReset);
        ladderR.setSampleRate(fltSr, doReset);
        bpL.setSampleRate(fltSr);
        bpR.setSampleRate(fltSr);
        hpL.setSampleRate(fltSr);
        hpR.setSampleRate(fltSr);
        if (doReset)
        {
            bpL.reset(); bpR.reset();
            hpL.reset(); hpR.reset();
            hbL.reset(); hbR.reset();
        }
    }

    void prepare(double sampleRate, int idx)
    {
        sr = sampleRate;
        slotIdx = idx;
        const uint32_t seed = (uint32_t)(idx + 1) * 2654435761u + 0x9E3779B9u;
        rng.reseed(seed);
        pink.reseed(seed ^ 0x12345678u);
        white.reseed(seed ^ 0x87654321u);

        for (int k = 0; k < kChordNotes; ++k)
        {
            osc[k].setSampleRate(sr);
            const float rateHz = 0.06f + 0.04f * (float)k + 0.015f * (float)idx;
            driftInc[k] = rateHz / (float)sr;
            driftTarget[k] = rng.nextBipolar();
            driftCurrent[k] = rng.nextBipolar() * 0.5f;
            oscGainTrim[k] = dbToGain(rng.nextBipolar() * 0.8f);
            oscPanTrim[k]  = rng.nextBipolar() * 0.05f;
        }
        subOsc.setSampleRate(sr);

        voiceCutTrim  = rng.nextBipolar() * 0.14f;
        voiceResoTrim = rng.nextBipolar() * 0.06f;
        voiceEnvTrim  = 1.0f + rng.nextBipolar() * 0.12f;
        fltDriftPhase   = rng.nextFloat();
        fltDriftInc     = (0.04f + 0.01f * (float)idx) / (float)sr;
        fltDriftTarget  = rng.nextBipolar();
        fltDriftCurrent = rng.nextBipolar() * 0.5f;
        pitchSlewCoef   = std::exp(-1.0f / std::max(1.0f, msToSamples(4.0f, sr)));
        oscStrumRampInc = 1.0f / std::max(16.0f, msToSamples(3.0f, sr));

        voiceOs2x = true;
        setFilterSampleRate(sr * 2.0, true);
        ampEnv.setSampleRate(sr);
        filtEnv.setSampleRate(sr);

        noiseLp.setCutoff(3800.0f, sr);
        noiseHp.setCutoff(160.0f, sr);

        stealSamplesTotal = std::max(32, (int)std::llround(msToSamples(5.0f, sr)));
        reset();
    }

    void reset()
    {
        ampEnv.reset();
        filtEnv.reset();
        ladderL.reset();
        ladderR.reset();
        bpL.reset();
        bpR.reset();
        hpL.reset();
        hpR.reset();
        dcL.reset();
        dcR.reset();
        hbL.reset();
        hbR.reset();
        pink.reset();
        noiseLp.reset();
        noiseHp.reset();
        vinylCrack = 0.0f;
        pitchSlewEnv = 0.0f;
        stealSamplesLeft = 0;
        lastOutL = lastOutR = 0.0f;
        subGateSmooth = 1.0f;
        polyInitDone = false;
        polyGainSmooth = 1.0f;
        for (int s = 0; s < 4; ++s) stageGainSmooth[s] = 1.0f;
        for (int k = 0; k < kChordNotes; ++k) { oscStrumLeft[k] = 0; oscStrumGain[k] = 1.0f; }
    }

    bool isActive() const { return ampEnv.isActive() || stealSamplesLeft > 0; }

    void start(int midiNote, int velocity, bool stolen, const EngineParams& ep)
    {
        if (ep.oversample2x != voiceOs2x)
        {
            voiceOs2x = ep.oversample2x;
            setFilterSampleRate(voiceOs2x ? sr * 2.0 : sr, true);
        }

        if (stolen && ampEnv.isActive())
        {
            stealSamplesLeft = stealSamplesTotal;
            stealStartL = lastOutL;
            stealStartR = lastOutR;
        }
        else
        {
            stealSamplesLeft = 0;
            ampEnv.reset();
            filtEnv.reset();
            ladderL.reset();
            ladderR.reset();
            bpL.reset();
            bpR.reset();
            hpL.reset();
            hpR.reset();
            dcL.reset();
            dcR.reset();
            hbL.reset();
            hbR.reset();
        }

        rootNote = (float)midiNote;
        vel01 = clamp((float)velocity / 127.0f, 0.0f, 1.0f);
        ctrl = 0;
        subGateSmooth = 1.0f;
        polyInitDone = false;
        for (int s = 0; s < 4; ++s) stageGainSmooth[s] = ep.stageGain[s];

        noteRandom     = rng.nextBipolar();
        noteRandomPan  = rng.nextBipolar();
        noteRandomSend = rng.nextFloat();

        pitchSlewStartCents = noteRandom * 35.0f;
        pitchSlewEnv = 1.0f;

        const bool singleOsc = (ep.chordType == 0 && ep.chordSpread == 0);
        const float strumSamps = (ep.chordStrumMs > 0.2f && !singleOsc)
            ? msToSamples(ep.chordStrumMs, sr)
            : 0.0f;
        for (int k = 0; k < kChordNotes; ++k)
        {
            const float randPhase = ep.analogDrift01 * rng.nextFloat();
            osc[k].resetPhase(randPhase);
            if (strumSamps > 1.0f && k > 0)
            {
                const float jitter = 1.0f + 0.25f * ep.analogSlop01 * rng.nextBipolar();
                oscStrumLeft[k] = std::max(0, (int)std::lround((float)k * strumSamps * jitter));
                oscStrumGain[k] = 0.0f;
            }
            else
            {
                oscStrumLeft[k] = 0;
                oscStrumGain[k] = 1.0f;
            }
        }
        subOsc.resetPhase(0.0f);

        const float envScale = lerp(1.0f, voiceEnvTrim, ep.analogSlop01);
        ampEnv.set(ep.ampA, ep.ampD * envScale, ep.ampS, ep.ampR * envScale);
        filtEnv.set(ep.fltA, ep.fltD * envScale, ep.fltS, ep.fltR * envScale);
        ampEnv.noteOn();
        filtEnv.noteOn();
    }

    void release()
    {
        ampEnv.noteOff();
        filtEnv.noteOff();
    }

    static void getChordSemitones(int chordType, int spread, const int customSt[4], float outSt[4])
    {
        if (chordType == 0)
        {
            for (int k = 0; k < 4; ++k) outSt[k] = 0.0f;
            return;
        }

        static constexpr float kVoicings[6][4] = {
            {0.0f, 3.0f,  7.0f, 10.0f}, // 1: Minor 7th
            {3.0f, 7.0f, 10.0f, 14.0f}, // 2: Minor 9th
            {3.0f, 10.0f, 14.0f, 17.0f},// 3: Minor 11th
            {0.0f, 2.0f,  7.0f, 12.0f}, // 4: Sus2
            {0.0f, 5.0f,  7.0f, 12.0f}, // 5: Sus4
            {0.0f, 3.0f,  7.0f, 12.0f}  // 6: Minor Triad
        };

        if (chordType >= 1 && chordType <= 6)
        {
            for (int k = 0; k < 4; ++k) outSt[k] = kVoicings[chordType - 1][k];
        }
        else
        {
            for (int k = 0; k < 4; ++k) outSt[k] = (float)customSt[k];
        }

        if (spread == 1)      { outSt[1] += 12.0f; }
        else if (spread == 2) { outSt[1] += 12.0f; outSt[2] += 12.0f; }
        else if (spread == 3) { outSt[1] += 12.0f; outSt[3] += 12.0f; }
    }

    inline void processFilterSubsample(float inL, float inR, float& outL, float& outR,
                                       bool useWs, int wsType, float drive, float bias,
                                       int crushStep, float quantSteps, float wsComp, float wsMix,
                                       bool hpActive, float gritBleed, float resoGrit01, float bpMix01,
                                       float sg1, float sg2, float envVelScale,
                                       float& peakWs, float& peakFlt)
    {
        float xL = inL;
        float xR = inR;
        if (useWs)
        {
            const float rawShpL = processWaveshaperSample(xL, wsType, drive, bias,
                                                          crushCountL, crushStep, crushHoldL, quantSteps);
            const float rawShpR = processWaveshaperSample(xR, wsType, drive, bias,
                                                          crushCountR, crushStep, crushHoldR, quantSteps);
            const float shpL = dcL.process(rawShpL) * wsComp * 1.05f;
            const float shpR = dcR.process(rawShpR) * wsComp * 1.05f;
            xL = lerp(xL, shpL, wsMix);
            xR = lerp(xR, shpR, wsMix);
        }
        xL *= sg1;
        xR *= sg1;
        peakWs = std::max(peakWs, std::max(std::fabs(xL), std::fabs(xR)) * envVelScale);

        if (hpActive)
        {
            xL = hpL.process(xL, SVF::Mode::Highpass);
            xR = hpR.process(xR, SVF::Mode::Highpass);
        }

        const float cvBleedL = xL * gritBleed;
        const float cvBleedR = xR * gritBleed;
        float fL = ladderL.process(xL, cvBleedL, resoGrit01);
        float fR = ladderR.process(xR, cvBleedR, resoGrit01);
        if (bpMix01 > 0.001f)
        {
            const float bL = bpL.process(xL, SVF::Mode::Bandpass);
            const float bR = bpR.process(xR, SVF::Mode::Bandpass);
            const float lpAtten = 1.0f - 0.28f * bpMix01;
            fL = fL * lpAtten + bL * bpMix01;
            fR = fR * lpAtten + bR * bpMix01;
        }
        outL = fL * sg2;
        outR = fR * sg2;
        peakFlt = std::max(peakFlt, std::max(std::fabs(outL), std::fabs(outR)) * envVelScale);
    }

    void render(float* dryL, float* dryR, float* sendL, float* sendR, int n,
                const EngineParams& ep, float bendSt,
                bool allowSub = true, float polyGain = 1.0f, float* outStagePeaks = nullptr)
    {
        if (!isActive()) return;

        bool forceCtrl = false;
        if (ep.oversample2x != voiceOs2x)
        {
            voiceOs2x = ep.oversample2x;
            setFilterSampleRate(voiceOs2x ? sr * 2.0 : sr, false);
            forceCtrl = true;
        }

        if (!polyInitDone)
        {
            polyGainSmooth = polyGain;
            polyInitDone = true;
        }

        const float envScale = lerp(1.0f, voiceEnvTrim, ep.analogSlop01);
        ampEnv.set(ep.ampA, ep.ampD * envScale, ep.ampS, ep.ampR * envScale);
        filtEnv.set(ep.fltA, ep.fltD * envScale, ep.fltS, ep.fltR * envScale);
        subOsc.setWave(ep.subWave == 0 ? Wave::Sine : Wave::Square);

        float chordSt[4];
        getChordSemitones(ep.chordType, ep.chordSpread, ep.customIntervals, chordSt);

        const int numActiveOscs = (ep.chordType == 0) ? clamp(ep.chordSpread + 1, 1, kChordNotes) : kChordNotes;
        static constexpr float kDetWeightsTable[4][4] = {
            {  0.0f,   0.0f,   0.0f,  0.0f}, // 1 Osc
            { -0.70f, +0.70f,  0.0f,  0.0f}, // 2 Osc
            { -0.85f,  0.0f,  +0.85f, 0.0f}, // 3 Osc
            { -1.00f, -0.35f, +0.35f, +1.00f} // 4 Osc
        };
        static constexpr float kBasePansTable[4][4] = {
            {  0.0f,   0.0f,   0.0f,  0.0f}, // 1 Osc
            { -0.45f, +0.45f,  0.0f,  0.0f}, // 2 Osc
            { -0.55f,  0.0f,  +0.55f, 0.0f}, // 3 Osc
            { -0.60f, -0.20f, +0.20f, +0.60f} // 4 Osc
        };
        static constexpr float kOscSumScales[4] = { 0.50f, 0.37f, 0.31f, 0.27f };
        const int tblIdx = numActiveOscs - 1;
        const float* detWeights = kDetWeightsTable[tblIdx];
        const float* basePans   = kBasePansTable[tblIdx];
        const float oscSumScale = kOscSumScales[tblIdx];

        float vGainL[4] = {0}, vGainR[4] = {0};
        const float panOffset = noteRandomPan * ep.randomMod01 * 0.25f + ep.lfo2Mod * 0.25f;
        for (int k = 0; k < numActiveOscs; ++k)
        {
            const float p = clamp(basePans[k] * ep.stereoWidth01 + panOffset + oscPanTrim[k] * ep.analogSlop01, -1.0f, 1.0f);
            equalPowerPan(p, vGainL[k], vGainR[k]);
            const float gTrim = lerp(1.0f, oscGainTrim[k], ep.analogSlop01);
            vGainL[k] *= gTrim;
            vGainR[k] *= gTrim;
        }

        // Hoist chunk-constant oscillator LFO lookups above sample loop
        float pwmBaseMod[4] = {0, 0, 0, 0};
        float effMorphArr[4] = {0, 0, 0, 0};
        for (int k = 0; k < numActiveOscs; ++k)
        {
            const float oscPwmLfo = WavetableSine::lookup(ep.pwmLfoPhase + 0.25f * (float)k);
            pwmBaseMod[k] = ep.pwmDepth01 * 0.38f * oscPwmLfo;
            const float morphLfo = WavetableSine::lookup(ep.lfo2Phase + 0.20f * (float)k);
            effMorphArr[k] = clamp(ep.oscWaveMorph + ep.lfoToMorph01 * 0.48f * morphLfo, 0.0f, 1.0f);
        }

        const float drive = clamp(ep.wsDrive, 1.0f, 20.0f);
        const float wsComp = 1.0f / std::pow(drive, 0.55f);
        const int crushStep = (1 + (int)(clamp((drive - 1.0f) / 19.0f, 0.0f, 1.0f) * 11.0f)) * (voiceOs2x ? 2 : 1);
        const float quantSteps = std::pow(2.0f, lerp(12.0f, 5.0f, clamp((drive - 1.0f) / 19.0f, 0.0f, 1.0f)));
        const bool useWs = ep.wsMix > 0.001f;

        const float randCutOct = noteRandom * ep.randomMod01 * 0.75f;
        const float velCutOct  = (vel01 - 0.5f) * 0.7f * std::fabs(ep.envToCutoff);
        const float sendBoost  = clamp(0.85f + noteRandomSend * ep.randomMod01 * 0.25f + ep.dubThrow * 0.95f, 0.0f, 2.2f);
        const float velBase    = (0.45f + 0.55f * vel01);
        const float pwmAct     = clamp(ep.pwmDepth01 * 0.85f + std::fabs(ep.envToPwm) * 0.85f, 0.0f, 1.0f);
        const bool  hpActive   = ep.hpCutoffHz > 21.0f;
        const float subTarget  = allowSub ? 1.0f : 0.0f;
        const float noiseInVoice = (ep.noiseMode == 0) ? ep.noiseLevel01 : 0.0f;
        const float gritBleed  = 0.18f * ep.analogSlop01 + 0.22f * ep.resoGrit01;

        const float polyAlpha = 1.0f - std::exp(-1.0f / (0.012f * (float)sr));
        const float gainAlpha = 1.0f - std::exp(-1.0f / (0.008f * (float)sr));
        float mixComp = 1.0f;
        float peakOsc = 0.0f, peakWs = 0.0f, peakFlt = 0.0f, peakVca = 0.0f;

        for (int i = 0; i < n; ++i)
        {
            const float aEnv = ampEnv.process();
            const float fEnv = filtEnv.process();
            if (!ampEnv.isActive() && stealSamplesLeft <= 0) break;

            pitchSlewEnv *= pitchSlewCoef;
            subGateSmooth += 0.008f * (subTarget - subGateSmooth);
            polyGainSmooth += polyAlpha * (polyGain - polyGainSmooth);
            for (int s = 0; s < 4; ++s)
                stageGainSmooth[s] += gainAlpha * (ep.stageGain[s] - stageGainSmooth[s]);

            if (forceCtrl || (ctrl++ & (kControlRate - 1)) == 0)
            {
                forceCtrl = false;
                const float effDetCents = ep.voiceDetuneCents * (1.0f + 0.25f * ep.lfo2Mod);
                const float slewCents   = pitchSlewStartCents * pitchSlewEnv * ep.analogSlop01;
                const float sagCents    = -8.0f * aEnv * ep.analogSlop01;
                for (int k = 0; k < numActiveOscs; ++k)
                {
                    driftPhase[k] += driftInc[k] * (float)kControlRate;
                    if (driftPhase[k] >= 1.0f)
                    {
                        driftPhase[k] -= 1.0f;
                        driftTarget[k] = rng.nextBipolar();
                    }
                    driftCurrent[k] += 0.02f * (driftTarget[k] - driftCurrent[k]);

                    const float driftCents = driftCurrent[k] * 12.0f * ep.analogDrift01;
                    const float totalCents = detWeights[k] * effDetCents + driftCents + slewCents + sagCents;
                    const float notePitch  = rootNote + chordSt[k] + bendSt + totalCents * 0.01f;
                    const float hz         = clamp(midiToHz(notePitch), 18.0f, 15000.0f);
                    const float fmRatio    = (k & 1) ? 3.0f : 2.0f;
                    osc[k].setFrequency(hz, fmRatio);
                }

                const float subHz = clamp(midiToHz(rootNote - 12.0f + bendSt + (slewCents + sagCents) * 0.01f), 16.0f, 2000.0f);
                subOsc.setFrequency(subHz);

                // Per-voice slow filter thermal drift random walk (±22 cents * analogSlop01)
                fltDriftPhase += fltDriftInc * (float)kControlRate;
                if (fltDriftPhase >= 1.0f)
                {
                    fltDriftPhase -= 1.0f;
                    fltDriftTarget = rng.nextBipolar();
                }
                fltDriftCurrent += 0.02f * (fltDriftTarget - fltDriftCurrent);
                const float fltDriftOct = (fltDriftCurrent * 22.0f * ep.analogSlop01) / 1200.0f;

                const float envOct   = ep.envToCutoff * 5.5f * fEnv;
                const float totalOct = sanitizeClamp(envOct + velCutOct + ep.lfo1ModOct + randCutOct + voiceCutTrim * ep.analogSlop01 + fltDriftOct, -8.0f, 8.0f);
                const float maxCutHz = std::min(18000.0f, 0.42f * (float)sr);
                const float lpHz     = clamp(ep.cutoffHz * std::pow(2.0f, totalOct), 30.0f, maxCutHz);
                const float lpReso   = clamp(ep.resonance01 + voiceResoTrim * ep.analogSlop01, 0.0f, 0.95f);
                ladderL.set(lpHz, lpReso, ep.filterDriveGain);
                ladderR.copyCoeffsFrom(ladderL);

                const float bpOct  = sanitizeClamp(envOct * 0.5f + randCutOct * 0.5f + (voiceCutTrim * 0.5f + fltDriftOct * 0.5f) * ep.analogSlop01, -6.0f, 6.0f);
                const float bpHz   = clamp(ep.bpCutoffHz * std::pow(2.0f, bpOct), 120.0f, std::min(6000.0f, maxCutHz));
                const float bpReso = clamp(ep.bpReso01 + voiceResoTrim * 0.5f * ep.analogSlop01, 0.0f, 0.95f);
                bpL.set(bpHz, bpReso);
                bpR.copyCoeffsFrom(bpL);

                if (hpActive)
                {
                    const float hpQ = clamp(0.15f + 0.30f * ep.resonance01, 0.0f, 0.92f);
                    hpL.set(clamp(ep.hpCutoffHz, 20.0f, std::min(1200.0f, maxCutHz)), hpQ);
                    hpR.copyCoeffsFrom(hpL);
                }

                const float subAct = ep.subLevel01 * subGateSmooth;
                mixComp = 1.0f / std::sqrt(1.0f + 0.45f * subAct * subAct + 0.35f * noiseInVoice * noiseInVoice);
            }

            float sumL = 0.0f, sumR = 0.0f;
            const float envPwmShift = ep.envToPwm * 0.42f * fEnv;
            for (int k = 0; k < numActiveOscs; ++k)
            {
                float strumG = 1.0f;
                if (oscStrumLeft[k] > 0)
                {
                    --oscStrumLeft[k];
                    continue;
                }
                if (oscStrumGain[k] < 0.9995f)
                {
                    oscStrumGain[k] = std::min(1.0f, oscStrumGain[k] + oscStrumRampInc);
                    strumG = oscStrumGain[k];
                }
                const float pwmMod = pwmBaseMod[k] + envPwmShift;
                const float s = osc[k].process(effMorphArr[k], ep.fmAmount, pwmMod, pwmAct) * strumG;
                sumL += s * vGainL[k];
                sumR += s * vGainR[k];
            }
            sumL *= oscSumScale;
            sumR *= oscSumScale;

            if (ep.subLevel01 > 0.001f && subGateSmooth > 0.0005f)
            {
                const float subSig = subOsc.process() * ep.subLevel01 * 0.42f * subGateSmooth;
                sumL += subSig;
                sumR += subSig;
            }

            if (noiseInVoice > 0.001f)
            {
                const float p = pink.process();
                const float density = (ep.noiseType == 1) ? 0.9965f : 0.9988f;
                if (rng.nextFloat() > density)
                    vinylCrack = rng.nextBipolar() * ((ep.noiseType == 1) ? 1.4f : 0.7f);
                else
                    vinylCrack *= 0.76f;

                float ns = (ep.noiseType == 2) ? (white.process() * 0.35f + p * 0.5f) : (p * 0.8f + vinylCrack);
                ns = noiseHp.process(noiseLp.process(ns)) * noiseInVoice * aEnv * 0.55f;
                sumL += ns;
                sumR += ns * 0.92f;
            }

            const float oscComp = mixComp * stageGainSmooth[0];
            sumL *= oscComp;
            sumR *= oscComp;

            const float velScale    = velBase * polyGainSmooth;
            const float envVelScale = aEnv * velScale;
            peakOsc = std::max(peakOsc, std::max(std::fabs(sumL), std::fabs(sumR)) * envVelScale);

            const float sg1 = stageGainSmooth[1];
            const float sg2 = stageGainSmooth[2];
            float filtOutL = 0.0f, filtOutR = 0.0f;
            if (voiceOs2x)
            {
                float u0L, u1L, u0R, u1R, y0L, y1L, y0R, y1R;
                hbL.upsample(sumL, u0L, u1L);
                hbR.upsample(sumR, u0R, u1R);
                processFilterSubsample(u0L, u0R, y0L, y0R, useWs, ep.wsType, drive, ep.wsBias,
                                       crushStep, quantSteps, wsComp, ep.wsMix,
                                       hpActive, gritBleed, ep.resoGrit01, ep.bpMix01,
                                       sg1, sg2, envVelScale, peakWs, peakFlt);
                processFilterSubsample(u1L, u1R, y1L, y1R, useWs, ep.wsType, drive, ep.wsBias,
                                       crushStep, quantSteps, wsComp, ep.wsMix,
                                       hpActive, gritBleed, ep.resoGrit01, ep.bpMix01,
                                       sg1, sg2, envVelScale, peakWs, peakFlt);
                filtOutL = hbL.downsample(y0L, y1L);
                filtOutR = hbR.downsample(y0R, y1R);
            }
            else
            {
                processFilterSubsample(sumL, sumR, filtOutL, filtOutR, useWs, ep.wsType, drive, ep.wsBias,
                                       crushStep, quantSteps, wsComp, ep.wsMix,
                                       hpActive, gritBleed, ep.resoGrit01, ep.bpMix01,
                                       sg1, sg2, envVelScale, peakWs, peakFlt);
            }

            const float velAmp = velScale * 1.15f * stageGainSmooth[3];
            float outL = sanitizeClamp(filtOutL * aEnv * velAmp, -8.0f, 8.0f);
            float outR = sanitizeClamp(filtOutR * aEnv * velAmp, -8.0f, 8.0f);

            if (stealSamplesLeft > 0)
            {
                const float fade = (float)stealSamplesLeft / (float)stealSamplesTotal;
                outL = sanitizeClamp(outL * (1.0f - fade) + stealStartL * fade, -8.0f, 8.0f);
                outR = sanitizeClamp(outR * (1.0f - fade) + stealStartR * fade, -8.0f, 8.0f);
                --stealSamplesLeft;
            }

            peakVca = std::max(peakVca, std::max(std::fabs(outL), std::fabs(outR)));

            lastOutL = outL;
            lastOutR = outR;

            dryL[i]  += outL;
            dryR[i]  += outR;
            sendL[i] += outL * sendBoost;
            sendR[i] += outR * sendBoost;
        }

        if (outStagePeaks)
        {
            outStagePeaks[0] = peakOsc;
            outStagePeaks[1] = peakWs;
            outStagePeaks[2] = peakFlt;
            outStagePeaks[3] = peakVca;
        }
    }
};

struct BbdStereoChorus
{
    DelayLine dlL, dlR;
    OnePoleLP bbdLpL, bbdLpR;
    double sr = 44100.0;
    float phase = 0.0f;
    float inc = 0.4f / 44100.0f;

    void prepare(double sampleRate)
    {
        sr = (isFiniteDouble(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 768000.0)
            ? sampleRate : 44100.0;
        const int maxSamps = (int)std::ceil(msToSamples(25.0f, sr)) + 16;
        dlL.prepare(maxSamps);
        dlR.prepare(maxSamps);
        bbdLpL.setCutoff(7500.0f, sr);
        bbdLpR.setCutoff(7500.0f, sr);
        inc = 0.4f / (float)sr;
        reset();
    }

    void reset()
    {
        dlL.reset();
        dlR.reset();
        bbdLpL.reset();
        bbdLpR.reset();
    }

    void process(float* L, float* R, int n, float mix01)
    {
        mix01 = sanitizeClamp(mix01, 0.0f, 1.0f);
        const float centerSamps = msToSamples(10.0f, sr);
        const float depthSamps  = msToSamples(4.8f, sr);

        for (int i = 0; i < n; ++i)
        {
            const float inL = sanitizeClamp(L[i], -8.0f, 8.0f);
            const float inR = sanitizeClamp(R[i], -8.0f, 8.0f);
            dlL.write(inL);
            dlR.write(inR);

            const float modL = WavetableSine::lookup(phase);
            const float modR = WavetableSine::lookup(phase + 0.25f);
            phase = wrapPhase(phase + inc);

            if (mix01 > 0.001f)
            {
                const float wetL = bbdLpL.process(dlL.readLinear(centerSamps + modL * depthSamps));
                const float wetR = bbdLpR.process(dlR.readLinear(centerSamps + modR * depthSamps));
                L[i] = sanitizeClamp(lerp(inL, 0.72f * (inL + wetL), mix01), -8.0f, 8.0f);
                R[i] = sanitizeClamp(lerp(inR, 0.72f * (inR + wetR), mix01), -8.0f, 8.0f);
            }
            else
            {
                L[i] = inL;
                R[i] = inR;
            }
        }
    }
};

struct DelayLoopPhaser
{
    double sr = 44100.0;
    float zL[4] = {0, 0, 0, 0};
    float zR[4] = {0, 0, 0, 0};
    float phase = 0.0f;
    float inc = 0.27f / 44100.0f;

    void prepare(double sampleRate)
    {
        sr = (isFiniteDouble(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 768000.0)
            ? sampleRate : 44100.0;
        inc = 0.27f / (float)sr;
        reset();
    }

    void reset()
    {
        for (int s = 0; s < 4; ++s) { zL[s] = 0.0f; zR[s] = 0.0f; }
    }

    inline void advance(int n)
    {
        phase = wrapPhase(phase + inc * (float)n);
    }

    inline float runStage(float& z, float x, float a)
    {
        x = sanitizeClamp(x, -8.0f, 8.0f);
        const float y = a * x + z;
        const float nz = x - a * y;
        if (!isFiniteFloat(y) || !isFiniteFloat(nz))
        {
            z = 0.0f;
            return 0.0f;
        }
        z = flushDenormal(clamp(nz, -8.0f, 8.0f));
        return clamp(y, -8.0f, 8.0f);
    }

    void processSample(float& xL, float& xR, float amount01)
    {
        xL = sanitizeClamp(xL, -8.0f, 8.0f);
        xR = sanitizeClamp(xR, -8.0f, 8.0f);
        amount01 = sanitizeClamp(amount01, 0.0f, 1.0f);
        if (amount01 <= 0.001f) return;

        const float lfoL = WavetableSine::lookup(phase);
        const float lfoR = WavetableSine::lookup(phase + 0.25f);
        phase = wrapPhase(phase + inc);

        const float maxHz = std::min(3600.0f, 0.40f * (float)sr);
        const float hzL = 620.0f * std::pow(2.0f, lfoL * 1.35f);
        const float hzR = 620.0f * std::pow(2.0f, lfoR * 1.35f);
        const float tL  = std::tan(kPi * clamp(hzL, 120.0f, maxHz) / (float)sr);
        const float tR  = std::tan(kPi * clamp(hzR, 120.0f, maxHz) / (float)sr);
        const float aL  = sanitizeClamp((tL - 1.0f) / (tL + 1.0f), -0.95f, 0.95f);
        const float aR  = sanitizeClamp((tR - 1.0f) / (tR + 1.0f), -0.95f, 0.95f);

        float yL = xL;
        float yR = xR;
        for (int s = 0; s < 4; ++s)
        {
            yL = runStage(zL[s], yL, aL);
            yR = runStage(zR[s], yR, aR);
        }

        const float k = 0.45f * amount01;
        xL = sanitizeClamp(xL * (1.0f - k) + yL * k, -8.0f, 8.0f);
        xR = sanitizeClamp(xR * (1.0f - k) + yR * k, -8.0f, 8.0f);
    }
};

struct DubReverb
{
    static constexpr int kPlateDelays[8]  = {1217, 1493, 1789, 2113, 2447, 2819, 3203, 3581};
    static constexpr int kPlateAp[2]      = {241, 379};
    static constexpr int kSpringAp[6]     = {79, 109, 149, 193, 251, 311};
    static constexpr int kSpringTank[2]   = {1553, 1931};

    DelayLine plateTank[8];
    DelayLine plateApL, plateApR;
    OnePoleLP plateDamp[8];

    DelayLine springAp[6];
    DelayLine springTank[2];
    OnePoleLP springDamp[2];

    OnePoleHP dcHpL, dcHpR;
    double sr = 44100.0;
    float modPhase = 0.0f;
    float modInc = 0.55f / 44100.0f;

    // Cached reverb geometry & coefficients
    int   cachedType = -1;
    float cachedDecay = -1.0f;
    float cachedDamp = -1.0f;
    int   pLen[8] = {0};
    int   pApLen[2] = {0};
    float gPlate[8] = {0};
    int   sApLen[6] = {0};
    int   sLen[2] = {0};
    float gSpring[2] = {0};

    void prepare(double sampleRate)
    {
        sr = sampleRate > 8000.0 ? sampleRate : 44100.0;
        const float scale = (float)sr / 44100.0f;
        for (int k = 0; k < 8; ++k)
            plateTank[k].prepare((int)std::ceil(kPlateDelays[k] * scale * 1.6f) + 32);
        plateApL.prepare((int)std::ceil(kPlateAp[0] * scale * 1.5f) + 16);
        plateApR.prepare((int)std::ceil(kPlateAp[1] * scale * 1.5f) + 16);

        for (int k = 0; k < 6; ++k)
            springAp[k].prepare((int)std::ceil(kSpringAp[k] * scale * 1.5f) + 8);
        for (int k = 0; k < 2; ++k)
            springTank[k].prepare((int)std::ceil(kSpringTank[k] * scale * 1.5f) + 32);

        dcHpL.setCutoff(55.0f, sr);
        dcHpR.setCutoff(55.0f, sr);
        modInc = 0.55f / (float)sr;

        for (int k = 0; k < 8; ++k)
            pLen[k] = clamp((int)(kPlateDelays[k] * scale * 1.15f), 24, plateTank[k].maxDelay() - 16);
        pApLen[0] = clamp((int)(kPlateAp[0] * scale), 8, plateApL.maxDelay() - 2);
        pApLen[1] = clamp((int)(kPlateAp[1] * scale), 8, plateApR.maxDelay() - 2);
        for (int k = 0; k < 6; ++k)
            sApLen[k] = clamp((int)(kSpringAp[k] * scale), 4, springAp[k].maxDelay() - 2);
        for (int k = 0; k < 2; ++k)
            sLen[k] = clamp((int)(kSpringTank[k] * scale), 16, springTank[k].maxDelay() - 4);

        cachedType = -1;
        cachedDecay = -1.0f;
        cachedDamp = -1.0f;
        reset();
    }

    void reset()
    {
        for (int k = 0; k < 8; ++k) { plateTank[k].reset(); plateDamp[k].reset(); }
        plateApL.reset();
        plateApR.reset();
        for (int k = 0; k < 6; ++k) { springAp[k].reset(); }
        for (int k = 0; k < 2; ++k) { springTank[k].reset(); springDamp[k].reset(); }
        dcHpL.reset();
        dcHpR.reset();
    }

    void updateCoeffsIfNeeded(int revType, float decaySec, float damp01)
    {
        const bool typeChanged  = (revType != cachedType);
        const bool decayChanged = typeChanged || (std::fabs(decaySec - cachedDecay) > 1e-4f);
        const bool dampChanged  = typeChanged || (std::fabs(damp01 - cachedDamp) > 1e-4f);
        if (!decayChanged && !dampChanged) return;

        cachedType = revType;
        cachedDecay = decaySec;
        cachedDamp = damp01;
        const float effDecay = clamp(decaySec, 1.0f, 10.0f);

        if (revType == 0)
        {
            const float dampHz = lerp(7800.0f, 700.0f, clamp(damp01, 0.0f, 1.0f));
            for (int k = 0; k < 8; ++k)
            {
                if (decayChanged)
                {
                    const float delaySec = (float)pLen[k] / (float)sr;
                    gPlate[k] = clamp(std::pow(10.0f, -3.0f * delaySec / effDecay), 0.5f, 0.975f);
                }
                if (dampChanged)
                    plateDamp[k].setCutoff(dampHz, sr);
            }
        }
        else
        {
            const float dampHz = lerp(4600.0f, 950.0f, clamp(damp01, 0.0f, 1.0f));
            for (int k = 0; k < 2; ++k)
            {
                if (decayChanged)
                {
                    const float delaySec = (float)sLen[k] / (float)sr;
                    gSpring[k] = clamp(std::pow(10.0f, -3.0f * delaySec / (effDecay * 0.85f)), 0.45f, 0.945f);
                }
                if (dampChanged)
                    springDamp[k].setCutoff(dampHz, sr);
            }
        }
    }

    void process(const float* inL, const float* inR,
                 const float* dlyTapL, const float* dlyTapR,
                 float* outL, float* outR, int n,
                 float revMix01, float dlyToRev01, float decaySec, float damp01, int revType)
    {
        revMix01   = sanitizeClamp(revMix01, 0.0f, 1.0f);
        dlyToRev01 = sanitizeClamp(dlyToRev01, 0.0f, 1.0f);
        if (revMix01 <= 0.001f && dlyToRev01 <= 0.001f) return;

        updateCoeffsIfNeeded(revType, decaySec, damp01);

        if (revType == 0)
        {
            const float modDepth = 8.0f * ((float)sr / 44100.0f);
            for (int i = 0; i < n; ++i)
            {
                const float rawL = sanitize(inL[i]) * revMix01 + sanitize(dlyTapL[i]) * dlyToRev01;
                const float rawR = sanitize(inR[i]) * revMix01 + sanitize(dlyTapR[i]) * dlyToRev01;
                const float srcL = fastTanh(rawL * 0.25f) * 4.0f;
                const float srcR = fastTanh(rawR * 0.25f) * 4.0f;

                const float zL = plateApL.readInt(pApLen[0]);
                const float wL = clamp(srcL + zL * 0.5f, -8.0f, 8.0f);
                plateApL.write(flushDenormal(wL));
                const float difL = zL - wL * 0.5f;

                const float zR = plateApR.readInt(pApLen[1]);
                const float wR = clamp(srcR + zR * 0.5f, -8.0f, 8.0f);
                plateApR.write(flushDenormal(wR));
                const float difR = zR - wR * 0.5f;

                modPhase = wrapPhase(modPhase + modInc);

                float t[8];
                float sum = 0.0f;
                for (int k = 0; k < 8; ++k)
                {
                    float tap;
                    if ((k & 1) == 0)
                    {
                        const float m = WavetableSine::lookup(modPhase + 0.125f * (float)k) * modDepth;
                        tap = plateTank[k].readLinear((float)pLen[k] + m);
                    }
                    else
                    {
                        tap = plateTank[k].readInt(pLen[k]);
                    }
                    t[k] = plateDamp[k].process(tap);
                    sum += t[k];
                }
                const float householder = 0.25f * sum;

                for (int k = 0; k < 8; ++k)
                {
                    const float inj = (k & 1) == 0 ? difL : difR;
                    const float next = inj * 0.26f + (t[k] - householder) * gPlate[k];
                    // Transparent soft saturation above +-2 prevents eigenmode buildup under continuous overload.
                    const float bounded = fastTanh(next * 0.25f) * 4.0f;
                    plateTank[k].write(flushDenormal(bounded));
                }

                const float wetL = sanitizeClamp(dcHpL.process((t[0] + t[2] + t[4] - t[6] - 0.3f * t[1]) * 0.34f), -8.0f, 8.0f);
                const float wetR = sanitizeClamp(dcHpR.process((t[1] + t[3] + t[5] - t[7] - 0.3f * t[0]) * 0.34f), -8.0f, 8.0f);

                outL[i] += wetL;
                outR[i] += wetR;
            }
        }
        else
        {
            // Dub Spring: 6-stage dispersed chirp allpass chain + passive crossed twin spring tanks
            for (int i = 0; i < n; ++i)
            {
                const float rawL = sanitize(inL[i]) * revMix01 + sanitize(dlyTapL[i]) * dlyToRev01;
                const float rawR = sanitize(inR[i]) * revMix01 + sanitize(dlyTapR[i]) * dlyToRev01;
                const float srcL = fastTanh(rawL * 0.25f) * 4.0f;
                const float srcR = fastTanh(rawR * 0.25f) * 4.0f;

                const float t0 = springDamp[0].process(springTank[0].readInt(sLen[0]));
                const float t1 = springDamp[1].process(springTank[1].readInt(sLen[1]));

                float x = 0.50f * (srcL + srcR) + 0.18f * t1 * gSpring[1];
                for (int k = 0; k < 6; ++k)
                {
                    const float z = springAp[k].readInt(sApLen[k]);
                    const float w = clamp(x + z * 0.62f, -8.0f, 8.0f);
                    springAp[k].write(flushDenormal(w));
                    x = clamp(z - w * 0.62f, -8.0f, 8.0f);
                }
                x = fastTanh(x * 0.85f);

                const float tank0In = x + (srcL - srcR) * 0.20f + t0 * gSpring[0] * 0.62f - t1 * gSpring[1] * 0.16f;
                const float tank1In = x + (srcR - srcL) * 0.20f + t1 * gSpring[1] * 0.62f + t0 * gSpring[0] * 0.16f;
                springTank[0].write(flushDenormal(fastTanh(tank0In * 0.25f) * 4.0f));
                springTank[1].write(flushDenormal(fastTanh(tank1In * 0.25f) * 4.0f));

                const float wetL = sanitizeClamp(dcHpL.process((t0 * 0.72f + t1 * 0.28f + x * 0.25f) * 0.65f), -8.0f, 8.0f);
                const float wetR = sanitizeClamp(dcHpR.process((t1 * 0.72f + t0 * 0.28f + x * 0.25f) * 0.65f), -8.0f, 8.0f);

                outL[i] += wetL;
                outR[i] += wetR;
            }
        }
    }
};

// ---------------------------------------------------------------------------
// Complete DubSynthEngine
// ---------------------------------------------------------------------------
class DubSynthEngine
{
public:
    DubSynthEngine()
    {
        const std::vector<std::string> divs = divisionNames();

        // Parameter 0: Master Volume
        addParam(floatParam("master",       "Master",     -40.0f, 6.0f, -3.0f, "dB", 1));

        // Page 1: MAIN
        addParam(floatParam("submerge",     "Submerge",   0.0f, 100.0f, 15.0f, "%", 0));
        addParam(floatParam("dub_throw",    "Dub Throw",  0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam("det_drift",    "Detune/Drf", 0.0f, 100.0f, 35.0f, "%", 0));
        addParam(floatParam("sat_grit",     "Sat / Grit", 0.0f, 100.0f, 25.0f, "%", 0));

        addParam(choiceParam("chord_type",  "Chord Type", {"Unison", "Min 7th", "Min 9th", "Min 11th", "Sus2", "Sus4", "Min Triad", "Custom"}, 1));
        addParam(choiceParam("chord_sprd",  "Spread",     {"Close", "Open 1", "Open 2", "Wide"}, 1));
        addParam(floatParam("osc_wave",     "Wave Morph", 0.0f, 100.0f, 52.0f, "%", 0));
        addParam(floatParam("fm_amount",    "FM Amount",  0.0f, 100.0f, 18.0f, "%", 0));

        addParam(choiceParam("ws_type",     "WS Type",    {"Tape", "TubeFold", "BitCrush"}, 0));
        addParam(logParam  ("ws_drive",     "WS Drive",   1.0f, 20.0f, 4.5f, "x", 1));
        addParam(logParam  ("cutoff",       "LP Cutoff",  40.0f, 12000.0f, 680.0f, "Hz", 0));
        addParam(floatParam("resonance",    "LP Reso",    0.0f, 95.0f, 42.0f, "%", 0));

        addParam(floatParam("env_cutoff",   "Env>Cut",    -100.0f, 100.0f, 62.0f, "%", 0));

        // Page 2: CHORD/WS
        addParam(floatParam("voice_det",    "Detune",     0.0f, 50.0f, 14.0f, "ct", 1));
        addParam(floatParam("ana_drift",    "Ana Drift",  0.0f, 100.0f, 35.0f, "%", 0));
        addParam(floatParam("stereo_wid",   "Width",      0.0f, 100.0f, 75.0f, "%", 0));
        addParam(floatParam("sub_level",    "Sub Level",  0.0f, 100.0f, 55.0f, "%", 0));

        addParam(choiceParam("sub_wave",    "Sub Wave",   {"Sine", "Square"}, 0));
        addParam(choiceParam("noise_type",  "Noise Type", {"PinkDust", "Vinyl", "TapeHiss"}, 0));
        addParam(floatParam("noise_lvl",    "Noise Lvl",  0.0f, 100.0f, 22.0f, "%", 0));
        addParam(floatParam("rand_mod",     "Rand Mod",   0.0f, 100.0f, 25.0f, "%", 0));

        addParam(floatParam("ws_bias",      "WS Bias",    -0.50f, 0.50f, 0.08f, "", 2));
        addParam(floatParam("ws_mix",       "WS Mix",     0.0f, 100.0f, 75.0f, "%", 0));
        addParam(floatParam("filt_drive",   "Filt Drive", 0.0f, 12.0f, 3.0f, "dB", 1));
        addParam(floatParam("reso_grit",    "Reso Grit",  0.0f, 100.0f, 20.0f, "%", 0));

        addParam(intParam  ("cust_st1",     "Cust 1 st",  -12, 24, 0, "st"));
        addParam(intParam  ("cust_st2",     "Cust 2 st",  -12, 24, 3, "st"));
        addParam(intParam  ("cust_st3",     "Cust 3 st",  -12, 24, 7, "st"));
        addParam(intParam  ("cust_st4",     "Cust 4 st",  -12, 24, 10, "st"));

        // Page 3: FILT/ENV
        addParam(logParam  ("bp_cutoff",    "BP Cutoff",  150.0f, 4000.0f, 950.0f, "Hz", 0));
        addParam(floatParam("bp_reso",      "BP Reso",    0.0f, 95.0f, 45.0f, "%", 0));
        addParam(floatParam("bp_mix",       "BP Mix",     0.0f, 100.0f, 28.0f, "%", 0));
        addParam(floatParam("lfo1_cut",     "LFO1>Cut",   0.0f, 100.0f, 30.0f, "%", 0));

        addParam(logParam  ("lfo1_rate",    "LFO1 Rate",  0.01f, 1.0f, 0.03f, "Hz", 2));
        addParam(floatParam("lfo2_pandet",  "LFO2>PanDt", 0.0f, 100.0f, 28.0f, "%", 0));
        addParam(logParam  ("lfo2_rate",    "LFO2 Rate",  0.01f, 1.0f, 0.07f, "Hz", 2));
        addParam(floatParam("lfo3_delay",   "LFO3>Wow",   0.0f, 100.0f, 32.0f, "%", 0));

        addParam(floatParam("amp_atk",      "Amp Attack", 1.0f, 8000.0f, 2.0f, "ms", 0, 0.35f));
        addParam(floatParam("amp_dec",      "Amp Decay",  10.0f, 8000.0f, 220.0f, "ms", 0, 0.35f));
        addParam(floatParam("amp_sust",     "Amp Sust",   0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam("amp_rel",      "Amp Rel",    10.0f, 8000.0f, 120.0f, "ms", 0, 0.35f));

        addParam(floatParam("flt_atk",      "Filt Atk",   1.0f, 8000.0f, 5.0f, "ms", 0, 0.35f));
        addParam(floatParam("flt_dec",      "Filt Dec",   10.0f, 8000.0f, 180.0f, "ms", 0, 0.35f));
        addParam(floatParam("flt_sust",     "Filt Sust",  0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam("flt_rel",      "Filt Rel",   10.0f, 8000.0f, 100.0f, "ms", 0, 0.35f));

        // Page 4: DUB FX
        addParam(floatParam("chorus_mix",   "Chorus Mix", 0.0f, 100.0f, 35.0f, "%", 0));
        addParam(choiceParam("dly_sync",    "Dly Sync",   {"Free", "Sync"}, 1));
        addParam(logParam  ("dly_time_l",   "Dly Time L", 10.0f, 1500.0f, 250.0f, "ms", 0));
        addParam(logParam  ("dly_time_r",   "Dly Time R", 10.0f, 1500.0f, 375.0f, "ms", 0));

        addParam(choiceParam("dly_div_l",   "Dly Div L",  divs, kDivisionEighth));
        addParam(choiceParam("dly_div_r",   "Dly Div R",  divs, 9));
        addParam(floatParam("dly_fdbk",     "Dly Fdbk",   0.0f, 105.0f, 64.0f, "%", 0));
        addParam(logParam  ("dly_damp",     "Dly Damp",   800.0f, 6000.0f, 2400.0f, "Hz", 0));

        addParam(floatParam("dly_mix",      "Dly Mix",    0.0f, 100.0f, 42.0f, "%", 0));
        addParam(floatParam("wow_flutter",  "Wow/Flut",   0.0f, 100.0f, 28.0f, "%", 0));
        addParam(floatParam("dly_to_rev",   "Dly>Rev",    0.0f, 100.0f, 45.0f, "%", 0));

        addParam(floatParam("rev_mix",      "Rev Mix",    0.0f, 100.0f, 36.0f, "%", 0));
        addParam(floatParam("rev_decay",    "Rev Decay",  1.5f, 8.0f, 4.2f, "s", 1));
        addParam(floatParam("rev_damp",     "Rev Damp",   0.0f, 100.0f, 68.0f, "%", 0));

        // PWM Controls
        addParam(floatParam("pwm_depth",    "PWM Depth",  0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam("env_pwm",      "Env>PWM",    -100.0f, 100.0f, 0.0f, "%", 0));

        // High-Pass Filter & Analog Slop
        addParam(logParam  ("hp_cutoff",    "HP Cutoff",  20.0f, 1200.0f, 20.0f, "Hz", 0));
        addParam(floatParam("ana_slop",     "Ana Slop",   0.0f, 100.0f, 25.0f, "%", 0));

        // Per-Stage Gain Staging Trims (-12.0 .. +6.0 dB)
        addParam(floatParam("stg1_gain",    "Osc Gain",    -12.0f, 6.0f, 0.0f, "dB", 1));
        addParam(floatParam("stg2_gain",    "Shaper Gain", -12.0f, 6.0f, 0.0f, "dB", 1));
        addParam(floatParam("stg3_gain",    "Filter Gain", -12.0f, 6.0f, 0.0f, "dB", 1));
        addParam(floatParam("stg4_gain",    "Voice Gain",  -12.0f, 6.0f, 0.0f, "dB", 1));
        addParam(floatParam("stg5_gain",    "FX Bus Gain", -12.0f, 6.0f, 0.0f, "dB", 1));
        addParam(floatParam("lfo_morph",    "LFO>Morph",   0.0f, 100.0f, 0.0f, "%", 0));

        // Desktop DAW Textures & Oversampling
        addParam(floatParam("chord_strum",  "Chord Strum", 0.0f, 65.0f, 0.0f, "ms", 1));
        addParam(choiceParam("noise_mode",  "Noise Mode",  {"Gate", "Bed", "Duck"}, 0));
        addParam(choiceParam("oversample",  "Oversample",  {"1x Eco", "2x HQ"}, 1));
        addParam(choiceParam("lfo1_mode",   "LFO1 Mode",   {"Free", "Sync", "S&H Grv"}, 0));
        addParam(choiceParam("lfo1_div",    "LFO1 Div",    {"1/16", "1/8", "1/8D", "1/4", "1/4D", "1/2", "1/1"}, 3));
        addParam(floatParam("dly_phase",    "Dly Phaser",  0.0f, 100.0f, 0.0f, "%", 0));
        addParam(choiceParam("rev_type",    "Reverb Type", {"Dub Plate", "Dub Spring"}, 0));

        buildFactoryPrograms();
        prepare(44100.0);
    }

    static float lfo1DivBeats(int idx)
    {
        static constexpr float kBeats[7] = { 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 4.0f };
        return kBeats[clamp(idx, 0, 6)];
    }

    int numParams() const { return (int)params_.size(); }
    const ParamSpec& param(int i) const { return params_[(size_t)i]; }

    float getNormalised(int i) const
    {
        if (i < 0 || i >= (int)params_.size()) return 0.0f;
        return normValues_[(size_t)i].load(std::memory_order_relaxed);
    }

    float get(int i) const
    {
        if (i < 0 || i >= (int)params_.size()) return 0.0f;
        return params_[(size_t)i].toPlain(getNormalised(i));
    }

    int getInt(int i) const { return (int)std::lround(get(i)); }

    void setNormalised(int i, float norm)
    {
        if (i < 0 || i >= (int)params_.size()) return;
        const float safeNorm = isFiniteFloat(norm)
            ? clamp(norm, 0.0f, 1.0f)
            : params_[(size_t)i].toNormalised(params_[(size_t)i].def);
        normValues_[(size_t)i].store(safeNorm, std::memory_order_relaxed);
    }

    void set(int i, float plain)
    {
        if (i < 0 || i >= (int)params_.size()) return;
        const float safePlain = isFiniteFloat(plain) ? plain : params_[(size_t)i].def;
        setNormalised(i, params_[(size_t)i].toNormalised(safePlain));
    }

    int latencySamples() const { return safetyLimiter_.latencySamples(); }
    double latencySeconds() const { return safetyLimiter_.latencySeconds(); }

    int numPrograms() const { return (int)programs_.size(); }
    int currentProgram() const { return currentProgram_.load(std::memory_order_relaxed); }
    const char* programName(int idx) const
    {
        if (idx < 0 || idx >= (int)programs_.size()) return "Default";
        return programs_[(size_t)idx].name.c_str();
    }

    void setProgram(int idx)
    {
        if (idx < 0 || idx >= (int)programs_.size()) return;
        currentProgram_.store(idx, std::memory_order_relaxed);
        const auto& p = programs_[(size_t)idx].plainValues;
        for (int k = 0; k < numParams() && k < (int)p.size(); ++k)
            set(k, p[(size_t)k]);
        requestPanic();
    }

    // MIDI Controller mappings from VST3 host
    void setPitchBendNorm(float norm01)
    {
        const float safe = safeClamp(norm01, 0.0f, 1.0f, 0.5f);
        const int raw = clamp((int)std::lround((safe * 2.0f - 1.0f) * 8192.0f), -8192, 8191);
        pendingPitchBend_.store(raw, std::memory_order_relaxed);
        hasPendingPitchBend_.store(true, std::memory_order_release);
    }
    float getPitchBendNorm() const
    {
        return clamp((alloc_.bendSemitones() / 2.0f) * 0.5f + 0.5f, 0.0f, 1.0f);
    }

    void setSustainNorm(float norm01)
    {
        const float safe = safeClamp(norm01, 0.0f, 1.0f, 0.0f);
        pendingSustain_.store(safe >= 0.5f ? 1 : 0, std::memory_order_relaxed);
        hasPendingSustain_.store(true, std::memory_order_release);
    }
    float getSustainNorm() const { return alloc_.sustain() ? 1.0f : 0.0f; }

    void setModWheelNorm(float norm01)
    {
        modWheelNorm_.store(safeClamp(norm01, 0.0f, 1.0f, 0.0f), std::memory_order_relaxed);
    }
    float getModWheelNorm() const { return modWheelNorm_.load(std::memory_order_relaxed); }

    // UI Audition & Panic hooks
    void setAuditionNote(int midiNote) { desiredAuditionNote_.store(midiNote, std::memory_order_relaxed); }
    int  auditionNote() const { return desiredAuditionNote_.load(std::memory_order_relaxed); }
    void requestPanic() { panicRequested_.store(true, std::memory_order_release); }

    // Real-time UI Telemetry
    uint32_t activeVoiceMask() const { return voiceActiveMask_.load(std::memory_order_relaxed); }
    float peakL() const { return peakL_.load(std::memory_order_relaxed); }
    float peakR() const { return peakR_.load(std::memory_order_relaxed); }
    float stagePeak(int idx) const
    {
        return (idx >= 0 && idx < 6) ? stagePeaks_[(size_t)idx].load(std::memory_order_relaxed) : 0.0f;
    }
    float liveEnvLevel() const { return liveEnvLevel_.load(std::memory_order_relaxed); }
    float livePwmPhase() const { return livePwmPhase_.load(std::memory_order_relaxed); }
    float liveLfo1Oct() const { return liveLfo1Oct_.load(std::memory_order_relaxed); }
    float liveMorphMod() const { return liveMorphMod_.load(std::memory_order_relaxed); }
    bool  isAudioActive() const { return audioActive_.load(std::memory_order_relaxed); }

    void prepare(double sampleRate)
    {
        sr_ = (isFiniteDouble(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 384000.0)
            ? sampleRate : 44100.0;
        alloc_.reset();
        alloc_.setBendRange(2.0f);
        for (int v = 0; v < kNumStabVoices; ++v)
            voices_[v].prepare(sr_, v);

        cutSmooth_.setTime(15.0f, sr_);
        hpCutSmooth_.setTime(15.0f, sr_);
        detSmooth_.setTime(15.0f, sr_);
        wsDriveSmooth_.setTime(15.0f, sr_);
        dlyTimeLSmooth_.setTime(35.0f, sr_);
        dlyTimeRSmooth_.setTime(35.0f, sr_);
        masterSmooth_.setTime(12.0f, sr_);
        stageGain5Smooth_.setTime(8.0f, sr_);

        chorus_.prepare(sr_);

        const int maxDlySamps = (int)std::ceil(sr_ * 2.5) + 32;
        tapeDlyL_.prepare(maxDlySamps);
        tapeDlyR_.prepare(maxDlySamps);
        dlyHpL_.setCutoff(180.0f, sr_);
        dlyHpR_.setCutoff(180.0f, sr_);
        dlyLpL_.setCutoff(2400.0f, sr_);
        dlyLpR_.setCutoff(2400.0f, sr_);
        tapeDropLpL_.setCutoff(950.0f, sr_);
        tapeDropLpR_.setCutoff(950.0f, sr_);
        dlyPhaser_.prepare(sr_);

        engRng_.reseed(0xD0B0CAFEu);
        engPink_.reseed(0xADC0FFEEu);
        engWhite_.reseed(0x13572468u);
        engNoiseLp_.setCutoff(3800.0f, sr_);
        engNoiseHp_.setCutoff(160.0f, sr_);

        reverb_.prepare(sr_);
        safetyLimiter_.prepare(sr_);
        ctl_.prepare(sr_, 10.0f);
        idleThresholdSamples_ = (int)(sr_ * 0.5);
        idleSamples_ = idleThresholdSamples_;
        limiterAsleep_ = true;
        audioActive_.store(false, std::memory_order_relaxed);
        snapSmoothers();
    }

    void reset()
    {
        alloc_.reset();
        for (auto& v : voices_) v.reset();
        chorus_.reset();
        tapeDlyL_.reset();
        tapeDlyR_.reset();
        dlyHpL_.reset();
        dlyHpR_.reset();
        dlyLpL_.reset();
        dlyLpR_.reset();
        tapeDropLpL_.reset();
        tapeDropLpR_.reset();
        dlyPhaser_.reset();
        engPink_.reset();
        engNoiseLp_.reset();
        engNoiseHp_.reset();
        engVinylCrack_ = 0.0f;
        noiseDuckEnv_ = 0.0f;
        lfo1ShTarget_ = 0.0f;
        lfo1ShSmooth_ = 0.0f;
        tapeWearWalk_ = 0.0f;
        tapeDropEnv_ = 0.0f;
        reverb_.reset();
        safetyLimiter_.reset();
        ctl_.clear();
        activeAuditionNote_ = -1;
        idleSamples_ = idleThresholdSamples_;
        limiterAsleep_ = true;
        audioActive_.store(false, std::memory_order_relaxed);
        snapSmoothers();
    }

    void processBlock(float* outL, float* outR, int numFrames, double bpm,
                      const SynthMidiEvent* midiEvents, int numMidiEvents)
    {
        if (numFrames <= 0 || !outL || !outR) return;

        std::memset(outL, 0, sizeof(float) * (size_t)numFrames);
        std::memset(outR, 0, sizeof(float) * (size_t)numFrames);

        EngineParams ep;
        readEngineParams(ep);
        cutSmooth_.setTarget(ep.cutoffHz);
        hpCutSmooth_.setTarget(ep.hpCutoffHz);
        detSmooth_.setTarget(ep.voiceDetuneCents);
        wsDriveSmooth_.setTarget(ep.wsDrive);
        stageGain5Smooth_.setTarget(ep.stageGain[4]);

        if (panicRequested_.exchange(false, std::memory_order_acq_rel))
        {
            reset();
        }

        if (hasPendingPitchBend_.exchange(false, std::memory_order_acq_rel))
        {
            alloc_.setPitchBend(pendingPitchBend_.load(std::memory_order_relaxed));
        }

        if (hasPendingSustain_.exchange(false, std::memory_order_acq_rel))
        {
            const bool down = pendingSustain_.load(std::memory_order_relaxed) != 0;
            alloc_.setSustain(down, [this](int v) { voices_[v].release(); });
        }

        // Check GUI Audition Note state
        const int wantAudition = desiredAuditionNote_.load(std::memory_order_relaxed);
        if (wantAudition != activeAuditionNote_)
        {
            if (activeAuditionNote_ >= 0)
            {
                const int v = alloc_.noteOff(activeAuditionNote_);
                if (v >= 0) voices_[v].release();
                activeAuditionNote_ = -1;
            }
            if (wantAudition >= 0 && wantAudition <= 127)
            {
                bool stolen = false;
                const int v = alloc_.noteOn(wantAudition, 108, &stolen);
                voices_[v].start(wantAudition, 108, stolen, ep);
                activeAuditionNote_ = wantAudition;
            }
        }

        const double effBpm = safeBpm(bpm);
        const int lfo1Mode = getInt(kLfo1Mode);
        const int lfo1Div  = getInt(kLfo1Div);
        const float lfo1Inc = sanitizeClamp((lfo1Mode == 0)
            ? (get(kLfo1Rate) / (float)sr_)
            : (beatsToHz(lfo1DivBeats(lfo1Div), effBpm) / (float)sr_), 0.0f, 0.45f);
        const float lfo2Inc = sanitizeClamp(get(kLfo2Rate) / (float)sr_, 0.0f, 0.45f);
        const float lfo3Inc = sanitizeClamp(0.11f / (float)sr_, 0.0f, 0.45f);
        const float pwmLfoInc = sanitizeClamp((0.35f + get(kLfo2Rate) * 2.0f) / (float)sr_, 0.0f, 0.45f);
        const float flutterInc = sanitizeClamp(5.4f / (float)sr_, 0.0f, 0.45f);
        const float shSlewAlpha = 1.0f - std::exp(-1.0f / (0.015f * (float)sr_));

        const float lfo1DepthOct = (get(kLfo1ToCutoff) * 0.01f) * 1.6f;
        const float lfo2Depth    = get(kLfo2ToPanDet) * 0.01f;
        const float lfo3Depth    = get(kLfo3ToDelay) * 0.01f;

        const bool dlySync = getInt(kDelaySync) == 1;
        const float rawDlyL = dlySync
            ? beatsToSamples(divisionBeats(getInt(kDelayDivL)), effBpm, sr_)
            : msToSamples(get(kDelayTimeL), sr_);
        const float rawDlyR = dlySync
            ? beatsToSamples(divisionBeats(getInt(kDelayDivR)), effBpm, sr_)
            : msToSamples(get(kDelayTimeR), sr_);
        const float maxDly = (float)(tapeDlyL_.maxDelay() - 32);
        dlyTimeLSmooth_.setTarget(clamp(rawDlyL, 16.0f, maxDly));
        dlyTimeRSmooth_.setTarget(clamp(rawDlyR, 16.0f, maxDly));

        const float chorusMix  = get(kChorusMix) * 0.01f;
        const float baseFdbk   = get(kDelayFeedback) * 0.01f;
        const float effFdbk    = clamp(baseFdbk + ep.dubThrow * 0.25f, 0.0f, 1.05f);
        const float effDampHz  = clamp(get(kDelayDamping) * std::pow(2.0f, -1.2f * ep.submerge), 500.0f, 8000.0f);
        dlyLpL_.setCutoff(effDampHz, sr_);
        dlyLpR_.setCutoff(effDampHz, sr_);

        const float dlyMix     = get(kDelayMix) * 0.01f;
        const float wowAmt     = clamp(get(kWowFlutter) * 0.01f + ep.detDriftMacro * 0.35f + lfo3Depth * 0.45f, 0.0f, 1.2f);
        const float dlyPhase01 = get(kDelayPhase) * 0.01f;
        const float dlyToRev   = clamp(get(kDelayToReverb) * 0.01f + ep.submerge * 0.35f, 0.0f, 1.0f);
        const float revMix     = clamp(get(kReverbMix) * 0.01f + ep.submerge * 0.45f, 0.0f, 1.0f);
        const float revDecay   = clamp(get(kReverbDecay) + ep.submerge * 2.2f, 1.5f, 8.0f);
        const float revDamp    = clamp(get(kReverbDamp) * 0.01f + ep.submerge * 0.25f, 0.0f, 0.98f);
        const int   revType    = getInt(kReverbType);

        const float fxCompBase = 1.0f / std::sqrt(1.0f + 0.35f * dlyMix * dlyMix + 0.40f * revMix * revMix);
        const bool  hasContinuousNoise = (ep.noiseMode != 0 && ep.noiseLevel01 > 0.001f);
        const float duckAtk = 1.0f - std::exp(-1.0f / (0.005f * (float)sr_));
        const float duckRel = 1.0f - std::exp(-1.0f / (0.180f * (float)sr_));
        const float dropProbThresh = 1.0f - 0.00018f * wowAmt;

        masterSmooth_.setTarget(dbToGain(get(kMaster)));

        constexpr int kChunk = 32;
        int pos = 0;
        int midiIdx = 0;
        float blockPeakL = 0.0f;
        float blockPeakR = 0.0f;
        float blockStagePeaks[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        float lastLfo1Oct = 0.0f;

        while (pos < numFrames)
        {
            const int chunk = std::min(kChunk, numFrames - pos);
            const int chunkEnd = pos + chunk;

            float dryL[kChunk]  = {0};
            float dryR[kChunk]  = {0};
            float sendL[kChunk] = {0};
            float sendR[kChunk] = {0};

            float chunkCut = ep.cutoffHz, chunkHpCut = ep.hpCutoffHz, chunkDet = ep.voiceDetuneCents, chunkWsDrive = ep.wsDrive;
            for (int i = 0; i < chunk; ++i)
            {
                ctl_.tick();
                chunkCut     = cutSmooth_.process();
                chunkHpCut   = hpCutSmooth_.process();
                chunkDet     = detSmooth_.process();
                chunkWsDrive = wsDriveSmooth_.process();
                const float nextLfo1 = lfo1Phase_ + lfo1Inc;
                if (nextLfo1 >= 1.0f)
                {
                    lfo1ShTarget_ = engRng_.nextBipolar();
                }
                lfo1Phase_    = wrapPhase(nextLfo1);
                lfo1ShSmooth_ = flushDenormal(sanitizeClamp(lfo1ShSmooth_ + shSlewAlpha * (lfo1ShTarget_ - lfo1ShSmooth_), -1.0f, 1.0f));
                lfo2Phase_    = wrapPhase(lfo2Phase_ + lfo2Inc);
                pwmLfoPhase_  = wrapPhase(pwmLfoPhase_ + pwmLfoInc);
            }
            ep.cutoffHz         = chunkCut;
            ep.hpCutoffHz       = chunkHpCut;
            ep.voiceDetuneCents = chunkDet;
            ep.wsDrive          = chunkWsDrive;
            const float lfo1Val = (lfo1Mode == 2) ? lfo1ShSmooth_ : WavetableSine::lookup(lfo1Phase_);
            ep.lfo1ModOct       = lfo1Val * lfo1DepthOct;
            lastLfo1Oct         = ep.lfo1ModOct;
            ep.lfo2Mod          = WavetableSine::lookup(lfo2Phase_) * lfo2Depth;
            ep.lfo2Phase        = lfo2Phase_;
            ep.pwmLfoPhase      = pwmLfoPhase_;

            int sub = pos;
            while (midiIdx < numMidiEvents && midiEvents[midiIdx].sampleOffset < chunkEnd)
            {
                const SynthMidiEvent& ev = midiEvents[midiIdx++];
                const int evPos = clamp(ev.sampleOffset, sub, chunkEnd);
                if (evPos > sub)
                {
                    renderVoices(dryL + (sub - pos), dryR + (sub - pos),
                                 sendL + (sub - pos), sendR + (sub - pos),
                                 evPos - sub, ep, blockStagePeaks);
                    sub = evPos;
                }
                handleMidi(ev, ep);
            }
            if (sub < chunkEnd)
            {
                renderVoices(dryL + (sub - pos), dryR + (sub - pos),
                             sendL + (sub - pos), sendR + (sub - pos),
                             chunkEnd - sub, ep, blockStagePeaks);
            }

            if (hasContinuousNoise)
            {
                for (int i = 0; i < chunk; ++i)
                {
                    const float sigAmp = std::max(std::fabs(dryL[i]), std::fabs(dryR[i]));
                    noiseDuckEnv_ = flushDenormal(sanitizeClamp(
                        noiseDuckEnv_ + ((sigAmp > noiseDuckEnv_) ? duckAtk : duckRel) * (sigAmp - noiseDuckEnv_),
                        0.0f, 4.0f));

                    const float p = engPink_.process();
                    const float density = (ep.noiseType == 1) ? 0.9965f : 0.9988f;
                    if (engRng_.nextFloat() > density)
                        engVinylCrack_ = engRng_.nextBipolar() * ((ep.noiseType == 1) ? 1.4f : 0.7f);
                    else
                        engVinylCrack_ *= 0.76f;

                    float ns = (ep.noiseType == 2) ? (engWhite_.process() * 0.35f + p * 0.5f) : (p * 0.8f + engVinylCrack_);
                    ns = engNoiseHp_.process(engNoiseLp_.process(ns)) * ep.noiseLevel01 * 0.28f;
                    if (ep.noiseMode == 2)
                        ns *= (1.0f - clamp(noiseDuckEnv_ * 3.5f, 0.0f, 0.88f));

                    dryL[i]  += ns;
                    dryR[i]  += ns * 0.92f;
                    sendL[i] += ns * 0.35f;
                    sendR[i] += ns * 0.32f;
                }
            }

            bool voiceBusyNow = false;
            for (int v = 0; v < kNumStabVoices; ++v)
            {
                if (voices_[v].isActive() || alloc_.isActive(v)) { voiceBusyNow = true; break; }
            }
            if (voiceBusyNow || hasContinuousNoise)
                idleSamples_ = 0;

            const bool fxActive = (idleSamples_ < idleThresholdSamples_);
            if (!fxActive)
            {
                if (!limiterAsleep_)
                {
                    safetyLimiter_.reset();
                    limiterAsleep_ = true;
                }
                // Keep smoothers & LFO phases coherent at negligible CPU cost while FX tails sleep
                for (int i = 0; i < chunk; ++i)
                {
                    dlyTimeLSmooth_.process();
                    dlyTimeRSmooth_.process();
                    stageGain5Smooth_.process();
                    masterSmooth_.process();
                }
                dlyPhaser_.advance(chunk);
                lfo3Phase_ = wrapPhase(lfo3Phase_ + lfo3Inc * (float)chunk);
                flutterPhase_ = wrapPhase(flutterPhase_ + flutterInc * (float)chunk);
                idleSamples_ += chunk;
                pos = chunkEnd;
                continue;
            }
            limiterAsleep_ = false;

            // Stage 4 peak: summed VCA dry voice bus (before Chorus)
            float chunkEnergyPeak = 0.0f;
            for (int i = 0; i < chunk; ++i)
            {
                const float dp = std::max(std::fabs(dryL[i]), std::fabs(dryR[i]));
                blockStagePeaks[4] = std::max(blockStagePeaks[4], dp);
                chunkEnergyPeak = std::max(chunkEnergyPeak, dp);
            }

            chorus_.process(sendL, sendR, chunk, chorusMix);
            if (chorusMix > 0.001f)
            {
                for (int i = 0; i < chunk; ++i)
                {
                    dryL[i] = lerp(dryL[i], sendL[i], chorusMix * 0.65f);
                    dryR[i] = lerp(dryR[i], sendR[i], chorusMix * 0.65f);
                }
            }

            float dlyTapL[kChunk];
            float dlyTapR[kChunk];
            const float wowDepthSamps = msToSamples(2.8f, sr_) * wowAmt;
            const bool doTapeWear = wowAmt > 0.05f;
            for (int i = 0; i < chunk; ++i)
            {
                lfo3Phase_ = wrapPhase(lfo3Phase_ + lfo3Inc);
                flutterPhase_ = wrapPhase(flutterPhase_ + flutterInc);
                const float wowL = (WavetableSine::lookup(lfo3Phase_) + 0.22f * WavetableSine::lookup(flutterPhase_)) * wowDepthSamps;
                float wowR = (WavetableSine::lookup(lfo3Phase_ + 0.37f) - 0.22f * WavetableSine::lookup(flutterPhase_)) * wowDepthSamps;

                if (doTapeWear)
                {
                    tapeWearWalk_ = clamp(tapeWearWalk_ + 0.0015f * (engRng_.nextBipolar() - tapeWearWalk_), -1.0f, 1.0f);
                    if (engRng_.nextFloat() > dropProbThresh)
                        tapeDropEnv_ = clamp(std::max(tapeDropEnv_, 0.35f + 0.45f * engRng_.nextFloat()), 0.0f, 1.0f);
                    else
                        tapeDropEnv_ = flushDenormal(tapeDropEnv_ * 0.9992f);
                    wowR += wowAmt * 0.45f * tapeWearWalk_;
                }
                else
                {
                    tapeDropEnv_ = 0.0f;
                }

                const float dtL = clamp(dlyTimeLSmooth_.process() + wowL, 8.0f, maxDly);
                const float dtR = clamp(dlyTimeRSmooth_.process() + wowR, 8.0f, maxDly);

                float tapL = tapeDlyL_.readLinear(dtL);
                float tapR = tapeDlyR_.readLinear(dtR);
                if (doTapeWear && tapeDropEnv_ > 0.002f)
                {
                    const float dropBlend = clamp(tapeDropEnv_ * wowAmt, 0.0f, 0.85f);
                    tapL = lerp(tapL, tapeDropLpL_.process(tapL) * (1.0f - 0.35f * dropBlend), dropBlend);
                    tapR = lerp(tapR, tapeDropLpR_.process(tapR) * (1.0f - 0.35f * dropBlend), dropBlend);
                }
                dlyTapL[i] = tapL;
                dlyTapR[i] = tapR;

                const float fltL = dlyLpL_.process(dlyHpL_.process(tapL));
                const float fltR = dlyLpR_.process(dlyHpR_.process(tapR));
                float fbL  = fastTanh((fltL * 0.72f + fltR * 0.28f) * effFdbk * 1.12f) * 0.92f;
                float fbR  = fastTanh((fltR * 0.72f + fltL * 0.28f) * effFdbk * 1.12f) * 0.92f;

                dlyPhaser_.processSample(fbL, fbR, dlyPhase01);

                // Soft-bound delay line write so stacked voice sends + 105% feedback stay bounded.
                const float writeL = fastTanh((sanitize(sendL[i]) + fbL) * 0.35f) * (1.0f / 0.35f);
                const float writeR = fastTanh((sanitize(sendR[i]) + fbR) * 0.35f) * (1.0f / 0.35f);
                tapeDlyL_.write(flushDenormal(writeL));
                tapeDlyR_.write(flushDenormal(writeR));
            }

            float outChunkL[kChunk];
            float outChunkR[kChunk];
            for (int i = 0; i < chunk; ++i)
            {
                outChunkL[i] = dryL[i] + dlyTapL[i] * dlyMix;
                outChunkR[i] = dryR[i] + dlyTapR[i] * dlyMix;
            }
            reverb_.process(sendL, sendR, dlyTapL, dlyTapR, outChunkL, outChunkR,
                            chunk, revMix, dlyToRev, revDecay, revDamp, revType);

            float* dstL = outL + pos;
            float* dstR = outR + pos;
            for (int i = 0; i < chunk; ++i)
            {
                const float fxComp = fxCompBase * stageGain5Smooth_.process();
                const float fxL = sanitizeClamp(outChunkL[i] * fxComp, -32.0f, 32.0f);
                const float fxR = sanitizeClamp(outChunkR[i] * fxComp, -32.0f, 32.0f);
                const float fxPeak = std::max(std::fabs(fxL), std::fabs(fxR));
                blockStagePeaks[5] = std::max(blockStagePeaks[5], fxPeak);

                const float g = masterSmooth_.process();
                float yL = fxL * g;
                float yR = fxR * g;
                blockStagePeaks[0] = std::max(blockStagePeaks[0], std::max(std::fabs(yL), std::fabs(yR)));

                // End-of-chain stereo-linked safety limiter (finite guard, DC block, lookahead -1 dBFS brickwall, sustained-RMS guard, hard clamp)
                safetyLimiter_.processSample(yL, yR);
                dstL[i] = yL;
                dstR[i] = yR;
                const float outP = std::max(std::fabs(yL), std::fabs(yR));
                chunkEnergyPeak = std::max(chunkEnergyPeak, std::max(fxPeak, outP));
                blockPeakL = std::max(blockPeakL, std::fabs(yL));
                blockPeakR = std::max(blockPeakR, std::fabs(yR));
            }

            if (voiceBusyNow || hasContinuousNoise || chunkEnergyPeak > 1e-5f)
                idleSamples_ = 0;
            else
                idleSamples_ += chunk;

            pos = chunkEnd;
        }

        // Update UI telemetry atomics
        uint32_t mask = 0;
        float maxFltEnv = 0.0f;
        for (int v = 0; v < kNumStabVoices; ++v)
        {
            if (voices_[v].isActive())
            {
                mask |= (1u << v);
                maxFltEnv = std::max(maxFltEnv, voices_[v].filtEnv.level());
            }
        }
        voiceActiveMask_.store(mask, std::memory_order_relaxed);
        liveEnvLevel_.store(maxFltEnv, std::memory_order_relaxed);
        livePwmPhase_.store(pwmLfoPhase_, std::memory_order_relaxed);
        liveLfo1Oct_.store(lastLfo1Oct, std::memory_order_relaxed);
        liveMorphMod_.store(WavetableSine::lookup(lfo2Phase_) * ep.lfoToMorph01 * 0.48f, std::memory_order_relaxed);
        audioActive_.store((mask != 0) || hasContinuousNoise || (idleSamples_ < idleThresholdSamples_), std::memory_order_relaxed);

        const float prevL = peakL_.load(std::memory_order_relaxed) * 0.88f;
        const float prevR = peakR_.load(std::memory_order_relaxed) * 0.88f;
        peakL_.store(std::max(blockPeakL, prevL), std::memory_order_relaxed);
        peakR_.store(std::max(blockPeakR, prevR), std::memory_order_relaxed);

        for (int s = 0; s < 6; ++s)
        {
            const float prevS = stagePeaks_[(size_t)s].load(std::memory_order_relaxed) * 0.88f;
            stagePeaks_[(size_t)s].store(std::max(blockStagePeaks[s], prevS), std::memory_order_relaxed);
        }
    }

    // Binary state serialization ("DUB3" header + program + 77 synth params)
    void saveState(std::vector<uint8_t>& out) const
    {
        out.clear();
        auto putU32 = [&out](uint32_t v) {
            for (int i = 0; i < 4; ++i) out.push_back((uint8_t)((v >> (i * 8)) & 0xFF));
        };
        auto putF32 = [&putU32](float f) {
            uint32_t bits = 0;
            std::memcpy(&bits, &f, 4);
            putU32(bits);
        };
        out.push_back('D'); out.push_back('U'); out.push_back('B'); out.push_back('3');
        putU32(1); // version 1
        putU32((uint32_t)currentProgram());
        putU32((uint32_t)numParams());
        for (int i = 0; i < numParams(); ++i)
        {
            putF32(getNormalised(i));
        }
    }

    bool loadState(const uint8_t* data, size_t size)
    {
        if (!data || size < 16 || std::memcmp(data, "DUB3", 4) != 0) return false;
        size_t pos = 4;
        auto getU32 = [&](uint32_t& v) {
            if (pos + 4 > size) return false;
            v = 0;
            for (int i = 0; i < 4; ++i) v |= ((uint32_t)data[pos + i]) << (i * 8);
            pos += 4;
            return true;
        };
        uint32_t ver = 0, prog = 0, count = 0;
        if (!getU32(ver) || !getU32(prog) || !getU32(count)) return false;
        if ((int)prog >= 0 && (int)prog < numPrograms())
            currentProgram_.store((int)prog, std::memory_order_relaxed);
        const uint32_t maxRead = std::min<uint32_t>(count, 1024u);
        for (uint32_t i = 0; i < maxRead; ++i)
        {
            uint32_t bits = 0;
            if (!getU32(bits)) break;
            float norm = 0.0f;
            std::memcpy(&norm, &bits, 4);
            if ((int)i < numParams())
                setNormalised((int)i, norm);
        }
        return true;
    }

    void readEngineParams(EngineParams& ep) const
    {
        ep.submerge      = get(kMacroSubmerge) * 0.01f;
        ep.dubThrow      = get(kMacroDubThrow) * 0.01f;
        ep.detDriftMacro = get(kMacroDetDrift) * 0.01f;
        ep.satGritMacro  = get(kMacroSatGrit) * 0.01f;

        ep.chordType     = getInt(kChordType);
        ep.chordSpread   = getInt(kChordSpread);
        ep.customIntervals[0] = getInt(kCustomSt1);
        ep.customIntervals[1] = getInt(kCustomSt2);
        ep.customIntervals[2] = getInt(kCustomSt3);
        ep.customIntervals[3] = getInt(kCustomSt4);
        ep.oscWaveMorph  = get(kOscWave) * 0.01f;
        ep.fmAmount      = get(kFmAmount) * 0.01f;
        ep.pwmDepth01    = get(kPwmDepth) * 0.01f;
        ep.envToPwm      = get(kEnvToPwm) * 0.01f;

        ep.voiceDetuneCents = clamp(get(kVoiceDetune) + ep.detDriftMacro * 24.0f, 0.0f, 50.0f);
        ep.analogDrift01    = clamp(get(kAnalogDrift) * 0.01f + ep.detDriftMacro * 0.55f, 0.0f, 1.0f);
        ep.stereoWidth01    = get(kStereoWidth) * 0.01f;
        ep.subLevel01       = get(kSubLevel) * 0.01f;
        ep.subWave          = getInt(kSubWave);

        ep.noiseType     = getInt(kNoiseType);
        ep.noiseLevel01  = clamp(get(kNoiseLevel) * 0.01f + ep.satGritMacro * 0.45f, 0.0f, 1.0f);
        ep.randomMod01   = get(kRandomMod) * 0.01f;

        ep.wsType        = getInt(kWsType);
        ep.wsDrive       = clamp(get(kWsDrive) * (1.0f + ep.satGritMacro * 2.2f), 1.0f, 20.0f);
        ep.wsBias        = get(kWsBias);
        ep.wsMix         = clamp(get(kWsMix) * 0.01f + ep.satGritMacro * 0.25f, 0.0f, 1.0f);

        ep.cutoffHz        = clamp(get(kCutoff) * std::pow(2.0f, -3.2f * ep.submerge), 40.0f, 12000.0f);
        ep.resonance01     = get(kResonance) * 0.01f;
        ep.filterDriveGain = dbToGain(clamp(get(kFilterDrive) + ep.satGritMacro * 6.0f, 0.0f, 15.0f));
        ep.envToCutoff     = get(kEnvToCutoff) * 0.01f;
        ep.resoGrit01      = clamp(get(kResoGrit) * 0.01f + ep.satGritMacro * 0.25f, 0.0f, 1.0f);
        ep.lfoToMorph01    = get(kLfoToMorph) * 0.01f;

        ep.bpCutoffHz = get(kBpCutoff);
        ep.bpReso01   = get(kBpResonance) * 0.01f;
        ep.bpMix01    = get(kBpMix) * 0.01f;
        ep.hpCutoffHz = get(kHpCutoff);
        ep.analogSlop01 = clamp(get(kAnalogSlop) * 0.01f + ep.detDriftMacro * 0.30f, 0.0f, 1.0f);

        ep.ampA = get(kAmpAtk);  ep.ampD = get(kAmpDec);  ep.ampS = get(kAmpSust) * 0.01f; ep.ampR = get(kAmpRel);
        ep.fltA = get(kFiltAtk); ep.fltD = get(kFiltDec); ep.fltS = get(kFiltSust) * 0.01f; ep.fltR = get(kFiltRel);

        ep.stageGain[0] = dbToGain(get(kStage1Gain));
        ep.stageGain[1] = dbToGain(get(kStage2Gain));
        ep.stageGain[2] = dbToGain(get(kStage3Gain));
        ep.stageGain[3] = dbToGain(get(kStage4Gain));
        ep.stageGain[4] = dbToGain(get(kStage5Gain));

        ep.chordStrumMs = get(kChordStrum);
        ep.noiseMode    = getInt(kNoiseMode);
        ep.oversample2x = (getInt(kOversample) != 0);
    }

private:
    void addParam(const ParamSpec& p)
    {
        const size_t idx = params_.size();
        params_.push_back(p);
        if (idx < kNumParams)
            normValues_[idx].store(p.toNormalised(p.def), std::memory_order_relaxed);
    }

    void addProgram(const char* name, std::vector<float> plainValues)
    {
        PresetProgram pr;
        pr.name = name;
        pr.plainValues = std::move(plainValues);
        programs_.push_back(std::move(pr));
    }

    void snapSmoothers()
    {
        EngineParams ep;
        readEngineParams(ep);
        cutSmooth_.snap(ep.cutoffHz);
        hpCutSmooth_.snap(ep.hpCutoffHz);
        detSmooth_.snap(ep.voiceDetuneCents);
        wsDriveSmooth_.snap(ep.wsDrive);
        dlyTimeLSmooth_.snap(msToSamples(get(kDelayTimeL), sr_));
        dlyTimeRSmooth_.snap(msToSamples(get(kDelayTimeR), sr_));
        masterSmooth_.snap(dbToGain(get(kMaster)));
        stageGain5Smooth_.snap(ep.stageGain[4]);
    }

    void handleMidi(const SynthMidiEvent& ev, const EngineParams& ep)
    {
        ctl_.handle(ev);
        if (ev.isNoteOn())
        {
            bool stolen = false;
            const int v = alloc_.noteOn(ev.note(), ev.velocity(), &stolen);
            voices_[v].start(ev.note(), ev.velocity(), stolen, ep);
        }
        else if (ev.isNoteOff())
        {
            const int v = alloc_.noteOff(ev.note());
            if (v >= 0) voices_[v].release();
        }
        else if (ev.isController() && ev.controller() == cc::Sustain)
        {
            alloc_.setSustain(ev.controllerValue() >= 64, [this](int v) { voices_[v].release(); });
        }
        else if (ev.isPitchBend())
        {
            alloc_.setPitchBend(ev.pitchBend());
        }
        else if (ev.isAllNotesOff())
        {
            if (ev.controller() == 120)
            {
                alloc_.reset();
                for (auto& v : voices_) v.reset();
                chorus_.reset();
                tapeDlyL_.reset();
                tapeDlyR_.reset();
                dlyHpL_.reset();
                dlyHpR_.reset();
                dlyLpL_.reset();
                dlyLpR_.reset();
                tapeDropLpL_.reset();
                tapeDropLpR_.reset();
                tapeWearWalk_ = 0.0f;
                tapeDropEnv_ = 0.0f;
                dlyPhaser_.reset();
                reverb_.reset();
                safetyLimiter_.reset();
            }
            else
            {
                alloc_.allNotesOff([this](int v) { voices_[v].release(); });
            }
        }
    }

    void renderVoices(float* dryL, float* dryR, float* sendL, float* sendR, int n,
                      const EngineParams& ep, float* ioBlockStagePeaks)
    {
        const float bendSt = alloc_.bendSemitones();

        int activeCount = 0;
        int lowestVoiceHeld = -1;
        float lowestPitchHeld = 1e9f;
        int lowestVoiceAny = -1;
        float lowestPitchAny = 1e9f;

        for (int v = 0; v < kNumStabVoices; ++v)
        {
            if (!voices_[v].isActive() && !alloc_.isActive(v)) continue;
            ++activeCount;
            const float p = voices_[v].rootNote;
            if (!voices_[v].ampEnv.isReleasing() && p < lowestPitchHeld)
            {
                lowestPitchHeld = p;
                lowestVoiceHeld = v;
            }
            if (p < lowestPitchAny)
            {
                lowestPitchAny = p;
                lowestVoiceAny = v;
            }
        }

        const int lowestVoiceIdx = (lowestVoiceHeld >= 0) ? lowestVoiceHeld : lowestVoiceAny;
        const float polyGain = (activeCount > 1) ? (1.0f / std::pow((float)activeCount, 0.42f)) : 1.0f;

        float sumSq[3] = {0.0f, 0.0f, 0.0f};
        for (int v = 0; v < kNumStabVoices; ++v)
        {
            if (!voices_[v].isActive() && !alloc_.isActive(v)) continue;
            float vPeaks[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            voices_[v].render(dryL, dryR, sendL, sendR, n, ep, bendSt,
                              (v == lowestVoiceIdx), polyGain, vPeaks);
            sumSq[0] += vPeaks[0] * vPeaks[0];
            sumSq[1] += vPeaks[1] * vPeaks[1];
            sumSq[2] += vPeaks[2] * vPeaks[2];
            if (!voices_[v].isActive()) alloc_.voiceFinished(v);
        }

        if (ioBlockStagePeaks)
        {
            ioBlockStagePeaks[1] = std::max(ioBlockStagePeaks[1], std::sqrt(sumSq[0]));
            ioBlockStagePeaks[2] = std::max(ioBlockStagePeaks[2], std::sqrt(sumSq[1]));
            ioBlockStagePeaks[3] = std::max(ioBlockStagePeaks[3], std::sqrt(sumSq[2]));
        }
    }

    void buildFactoryPrograms()
    {
        auto makeBase = [this]()
        {
            std::vector<float> v((size_t)numParams());
            for (int i = 0; i < numParams(); ++i) v[(size_t)i] = param(i).def;
            return v;
        };

        // 1. Sub Dub Stab
        {
            auto v = makeBase();
            v[kMacroSubmerge] = 0.0f; v[kMacroDetDrift] = 35.0f; v[kMacroSatGrit] = 28.0f;
            v[kChordType] = 1; v[kChordSpread] = 1; v[kOscWave] = 48.0f; v[kFmAmount] = 15.0f;
            v[kWsType] = 0; v[kWsDrive] = 5.2f; v[kCutoff] = 560.0f; v[kResonance] = 48.0f;
            v[kEnvToCutoff] = 68.0f; v[kSubLevel] = 68.0f; v[kNoiseLevel] = 26.0f;
            v[kBpCutoff] = 820.0f; v[kBpMix] = 26.0f;
            v[kChorusMix] = 32.0f; v[kDelayFeedback] = 68.0f; v[kDelayDamping] = 1900.0f;
            v[kDelayMix] = 46.0f; v[kDelayToReverb] = 52.0f;
            v[kReverbMix] = 42.0f; v[kReverbDecay] = 5.2f; v[kReverbDamp] = 75.0f;
            v[kHpCutoff] = 35.0f; v[kAnalogSlop] = 28.0f;
            addProgram("Sub Dub Stab", v);
        }

        // 2. Submerged 9th (from presets/untitled6.fst)
        {
            auto v = makeBase();
            v[kMacroSubmerge] = 47.333f; v[kMacroDetDrift] = 58.0f; v[kMacroSatGrit] = 22.0f;
            v[kChordType] = 2; v[kChordSpread] = 2; v[kOscWave] = 61.0f; v[kFmAmount] = 15.0f;
            v[kWsType] = 0; v[kWsDrive] = 9.911f; v[kCutoff] = 740.0f; v[kResonance] = 36.0f;
            v[kVoiceDetune] = 22.0f; v[kAnalogDrift] = 55.0f; v[kStereoWidth] = 54.667f; v[kSubLevel] = 100.0f;
            v[kNoiseLevel] = 52.0f;
            v[kAmpAtk] = 269.194f; v[kAmpDec] = 4909.392f; v[kAmpSust] = 29.245f; v[kAmpRel] = 420.0f;
            v[kFiltAtk] = 22.0f; v[kFiltDec] = 360.0f; v[kFiltRel] = 320.0f;
            v[kChorusMix] = 56.0f; v[kDelayTimeR] = 168.212f; v[kDelayFeedback] = 74.0f; v[kDelayDamping] = 2200.0f;
            v[kDelayMix] = 52.0f; v[kWowFlutter] = 55.0f; v[kDelayToReverb] = 68.0f;
            v[kReverbMix] = 58.0f; v[kReverbDecay] = 6.8f; v[kReverbDamp] = 78.0f;
            v[kPwmDepth] = 34.0f; v[kHpCutoff] = 65.0f; v[kAnalogSlop] = 70.667f; v[kLfoToMorph] = 35.0f;
            addProgram("Submerged 9th", v);
        }

        // 3. Lo-Fi 12-Bit Crush
        {
            auto v = makeBase();
            v[kMacroSatGrit] = 52.0f;
            v[kChordType] = 6; v[kChordSpread] = 1; v[kOscWave] = 78.0f; v[kFmAmount] = 20.0f;
            v[kWsType] = 2; v[kWsDrive] = 8.5f; v[kWsMix] = 85.0f;
            v[kNoiseType] = 1; v[kNoiseLevel] = 45.0f;
            v[kCutoff] = 950.0f; v[kResonance] = 44.0f; v[kSubWave] = 1; v[kSubLevel] = 62.0f;
            v[kAmpSust] = 55.0f; v[kAmpRel] = 950.0f;
            v[kFiltSust] = 35.0f; v[kFiltRel] = 750.0f;
            v[kHpCutoff] = 55.0f; v[kAnalogSlop] = 30.0f;
            addProgram("Lo-Fi 12-Bit", v);
        }

        // 4. Crushed Wash (from presets/untitled2.fst)
        {
            auto v = makeBase();
            v[kMaster] = 1.6f;
            v[kMacroSubmerge] = 10.667f; v[kMacroDetDrift] = 42.0f; v[kMacroSatGrit] = 33.333f;
            v[kChordType] = 3; v[kChordSpread] = 0; v[kOscWave] = 64.0f; v[kFmAmount] = 77.333f;
            v[kWsType] = 2; v[kWsDrive] = 6.280f; v[kCutoff] = 1179.831f; v[kResonance] = 19.633f; v[kEnvToCutoff] = 4.0f;
            v[kVoiceDetune] = 36.667f; v[kAnalogDrift] = 65.333f; v[kStereoWidth] = 35.0f; v[kSubLevel] = 80.0f;
            v[kNoiseLevel] = 76.667f; v[kRandomMod] = 50.667f;
            v[kWsBias] = 0.327f; v[kWsMix] = 52.0f; v[kFilterDrive] = 6.560f; v[kResoGrit] = 11.333f;
            v[kCustomSt1] = 5;
            v[kBpCutoff] = 522.348f; v[kBpResonance] = 36.133f; v[kBpMix] = 54.0f;
            v[kLfo1ToCutoff] = 72.667f; v[kLfo1Rate] = 0.016f; v[kLfo2ToPanDet] = 40.0f; v[kLfo2Rate] = 0.014f; v[kLfo3ToDelay] = 61.333f;
            v[kAmpAtk] = 230.014f; v[kAmpDec] = 8000.0f; v[kAmpSust] = 100.0f; v[kAmpRel] = 7505.043f;
            v[kFiltAtk] = 6.742f; v[kFiltDec] = 5016.203f; v[kFiltSust] = 100.0f; v[kFiltRel] = 747.956f;
            v[kChorusMix] = 63.0f; v[kDelayTimeL] = 151.472f; v[kDelayFeedback] = 52.5f; v[kDelayMix] = 57.333f;
            v[kWowFlutter] = 54.667f; v[kDelayToReverb] = 0.0f; v[kReverbMix] = 100.0f; v[kReverbDecay] = 6.973f; v[kReverbDamp] = 64.0f;
            v[kPwmDepth] = 71.333f; v[kEnvToPwm] = 98.667f; v[kHpCutoff] = 135.156f; v[kAnalogSlop] = 68.667f; v[kLfoToMorph] = 82.667f;
            addProgram("Crushed Wash", v);
        }

        // 5. Deep Spring (from presets/deep1.fst)
        {
            auto v = makeBase();
            v[kMacroSubmerge] = 16.667f; v[kMacroDubThrow] = 24.0f; v[kMacroDetDrift] = 58.0f; v[kMacroSatGrit] = 46.0f;
            v[kChordType] = 0; v[kChordSpread] = 0; v[kOscWave] = 65.0f; v[kFmAmount] = 52.0f;
            v[kWsType] = 1; v[kWsDrive] = 1.0f; v[kCutoff] = 1124.313f; v[kResonance] = 44.333f; v[kEnvToCutoff] = 67.333f;
            v[kVoiceDetune] = 36.667f; v[kAnalogDrift] = 76.333f; v[kStereoWidth] = 88.0f; v[kSubLevel] = 41.0f;
            v[kNoiseLevel] = 0.0f; v[kWsBias] = 0.013f; v[kFilterDrive] = 0.0f; v[kResoGrit] = 0.0f;
            v[kBpCutoff] = 150.0f; v[kBpResonance] = 0.0f; v[kBpMix] = 0.0f;
            v[kLfo1ToCutoff] = 55.333f; v[kLfo3ToDelay] = 0.0f;
            v[kAmpAtk] = 198.119f; v[kAmpDec] = 4754.301f; v[kAmpSust] = 100.0f; v[kAmpRel] = 7266.629f;
            v[kFiltAtk] = 2892.976f; v[kFiltDec] = 3909.976f; v[kFiltSust] = 78.302f; v[kFiltRel] = 890.879f;
            v[kChorusMix] = 72.667f; v[kDelayTimeL] = 399.063f; v[kDelayFeedback] = 74.0f; v[kDelayDamping] = 2200.0f;
            v[kDelayMix] = 81.333f; v[kWowFlutter] = 73.667f; v[kDelayToReverb] = 68.0f;
            v[kReverbMix] = 58.0f; v[kReverbDecay] = 6.8f; v[kReverbDamp] = 78.0f;
            v[kPwmDepth] = 78.0f; v[kEnvToPwm] = 68.0f; v[kAnalogSlop] = 82.0f;
            v[kStage5Gain] = 0.554f; v[kLfoToMorph] = 35.0f; v[kDelayPhase] = 70.667f; v[kReverbType] = 1;
            addProgram("Deep Spring", v);
        }

        // 6. Init Clean (everything off: open filter, no drive/FX/macros)
        {
            auto v = makeBase();
            v[kMacroSubmerge] = 0.0f; v[kMacroDubThrow] = 0.0f; v[kMacroDetDrift] = 0.0f; v[kMacroSatGrit] = 0.0f;
            v[kChordType] = 1; v[kChordSpread] = 0; v[kChordStrum] = 0.0f;
            v[kOscWave] = 50.0f; v[kFmAmount] = 0.0f;
            v[kPwmDepth] = 0.0f; v[kEnvToPwm] = 0.0f; v[kLfoToMorph] = 0.0f;
            v[kWsType] = 0; v[kWsDrive] = 1.0f; v[kWsBias] = 0.0f; v[kWsMix] = 0.0f;
            v[kCutoff] = 12000.0f; v[kResonance] = 0.0f; v[kFilterDrive] = 0.0f;
            v[kEnvToCutoff] = 0.0f; v[kResoGrit] = 0.0f;
            v[kBpMix] = 0.0f; v[kHpCutoff] = 20.0f;
            v[kVoiceDetune] = 0.0f; v[kAnalogDrift] = 0.0f; v[kAnalogSlop] = 0.0f; v[kRandomMod] = 0.0f;
            v[kSubLevel] = 0.0f; v[kNoiseMode] = 0; v[kNoiseLevel] = 0.0f;
            v[kOversample] = 1;
            v[kLfo1Mode] = 0; v[kLfo1Div] = 3;
            v[kLfo1ToCutoff] = 0.0f; v[kLfo2ToPanDet] = 0.0f; v[kLfo3ToDelay] = 0.0f;
            v[kAmpAtk] = 2.0f; v[kAmpDec] = 220.0f; v[kAmpSust] = 100.0f; v[kAmpRel] = 120.0f;
            v[kFiltSust] = 100.0f;
            v[kChorusMix] = 0.0f; v[kDelayMix] = 0.0f; v[kDelayFeedback] = 0.0f; v[kWowFlutter] = 0.0f;
            v[kDelayPhase] = 0.0f; v[kDelayToReverb] = 0.0f; v[kReverbType] = 0; v[kReverbMix] = 0.0f;
            addProgram("Init Clean", v);
        }
    }

    std::vector<ParamSpec> params_;
    std::array<std::atomic<float>, kNumParams> normValues_{};
    std::vector<PresetProgram> programs_;
    std::atomic<int> currentProgram_{0};

    std::atomic<int>   pendingPitchBend_{0};
    std::atomic<bool>  hasPendingPitchBend_{false};
    std::atomic<int>   pendingSustain_{0};
    std::atomic<bool>  hasPendingSustain_{false};
    std::atomic<float> modWheelNorm_{0.0f};

    std::atomic<int>   desiredAuditionNote_{-1};
    int                activeAuditionNote_ = -1;
    std::atomic<bool>  panicRequested_{false};

    std::atomic<uint32_t> voiceActiveMask_{0};
    std::atomic<float>    peakL_{0.0f};
    std::atomic<float>    peakR_{0.0f};
    std::array<std::atomic<float>, 6> stagePeaks_{};
    std::atomic<float>    liveEnvLevel_{0.0f};
    std::atomic<float>    livePwmPhase_{0.15f};
    std::atomic<float>    liveLfo1Oct_{0.0f};
    std::atomic<float>    liveMorphMod_{0.0f};
    std::atomic<bool>     audioActive_{false};

    double sr_ = 44100.0;
    VoiceAllocator<kNumStabVoices> alloc_;
    ChordStabVoice voices_[kNumStabVoices];
    Smoother cutSmooth_, hpCutSmooth_, detSmooth_, wsDriveSmooth_, dlyTimeLSmooth_, dlyTimeRSmooth_, masterSmooth_, stageGain5Smooth_;
    float lfo1Phase_ = 0.0f, lfo2Phase_ = 0.33f, lfo3Phase_ = 0.67f, pwmLfoPhase_ = 0.15f, flutterPhase_ = 0.0f;
    float lfo1ShTarget_ = 0.0f, lfo1ShSmooth_ = 0.0f;

    Xorshift32 engRng_;
    PinkNoise engPink_;
    WhiteNoise engWhite_;
    OnePoleLP engNoiseLp_;
    OnePoleHP engNoiseHp_;
    float engVinylCrack_ = 0.0f;
    float noiseDuckEnv_ = 0.0f;

    BbdStereoChorus chorus_;
    DelayLine tapeDlyL_, tapeDlyR_;
    OnePoleHP dlyHpL_, dlyHpR_;
    OnePoleLP dlyLpL_, dlyLpR_;
    OnePoleLP tapeDropLpL_, tapeDropLpR_;
    DelayLoopPhaser dlyPhaser_;
    float tapeWearWalk_ = 0.0f, tapeDropEnv_ = 0.0f;
    DubReverb reverb_;
    StereoSafetyLimiter safetyLimiter_;
    MidiControllers ctl_;
    int idleSamples_ = 0;
    int idleThresholdSamples_ = 22050;
    bool limiterAsleep_ = true;
};

} // namespace dubsynth

#endif // DUB_SYNTH_ENGINE_H
