// test_dsp_safety.cpp - Adversarial Hearing/Speaker Safety & DSP Stability Test Suite.
//
// SPDX-License-Identifier: MIT
//
// Verifies:
//   1. Bit-exact IEEE-754 finite guards (immune to /fp:fast and -ffast-math)
//   2. Phase wrapping & wavetable bounds on NaN, +-Inf, tiny negatives, and huge values
//   3. DelayLine huge-allocation no-hang guard + NaN/Inf/spike recovery
//   4. Filter integrators (LadderLP24 with max reso + max resoGrit, SVF, Biquad, HalfBand2x, DCBlocker)
//      under max resonance, fast sweeps, and mid-stream NaN / +-Inf / +-1000 DC spikes
//   5. Feedback loops (DelayLoopPhaser, DubReverb Plate FDN & Dub Spring, BbdStereoChorus)
//      under max decay/mix and mid-stream NaN / +-Inf / huge spikes
//   6. StereoSafetyLimiter: exact latency across sample rates, unity transparency below threshold,
//      zero-overshoot -1.0 dBFS brickwall peak ceiling, stereo linking, DC rejection,
//      mid-stream NaN/+-Inf/spike recovery, gentle sustained-RMS guard, and clean reset()
//   7. Full DubSynthEngine worst-case torture scenarios across 44.1/48/96/192 kHz,
//      1x Eco & 2x HQ, Plate & Spring, all 3 waveshapers, rapid sweeps, sustained 8-voice overload,
//      corrupt NaN/+-Inf state & parameter injection, and instant panic/reset silence.

#include "../src/DubSynthEngine.h"
#include "../src/dsp/adsr.h"
#include "../src/dsp/biquad.h"
#include "../src/dsp/lfo.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

using namespace mpc::dsp;
using namespace dubsynth;

static int gFailures = 0;

#define CHECK(cond, msg, ...)                                                     \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "FAIL [%s:%d]: " msg "\n", __FILE__, __LINE__,   \
                         ##__VA_ARGS__);                                          \
            ++gFailures;                                                          \
        }                                                                         \
    } while (0)

static float makeFloatBits(uint32_t bits)
{
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

static double makeDoubleBits(uint64_t bits)
{
    double d = 0.0;
    std::memcpy(&d, &bits, sizeof(d));
    return d;
}

static void testBitExactFiniteGuards()
{
    const float qNan  = makeFloatBits(0x7FC00000u);
    const float sNan  = makeFloatBits(0x7FA00001u);
    const float nNan  = makeFloatBits(0xFFC00000u);
    const float pInf  = makeFloatBits(0x7F800000u);
    const float nInf  = makeFloatBits(0xFF800000u);
    const float subn  = makeFloatBits(0x00000001u);

    CHECK(!isFiniteFloat(qNan), "qNaN must be non-finite");
    CHECK(!isFiniteFloat(sNan), "sNaN must be non-finite");
    CHECK(!isFiniteFloat(nNan), "-qNaN must be non-finite");
    CHECK(!isFiniteFloat(pInf), "+Inf must be non-finite");
    CHECK(!isFiniteFloat(nInf), "-Inf must be non-finite");
    CHECK(isFiniteFloat(0.0f) && isFiniteFloat(-0.0f) && isFiniteFloat(1.0f) && isFiniteFloat(subn),
          "normal and subnormal floats must be finite");

    CHECK(sanitize(qNan) == 0.0f && sanitize(pInf) == 0.0f && sanitize(nInf) == 0.0f,
          "sanitize(float) must zero non-finite inputs");
    CHECK(flushDenormal(qNan) == 0.0f && flushDenormal(pInf) == 0.0f && flushDenormal(subn) == 0.0f,
          "flushDenormal must clear NaN, Inf, and subnormals");
    CHECK(isFiniteFloat(fastTanh(qNan)) && fastTanh(qNan) == 0.0f, "fastTanh(NaN) must return 0");
    CHECK(fastTanh(pInf) == 1.0f && fastTanh(nInf) == -1.0f, "fastTanh(+-Inf) must return +-1");
    CHECK(softClip(qNan) == 0.0f && softClip(pInf) == 0.0f && softClip(nInf) == 0.0f,
          "softClip must sanitize non-finite inputs");

    const double dNan = makeDoubleBits(0x7FF8000000000000ULL);
    const double dInf = makeDoubleBits(0x7FF0000000000000ULL);
    CHECK(!isFiniteDouble(dNan) && !isFiniteDouble(dInf) && isFiniteDouble(48000.0),
          "isFiniteDouble must inspect IEEE-754 exponent bits");

    // Phase-wrap regression: tiny negative (-1e-9f) previously rounded to 1.0f and caused OOB table read
    const float tinyNeg = -1.0e-9f;
    const float wrappedTiny = wrapPhase(tinyNeg);
    CHECK(isFiniteFloat(wrappedTiny) && wrappedTiny >= 0.0f && wrappedTiny < 1.0f,
          "wrapPhase(-1e-9f) out of [0, 1): %.9g", wrappedTiny);
    CHECK(wrapPhase(qNan) == 0.0f && wrapPhase(pInf) == 0.0f && wrapPhase(nInf) == 0.0f,
          "wrapPhase non-finite must return 0");
    const float wrappedHuge = wrapPhase(1.0e30f);
    CHECK(isFiniteFloat(wrappedHuge) && wrappedHuge >= 0.0f && wrappedHuge < 1.0f,
          "wrapPhase(1e30f) out of [0, 1): %.9g", wrappedHuge);

    const float badPhases[] = { qNan, pInf, nInf, tinyNeg, -1.0e-20f, 1.0f, -1.0f, 1.0e30f, -1.0e30f };
    for (float bp : badPhases)
    {
        const float s = WavetableSine::lookup(bp);
        CHECK(isFiniteFloat(s) && std::fabs(s) <= 1.001f, "WavetableSine::lookup(%g) bad: %g", bp, s);
    }

    CHECK(isFiniteFloat(ppqPhase(dNan, 1.0f)) && isFiniteFloat(ppqPhase(1.0e25, 0.25f)) &&
          isFiniteFloat(ppqPhase(10.0, 0.0f)),
          "ppqPhase must stay finite on NaN/huge/zero");

    std::printf("[SAFETY] 1. Bit-exact IEEE-754 finite & phase-wrap guards OK\n");
}

static void testFilterAndFeedbackPrimitives()
{
    const float qNan = makeFloatBits(0x7FC00000u);
    const float pInf = makeFloatBits(0x7F800000u);
    const float nInf = makeFloatBits(0xFF800000u);

    // DelayLine huge size no-hang & spike/NaN recovery
    {
        DelayLine dl;
        dl.prepare(2000000000); // previously risked signed overflow / hang
        CHECK(dl.isPrepared() && dl.maxDelay() <= DelayLine::kMaxSupportedDelay,
              "DelayLine must clamp huge delay size without hanging");
        dl.prepare(256);
        dl.write(qNan);
        dl.write(pInf);
        dl.write(nInf);
        dl.write(1.0e12f);
        for (int i = 0; i < 64; ++i)
        {
            const float a = dl.readLinear(i == 0 ? qNan : (float)i);
            const float b = dl.readAllpass(i == 1 ? pInf : (float)i + 0.37f);
            CHECK(isFiniteFloat(a) && std::fabs(a) <= 64.0f, "DelayLine::readLinear unstable: %g", a);
            CHECK(isFiniteFloat(b) && std::fabs(b) <= 64.0f, "DelayLine::readAllpass unstable: %g", b);
            dl.write(0.0f);
        }
    }

    // LadderLP24 max resonance + max resoGrit + fast cutoff sweeps + mid-stream NaN/Inf/DC spikes
    for (double sr : {44100.0, 96000.0, 192000.0})
    {
        LadderLP24 ladder;
        ladder.setSampleRate(sr);
        float maxAbs = 0.0f;
        for (int i = 0; i < 8192; ++i)
        {
            // Rapid cutoff sweep across full range including near Nyquist
            const float cut = 30.0f + 17970.0f * (0.5f + 0.5f * std::sin((float)i * 0.13f));
            ladder.set(cut, 0.96f, 6.0f);
            float x = std::sin((float)i * 0.25f) * 2.0f;
            if (i == 500)  x = qNan;
            if (i == 1000) x = pInf;
            if (i == 1500) x = nInf;
            if (i == 2000) x = 1000.0f;
            if (i == 2500) x = -1000.0f;
            const float y = ladder.process(x, 0.45f, 1.0f);
            CHECK(isFiniteFloat(y) && std::fabs(y) <= 8.01f,
                  "LadderLP24 unstable at sr=%.0f sample %d: %g", sr, i, y);
            maxAbs = std::max(maxAbs, std::fabs(y));
        }

        // Verify silent ladder with max resoGrit does NOT inject static DC offset
        ladder.reset();
        ladder.set(800.0f, 0.95f, 4.0f);
        float silentMax = 0.0f;
        for (int i = 0; i < 1024; ++i)
            silentMax = std::max(silentMax, std::fabs(ladder.process(0.0f, 0.0f, 1.0f)));
        CHECK(silentMax < 1.0e-5f, "LadderLP24 silent DC offset with max resoGrit: %g", silentMax);
    }

    // SVF, Biquad, HalfBand2x, TenHzDCBlocker spike & NaN recovery
    {
        SVF svf;
        svf.setSampleRate(96000.0);
        svf.setDrive(12.0f);
        Biquad bq;
        bq.setCoeffs(BiquadCoeffs::peak(96000.0, 19500.0f, 20.0f, 24.0f));
        HalfBand2x hb;
        TenHzDCBlocker dc;
        dc.setSampleRate(96000.0);

        for (int i = 0; i < 4096; ++i)
        {
            const float cut = 20.0f + 19980.0f * (0.5f + 0.5f * std::sin((float)i * 0.19f));
            svf.set(cut, 1.0f);
            float x = 0.8f * std::sin((float)i * 0.1f);
            if (i == 300) x = qNan;
            if (i == 600) x = pInf;
            if (i == 900) x = -1.0e6f;

            float lp, bp, hp;
            svf.processAll(x, lp, bp, hp);
            CHECK(isFiniteFloat(lp) && isFiniteFloat(bp) && isFiniteFloat(hp),
                  "SVF non-finite at sample %d", i);
            const float bqy = bq.process(x);
            CHECK(isFiniteFloat(bqy), "Biquad non-finite at sample %d", i);
            float u0, u1;
            hb.upsample(x, u0, u1);
            const float hby = hb.downsample(u0, u1);
            CHECK(isFiniteFloat(hby), "HalfBand2x non-finite at sample %d", i);
            const float dcy = dc.process(x);
            CHECK(isFiniteFloat(dcy), "TenHzDCBlocker non-finite at sample %d", i);
        }
    }

    // DelayLoopPhaser & DubReverb (Plate + Spring) under max decay + NaN/Inf/huge spike injection
    {
        DelayLoopPhaser phaser;
        phaser.prepare(96000.0);
        for (int i = 0; i < 4096; ++i)
        {
            float l = (i == 100) ? qNan : ((i == 200) ? pInf : ((i == 300) ? 1000.0f : 0.9f));
            float r = (i == 150) ? nInf : ((i == 250) ? -1000.0f : -0.9f);
            phaser.processSample(l, r, 1.0f);
            CHECK(isFiniteFloat(l) && isFiniteFloat(r) && std::fabs(l) <= 8.01f && std::fabs(r) <= 8.01f,
                  "DelayLoopPhaser unstable at sample %d: L=%g R=%g", i, l, r);
        }

        DubReverb rev;
        rev.prepare(48000.0);
        for (int revType = 0; revType <= 1; ++revType)
        {
            rev.reset();
            constexpr int kN = 128;
            float inL[kN], inR[kN], dlyL[kN], dlyR[kN], outL[kN], outR[kN];
            for (int blk = 0; blk < 200; ++blk)
            {
                for (int i = 0; i < kN; ++i)
                {
                    inL[i] = (blk < 60) ? 4.0f * std::sin((float)(blk * kN + i) * 0.07f) : 0.0f;
                    inR[i] = (blk < 60) ? 4.0f * std::cos((float)(blk * kN + i) * 0.09f) : 0.0f;
                    dlyL[i] = inL[i];
                    dlyR[i] = inR[i];
                    outL[i] = 0.0f;
                    outR[i] = 0.0f;
                }
                if (blk == 10) { inL[5] = qNan; dlyR[6] = pInf; }
                if (blk == 20) { inR[3] = nInf; inL[4] = 1.0e9f; }
                rev.process(inL, inR, dlyL, dlyR, outL, outR, kN, 1.0f, 1.0f, 8.0f, 0.0f, revType);
                for (int i = 0; i < kN; ++i)
                {
                    CHECK(isFiniteFloat(outL[i]) && isFiniteFloat(outR[i]) &&
                          std::fabs(outL[i]) <= 8.01f && std::fabs(outR[i]) <= 8.01f,
                          "DubReverb(type=%d) unstable at blk %d[%d]: L=%g R=%g",
                          revType, blk, i, outL[i], outR[i]);
                }
            }
        }
    }

    std::printf("[SAFETY] 2. Filter integrators, DelayLine, Phaser & Reverb stability OK\n");
}

static void testStereoSafetyLimiter()
{
    const float qNan = makeFloatBits(0x7FC00000u);
    const float pInf = makeFloatBits(0x7F800000u);
    const float nInf = makeFloatBits(0xFF800000u);
    constexpr float kMaxAllowed = StereoSafetyLimiter::kPeakCeiling + 1.0e-5f; // ~0.89126 (-1.0 dBFS)

    // 1. Exact latency alignment across sample rates
    for (double sr : {44100.0, 48000.0, 96000.0, 192000.0})
    {
        StereoSafetyLimiter lim;
        lim.prepare(sr);
        const int lat = lim.latencySamples();
        CHECK(lat > 0 && lat == StereoSafetyLimiter::computeLookaheadSamples(sr),
              "Latency mismatch at sr=%.0f: %d", sr, lat);

        int peakIdx = -1;
        float peakVal = 0.0f;
        for (int i = 0; i < lat + 32; ++i)
        {
            float l = (i == 0) ? 0.5f : 0.0f;
            float r = (i == 0) ? 0.5f : 0.0f;
            lim.processSample(l, r);
            if (l > peakVal) { peakVal = l; peakIdx = i; }
        }
        CHECK(peakIdx == lat && peakVal > 0.45f,
              "Impulse alignment failed at sr=%.0f: peakIdx=%d expected=%d peakVal=%.4f",
              sr, peakIdx, lat, peakVal);
    }

    // 2. Unity transparency below threshold (-12 dBFS sine)
    {
        StereoSafetyLimiter lim;
        lim.prepare(48000.0);
        float peakOut = 0.0f;
        for (int i = 0; i < 4800; ++i)
        {
            float l = 0.25f * std::sin(kTwoPi * 440.0f * (float)i / 48000.0f);
            float r = 0.25f * std::cos(kTwoPi * 440.0f * (float)i / 48000.0f);
            lim.processSample(l, r);
            if (i > 2000) peakOut = std::max(peakOut, std::max(std::fabs(l), std::fabs(r)));
        }
        CHECK(std::fabs(peakOut - 0.25f) < 0.01f, "Sub-ceiling transparency degraded: peak=%.4f", peakOut);
    }

    // 3. Zero-overshoot brickwall ceiling + stereo linking + mid-stream NaN/+-Inf/DC spikes
    {
        StereoSafetyLimiter lim;
        lim.prepare(48000.0);
        float maxPeak = 0.0f;
        for (int i = 0; i < 8000; ++i)
        {
            float l = 0.2f * std::sin(kTwoPi * 300.0f * (float)i / 48000.0f);
            float r = 0.1f * std::sin(kTwoPi * 300.0f * (float)i / 48000.0f);
            if (i == 500)  { l = 30.0f; r = 0.5f; } // Sudden +30 dBFS step on L only
            if (i == 1000) { l = qNan;  r = 0.2f; }
            if (i == 1500) { l = pInf;  r = nInf; }
            if (i == 2000) { l = 1.0e20f; r = -1.0e20f; }
            lim.processSample(l, r);
            CHECK(isFiniteFloat(l) && isFiniteFloat(r), "SafetyLimiter non-finite at sample %d", i);
            CHECK(std::fabs(l) <= kMaxAllowed && std::fabs(r) <= kMaxAllowed,
                  "SafetyLimiter exceeded -1 dBFS ceiling at sample %d: L=%.6f R=%.6f", i, l, r);
            maxPeak = std::max(maxPeak, std::max(std::fabs(l), std::fabs(r)));
        }
        CHECK(maxPeak <= kMaxAllowed, "SafetyLimiter maxPeak exceeded ceiling: %.6f", maxPeak);

        // Stereo-linking check: overload on L (4.0) with R (1.0) must keep L/R ratio ~4:1
        lim.reset();
        const int lat = lim.latencySamples();
        float capL = 0.0f, capR = 0.0f;
        for (int i = 0; i < 400; ++i)
        {
            const float s = std::sin(kTwoPi * 500.0f * (float)i / 48000.0f);
            float l = 4.0f * s;
            float r = 1.0f * s;
            lim.processSample(l, r);
            if (i >= lat + 24 && i < lat + 120)
            {
                capL = std::max(capL, std::fabs(l));
                capR = std::max(capR, std::fabs(r));
            }
        }
        const float ratio = (capR > 1e-4f) ? (capL / capR) : 0.0f;
        CHECK(std::fabs(ratio - 4.0f) < 0.25f, "Stereo link ratio broken: %.3f (expected ~4.0)", ratio);
    }

    // 4. DC blocking check
    {
        StereoSafetyLimiter lim;
        lim.prepare(48000.0);
        float lateDc = 0.0f;
        for (int i = 0; i < 48000; ++i)
        {
            float l = 10.0f, r = -10.0f;
            lim.processSample(l, r);
            CHECK(isFiniteFloat(l) && isFiniteFloat(r) &&
                  std::fabs(l) <= kMaxAllowed && std::fabs(r) <= kMaxAllowed,
                  "SafetyLimiter DC spike exceeded ceiling at sample %d", i);
            if (i >= 44000) lateDc = std::max(lateDc, std::max(std::fabs(l), std::fabs(r)));
        }
        CHECK(lateDc < 0.01f, "SafetyLimiter DC blocker failed to reject sustained DC: %.5f", lateDc);
    }

    // 5. Sustained-RMS guard check (3 seconds of +20 dBFS full-scale square/sine overload)
    {
        StereoSafetyLimiter lim;
        lim.prepare(48000.0);
        double lateSumSq = 0.0;
        int lateCount = 0;
        float maxPeak = 0.0f;
        for (int i = 0; i < 48000 * 3; ++i)
        {
            float l = (std::sin(kTwoPi * 220.0f * (float)i / 48000.0f) >= 0.0f) ? 10.0f : -10.0f;
            float r = l;
            lim.processSample(l, r);
            maxPeak = std::max(maxPeak, std::max(std::fabs(l), std::fabs(r)));
            if (i >= 48000 * 2)
            {
                lateSumSq += (double)l * (double)l + (double)r * (double)r;
                lateCount += 2;
            }
        }
        const double settledRms = std::sqrt(lateSumSq / (double)lateCount);
        CHECK(maxPeak <= kMaxAllowed, "Sustained overload peak exceeded ceiling: %.6f", maxPeak);
        CHECK(settledRms < 0.58 && settledRms > 0.25,
              "Sustained-RMS guard did not gently tame overload: settledRms=%.4f (expected ~0.40-0.55)",
              settledRms);

        // Reset check: instant silence and unity gain restored
        lim.reset();
        CHECK(lim.currentPeakGain() == 1.0f && lim.currentRmsGain() == 1.0f,
              "SafetyLimiter reset did not restore gains");
        float postResetPeak = 0.0f;
        for (int i = 0; i < 256; ++i)
        {
            float l = 0.0f, r = 0.0f;
            lim.processSample(l, r);
            postResetPeak = std::max(postResetPeak, std::max(std::fabs(l), std::fabs(r)));
        }
        CHECK(postResetPeak == 0.0f, "SafetyLimiter reset left residual audio: %g", postResetPeak);
    }

    std::printf("[SAFETY] 3. StereoSafetyLimiter (latency, brickwall, stereo-link, DC, RMS, reset) OK\n");
}

static void configureWorstCaseTorturePatch(DubSynthEngine& eng, int wsType, int revType, int oversample)
{
    eng.set(kMaster, 6.0f);
    eng.set(kMacroSubmerge, 100.0f);
    eng.set(kMacroDubThrow, 100.0f);
    eng.set(kMacroDetDrift, 100.0f);
    eng.set(kMacroSatGrit, 100.0f);
    eng.set(kChordType, 3.0f);      // Min 11th
    eng.set(kChordSpread, 3.0f);    // Wide
    eng.set(kOscWave, 100.0f);      // Pulse
    eng.set(kFmAmount, 100.0f);
    eng.set(kWsType, (float)wsType);
    eng.set(kWsDrive, 20.0f);
    eng.set(kWsBias, 0.50f);
    eng.set(kWsMix, 100.0f);
    eng.set(kCutoff, 12000.0f);
    eng.set(kResonance, 95.0f);
    eng.set(kEnvToCutoff, 100.0f);
    eng.set(kFilterDrive, 12.0f);
    eng.set(kResoGrit, 100.0f);
    eng.set(kBpCutoff, 4000.0f);
    eng.set(kBpResonance, 95.0f);
    eng.set(kBpMix, 100.0f);
    eng.set(kHpCutoff, 400.0f);
    eng.set(kSubLevel, 100.0f);
    eng.set(kSubWave, 1.0f);        // Square
    eng.set(kNoiseType, 2.0f);      // TapeHiss
    eng.set(kNoiseMode, 1.0f);      // Continuous Bed
    eng.set(kNoiseLevel, 100.0f);
    eng.set(kAnalogSlop, 100.0f);
    eng.set(kAmpAtk, 1.0f);
    eng.set(kAmpDec, 8000.0f);
    eng.set(kAmpSust, 100.0f);
    eng.set(kAmpRel, 8000.0f);
    eng.set(kFiltAtk, 1.0f);
    eng.set(kFiltSust, 100.0f);
    eng.set(kChorusMix, 100.0f);
    eng.set(kDelaySync, 0.0f);
    eng.set(kDelayTimeL, 25.0f);    // Short comb-like delay time
    eng.set(kDelayTimeR, 37.0f);
    eng.set(kDelayFeedback, 105.0f);// Self-oscillating max feedback
    eng.set(kDelayDamping, 6000.0f);
    eng.set(kDelayMix, 100.0f);
    eng.set(kWowFlutter, 100.0f);
    eng.set(kDelayPhase, 100.0f);
    eng.set(kDelayToReverb, 100.0f);
    eng.set(kReverbType, (float)revType);
    eng.set(kReverbMix, 100.0f);
    eng.set(kReverbDecay, 8.0f);
    eng.set(kReverbDamp, 0.0f);
    eng.set(kStage1Gain, 6.0f);
    eng.set(kStage2Gain, 6.0f);
    eng.set(kStage3Gain, 6.0f);
    eng.set(kStage4Gain, 6.0f);
    eng.set(kStage5Gain, 6.0f);
    eng.set(kOversample, (float)oversample);
}

static void testFullEngineAdversarialStress()
{
    const float qNan  = makeFloatBits(0x7FC00000u);
    const float pInf  = makeFloatBits(0x7F800000u);
    const float nInf  = makeFloatBits(0xFF800000u);
    const double dNan = makeDoubleBits(0x7FF8000000000000ULL);
    const double dInf = makeDoubleBits(0x7FF0000000000000ULL);
    constexpr float kMaxAllowed = StereoSafetyLimiter::kPeakCeiling + 1.0e-5f;

    struct Config { double sr; int wsType; int revType; int os; };
    const Config configs[] = {
        { 44100.0, 0, 0, 1 }, // Tape + Plate + 2x HQ @ 44.1 kHz
        { 48000.0, 1, 1, 1 }, // TubeFold + Spring + 2x HQ @ 48 kHz
        { 96000.0, 2, 0, 0 }, // BitCrush + Plate + 1x Eco @ 96 kHz
        { 192000.0, 0, 1, 0 } // Tape + Spring + 1x Eco @ 192 kHz
    };

    for (const auto& cfg : configs)
    {
        DubSynthEngine eng;
        eng.prepare(cfg.sr);
        configureWorstCaseTorturePatch(eng, cfg.wsType, cfg.revType, cfg.os);

        constexpr int kBlk = 256;
        std::vector<float> outL(kBlk, qNan); // Pre-poison output buffers with NaN
        std::vector<float> outR(kBlk, pInf);

        // Trigger all 8 voices at max velocity across a wide pitch span
        SynthMidiEvent notes[8];
        for (int v = 0; v < 8; ++v)
        {
            notes[v].sampleOffset = v * 4;
            notes[v].data[0] = 0x90;
            notes[v].data[1] = (uint8_t)(36 + v * 10);
            notes[v].data[2] = 127;
        }

        const int totalBlocks = (int)(cfg.sr * 2.5 / (double)kBlk);
        float maxPeak = 0.0f;
        double lateSumSq = 0.0;
        double lateSumL = 0.0, lateSumR = 0.0;
        int lateSamples = 0;

        for (int b = 0; b < totalBlocks; ++b)
        {
            // Rapid adversarial cutoff / delay / pitch / oversample sweeps
            const float ph = (float)b * 0.31f;
            eng.set(kCutoff, 40.0f + 11960.0f * (0.5f + 0.5f * std::sin(ph)));
            eng.set(kBpCutoff, 150.0f + 3850.0f * (0.5f + 0.5f * std::cos(ph * 1.7f)));
            eng.set(kDelayTimeL, 10.0f + 400.0f * (0.5f + 0.5f * std::sin(ph * 2.3f)));
            eng.set(kDelayTimeR, 10.0f + 400.0f * (0.5f + 0.5f * std::cos(ph * 1.9f)));
            eng.setPitchBendNorm(0.5f + 0.5f * std::sin(ph * 3.1f));

            // Inject corrupt NaN/+-Inf parameters & BPM mid-stream
            double bpm = 128.0;
            if (b == 15)
            {
                eng.setNormalised(kCutoff, qNan);
                eng.setNormalised(kResonance, pInf);
                eng.setNormalised(kDelayFeedback, nInf);
                eng.set(kMaster, qNan);
                eng.setPitchBendNorm(qNan);
                eng.setSustainNorm(pInf);
                eng.setModWheelNorm(nInf);
                bpm = dNan;
            }
            else if (b == 25)
            {
                bpm = dInf;
                // Corrupt state blob containing NaN and Inf float parameters
                std::vector<uint8_t> blob;
                eng.saveState(blob);
                if (blob.size() >= 16 + 16)
                {
                    uint32_t nanBits = 0x7FC00000u;
                    uint32_t infBits = 0x7F800000u;
                    std::memcpy(blob.data() + 16, &nanBits, 4);
                    std::memcpy(blob.data() + 20, &infBits, 4);
                    eng.loadState(blob.data(), blob.size());
                }
                configureWorstCaseTorturePatch(eng, cfg.wsType, cfg.revType, cfg.os);
            }
            else if (b == 35)
            {
                bpm = -1000.0;
            }

            eng.processBlock(outL.data(), outR.data(), kBlk, bpm,
                             (b == 0) ? notes : nullptr, (b == 0) ? 8 : 0);

            for (int i = 0; i < kBlk; ++i)
            {
                const float l = outL[(size_t)i];
                const float r = outR[(size_t)i];
                CHECK(isFiniteFloat(l) && isFiniteFloat(r),
                      "Engine non-finite output @ sr=%.0f ws=%d rev=%d os=%d blk=%d[%d]",
                      cfg.sr, cfg.wsType, cfg.revType, cfg.os, b, i);
                CHECK(std::fabs(l) <= kMaxAllowed && std::fabs(r) <= kMaxAllowed,
                      "Engine exceeded -1 dBFS ceiling @ sr=%.0f blk=%d[%d]: L=%.6f R=%.6f",
                      cfg.sr, b, i, l, r);
                maxPeak = std::max(maxPeak, std::max(std::fabs(l), std::fabs(r)));
                if (b >= (totalBlocks * 2) / 3)
                {
                    lateSumSq += (double)l * (double)l + (double)r * (double)r;
                    lateSumL += (double)l;
                    lateSumR += (double)r;
                    ++lateSamples;
                }
            }
        }

        const double lateRms = std::sqrt(lateSumSq / (double)(2 * std::max(1, lateSamples)));
        const double dcL = std::fabs(lateSumL / (double)std::max(1, lateSamples));
        const double dcR = std::fabs(lateSumR / (double)std::max(1, lateSamples));
        CHECK(maxPeak > 0.1f && maxPeak <= kMaxAllowed,
              "Torture patch invalid peak @ sr=%.0f: %.5f", cfg.sr, maxPeak);
        CHECK(lateRms < 0.65,
              "Torture patch sustained RMS too high @ sr=%.0f: %.4f", cfg.sr, lateRms);
        CHECK(dcL < 0.05 && dcR < 0.05,
              "Torture patch residual DC too high @ sr=%.0f: L=%.4f R=%.4f", cfg.sr, dcL, dcR);

        // Verify Panic immediately clears sustained 105% self-oscillation + reverb + safety limiter
        eng.set(kNoiseMode, 0.0f);
        eng.set(kNoiseLevel, 0.0f);
        eng.requestPanic();
        eng.processBlock(outL.data(), outR.data(), kBlk, 120.0, nullptr, 0);
        float panicPeak = 0.0f;
        for (int i = 0; i < kBlk; ++i)
            panicPeak = std::max(panicPeak, std::max(std::fabs(outL[(size_t)i]), std::fabs(outR[(size_t)i])));
        CHECK(panicPeak < 1.0e-6f,
              "Panic did not clear feedback/limiter @ sr=%.0f: panicPeak=%.8f", cfg.sr, panicPeak);

        std::printf("[SAFETY] 4. Torture pass sr=%.0f ws=%d rev=%d os=%d -> peak=%.4f lateRMS=%.4f dc=(%.4f,%.4f) panic=%.6f OK\n",
                    cfg.sr, cfg.wsType, cfg.revType, cfg.os, maxPeak, lateRms, dcL, dcR, panicPeak);
    }
}

int main()
{
    testBitExactFiniteGuards();
    testFilterAndFeedbackPrimitives();
    testStereoSafetyLimiter();
    testFullEngineAdversarialStress();

    if (gFailures != 0)
    {
        std::fprintf(stderr, "\n[SAFETY] FAILED with %d error(s)!\n", gFailures);
        return 1;
    }
    std::printf("\n[SAFETY] ALL ADVERSARIAL DSP SAFETY TESTS PASSED!\n");
    return 0;
}
