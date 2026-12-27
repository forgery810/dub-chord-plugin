// DubSynthFL.cpp - VST3 Instrument Plugin Entry & Component/Controller (Windows x64 & macOS Universal).
//
// SPDX-License-Identifier: MIT
//
// Combines the DUB-01 Dub Techno Chord Generator DSP engine (DubSynthEngine)
// and the 1180x720 desktop hardware GUI (DubSynthPlugView) into a single-component
// VST3 instrument plugin (`Dub Synth.vst3`).

#include "vst3_abi.h"
#include "DubSynthEngine.h"
#include "DubSynthGUI.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace dubsynth {

using namespace vst3;

// Unique VST3 Class IDs for Forgery Dub Synth (DUB-01)
// Processor / Combined Single-Component Class ID: {4679365A-4455-4230-3150-524F43455353}
static constexpr uint32 kProcessorUID_1 = 0x4679365Au;
static constexpr uint32 kProcessorUID_2 = 0x44554230u;
static constexpr uint32 kProcessorUID_3 = 0x3150524Fu;
static constexpr uint32 kProcessorUID_4 = 0x43455353u;

class ScopedDenormalsOff
{
public:
    ScopedDenormalsOff()
    {
#if defined(__SSE__) || defined(_M_X64) || defined(__x86_64__)
        uint32_t mxcsr = 0;
        __asm__ __volatile__("stmxcsr %0" : "=m"(mxcsr));
        saved_ = mxcsr;
        mxcsr |= 0x8040u; // FTZ | DAZ
        __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
#elif defined(__aarch64__)
        uint64_t fpcr = 0;
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
        saved64_ = fpcr;
        fpcr |= (1ULL << 24); // FZ (Flush-to-Zero)
        __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#endif
    }
    ~ScopedDenormalsOff()
    {
#if defined(__SSE__) || defined(_M_X64) || defined(__x86_64__)
        uint32_t mxcsr = saved_;
        __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
#elif defined(__aarch64__)
        uint64_t fpcr = saved64_;
        __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#endif
    }
private:
#if defined(__aarch64__)
    uint64_t saved64_ = 0;
#else
    uint32_t saved_ = 0;
#endif
};

class DubSynthVST3 final : public IComponent,
                           public IAudioProcessor,
                           public IProcessContextRequirements,
                           public IEditController,
                           public IUnitInfo,
                           public IMidiMapping,
                           public IGuiParameterBridge
{
public:
    DubSynthVST3()
    {
        scratchL_.resize(4096, 0.0f);
        scratchR_.resize(4096, 0.0f);
    }

    virtual ~DubSynthVST3() = default;

    // -----------------------------------------------------------------------
    // FUnknown (disambiguated across all inherited VST3 interfaces)
    // -----------------------------------------------------------------------
    tresult VST3_API queryInterface(const TUID _iid, void** obj) override
    {
        if (!obj) return kInvalidArgument;

        // FUnknown (00000000-00000000-C0000000-00000046)
        // IPluginBase (22888DDB-156E45AE-8358B348-08190625)
        // IComponent (E831FF31-F2D54301-928EBBEE-25697802)
        if (iidEqual(_iid, 0x00000000, 0x00000000, 0xC0000000, 0x00000046) ||
            iidEqual(_iid, 0x22888DDB, 0x156E45AE, 0x8358B348, 0x08190625) ||
            iidEqual(_iid, 0xE831FF31, 0xF2D54301, 0x928EBBEE, 0x25697802))
        {
            addRef();
            *obj = static_cast<IComponent*>(this);
            return kResultOk;
        }

        // IAudioProcessor (42043F99-B7DA453C-A569E79D-9AAEC33D)
        if (iidEqual(_iid, 0x42043F99, 0xB7DA453C, 0xA569E79D, 0x9AAEC33D))
        {
            addRef();
            *obj = static_cast<IAudioProcessor*>(this);
            return kResultOk;
        }

        // IProcessContextRequirements (2A654303-EF764E3D-95B5FE83-730EF6D0)
        if (iidEqual(_iid, 0x2A654303, 0xEF764E3D, 0x95B5FE83, 0x730EF6D0))
        {
            addRef();
            *obj = static_cast<IProcessContextRequirements*>(this);
            return kResultOk;
        }

        // IEditController (DCD7BBE3-7742448D-A874AACC-979C759E)
        if (iidEqual(_iid, 0xDCD7BBE3, 0x7742448D, 0xA874AACC, 0x979C759E))
        {
            addRef();
            *obj = static_cast<IEditController*>(this);
            return kResultOk;
        }

        // IUnitInfo (3D4BD6B5-913A4FD2-A886E768-A5EB92C1)
        if (iidEqual(_iid, 0x3D4BD6B5, 0x913A4FD2, 0xA886E768, 0xA5EB92C1))
        {
            addRef();
            *obj = static_cast<IUnitInfo*>(this);
            return kResultOk;
        }

        // IMidiMapping (DF0FF9F7-49B74669-B63AB732-7ADBF5E5)
        if (iidEqual(_iid, 0xDF0FF9F7, 0x49B74669, 0xB63AB732, 0x7ADBF5E5))
        {
            addRef();
            *obj = static_cast<IMidiMapping*>(this);
            return kResultOk;
        }

        *obj = nullptr;
        return kNoInterface;
    }

    uint32 VST3_API addRef() override
    {
        return ++refCount_;
    }

    uint32 VST3_API release() override
    {
        const uint32 r = --refCount_;
        if (r == 0) delete this;
        return r;
    }

    // -----------------------------------------------------------------------
    // IPluginBase
    // -----------------------------------------------------------------------
    tresult VST3_API initialize(FUnknown* /*context*/) override
    {
        return kResultOk;
    }

    tresult VST3_API terminate() override
    {
        componentHandler_ = nullptr;
        return kResultOk;
    }

    // -----------------------------------------------------------------------
    // IComponent
    // -----------------------------------------------------------------------
    tresult VST3_API getControllerClassId(TUID /*classId*/) override
    {
        // SingleComponentEffect pattern: return kNotImplemented so the host
        // queries IEditController directly on this component instance.
        return kNotImplemented;
    }

    tresult VST3_API setIoMode(IoMode /*mode*/) override
    {
        return kResultOk;
    }

    int32 VST3_API getBusCount(MediaType type, BusDirection dir) override
    {
        if (type == kAudio && dir == kOutput) return 1; // Stereo Main Out
        if (type == kEvent && dir == kInput)  return 1; // MIDI Event In
        return 0;
    }

    tresult VST3_API getBusInfo(MediaType type, BusDirection dir, int32 index, BusInfo& bus) override
    {
        if (index != 0) return kInvalidArgument;
        std::memset(&bus, 0, sizeof(BusInfo));
        bus.mediaType = type;
        bus.direction = dir;
        bus.busType   = kMain;
        bus.flags     = BusInfo::kDefaultActive;

        if (type == kAudio && dir == kOutput)
        {
            bus.channelCount = 2;
            copyWString(bus.name, 128, "Stereo Out");
            return kResultOk;
        }
        if (type == kEvent && dir == kInput)
        {
            bus.channelCount = 16;
            copyWString(bus.name, 128, "MIDI In");
            return kResultOk;
        }
        return kInvalidArgument;
    }

    tresult VST3_API getRoutingInfo(RoutingInfo& /*inInfo*/, RoutingInfo& /*outInfo*/) override
    {
        return kNotImplemented;
    }

    tresult VST3_API activateBus(MediaType type, BusDirection dir, int32 index, TBool state) override
    {
        if (index != 0) return kInvalidArgument;
        if (type == kAudio && dir == kOutput) { audioOutActive_ = (state != 0); return kResultOk; }
        if (type == kEvent && dir == kInput)  { eventInActive_  = (state != 0); return kResultOk; }
        return kInvalidArgument;
    }

    tresult VST3_API setActive(TBool state) override
    {
        if (state)
        {
            engine_.reset();
        }
        return kResultOk;
    }

    tresult VST3_API setState(IBStream* state) override
    {
        if (!state) return kInvalidArgument;
        uint8_t buf[4096];
        size_t total = 0;
        while (total < sizeof(buf))
        {
            int32 bytesRead = 0;
            const tresult res = state->read(buf + total, (int32)(sizeof(buf) - total), &bytesRead);
            if (res != kResultOk || bytesRead <= 0)
                break;
            total += (size_t)bytesRead;
        }
        if (total < 16)
            return kResultFalse;
        return engine_.loadState(buf, total) ? kResultOk : kResultFalse;
    }

    tresult VST3_API getState(IBStream* state) override
    {
        if (!state) return kInvalidArgument;
        std::vector<uint8_t> data;
        engine_.saveState(data);
        int32 written = 0;
        return state->write(data.data(), (int32)data.size(), &written);
    }

    // -----------------------------------------------------------------------
    // IAudioProcessor
    // -----------------------------------------------------------------------
    tresult VST3_API setBusArrangements(SpeakerArrangement* /*inputs*/, int32 numIns,
                                        SpeakerArrangement* outputs, int32 numOuts) override
    {
        if (numIns == 0 && numOuts == 1 && outputs && outputs[0] == SpeakerArr::kStereo)
            return kResultTrue;
        return kResultFalse;
    }

    tresult VST3_API getBusArrangement(BusDirection dir, int32 index, SpeakerArrangement& arr) override
    {
        if (dir == kOutput && index == 0)
        {
            arr = SpeakerArr::kStereo;
            return kResultOk;
        }
        return kInvalidArgument;
    }

    tresult VST3_API canProcessSampleSize(int32 symbolicSampleSize) override
    {
        if (symbolicSampleSize == kSample32 || symbolicSampleSize == kSample64)
            return kResultTrue;
        return kResultFalse;
    }

    uint32 VST3_API getLatencySamples() override
    {
        return (uint32)std::max(0, engine_.latencySamples());
    }

    tresult VST3_API setupProcessing(ProcessSetup& setup) override
    {
        sampleRate_ = (isFiniteDouble(setup.sampleRate) && setup.sampleRate >= 8000.0 && setup.sampleRate <= 384000.0)
            ? setup.sampleRate : 44100.0;
        const int maxBlock = std::max(4096, clamp((int)setup.maxSamplesPerBlock, 1, 65536));
        scratchL_.resize((size_t)maxBlock, 0.0f);
        scratchR_.resize((size_t)maxBlock, 0.0f);
        engine_.prepare(sampleRate_);
        return kResultOk;
    }

    tresult VST3_API setProcessing(TBool state) override
    {
        if (!state)
            engine_.requestPanic();
        return kResultOk;
    }

    tresult VST3_API process(ProcessData& data) override
    {
        ScopedDenormalsOff denormalsOff;

        // 1. Apply incoming parameter automation changes
        if (data.inputParameterChanges)
        {
            const int32 numChanges = data.inputParameterChanges->getParameterCount();
            for (int32 i = 0; i < numChanges; ++i)
            {
                IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
                if (!q) continue;
                const int32 pts = q->getPointCount();
                if (pts <= 0) continue;
                int32 offset = 0;
                ParamValue val = 0.0;
                if (q->getPoint(pts - 1, offset, val) == kResultOk)
                {
                    applyNormalizedParam(q->getParameterId(), val);
                }
            }
        }

        // Parameter flush call (0 samples)
        if (data.numSamples <= 0 || data.numOutputs <= 0 || !data.outputs)
            return kResultOk;

        // 2. Gather MIDI Note On / Note Off events
        constexpr int kMaxEvents = 512;
        SynthMidiEvent midiEvents[kMaxEvents];
        int numMidi = 0;

        if (data.inputEvents)
        {
            const int32 evCount = data.inputEvents->getEventCount();
            for (int32 i = 0; i < evCount && numMidi < kMaxEvents; ++i)
            {
                Event e{};
                if (data.inputEvents->getEvent(i, e) != kResultOk) continue;
                const int offset = clamp((int)e.sampleOffset, 0, std::max(0, (int)data.numSamples - 1));

                if (e.type == Event::kNoteOnEvent)
                {
                    const int note = clamp((int)e.noteOn.pitch, 0, 127);
                    const float rawVel = sanitizeClamp(e.noteOn.velocity, 0.0f, 1.0f);
                    const int vel  = (rawVel <= 0.0f)
                        ? 0
                        : clamp((int)std::lround(rawVel * 127.0f), 1, 127);
                    SynthMidiEvent& me = midiEvents[numMidi++];
                    me.sampleOffset = offset;
                    me.data[0] = (vel > 0) ? 0x90 : 0x80;
                    me.data[1] = (uint8_t)note;
                    me.data[2] = (uint8_t)vel;
                }
                else if (e.type == Event::kNoteOffEvent)
                {
                    const int note = clamp((int)e.noteOff.pitch, 0, 127);
                    SynthMidiEvent& me = midiEvents[numMidi++];
                    me.sampleOffset = offset;
                    me.data[0] = 0x80;
                    me.data[1] = (uint8_t)note;
                    me.data[2] = 0;
                }
                else if (e.type == Event::kLegacyMIDICCOutEvent)
                {
                    const uint8_t ccNum = e.midiCCOut.controlNumber;
                    if (ccNum < 128)
                    {
                        SynthMidiEvent& me = midiEvents[numMidi++];
                        me.sampleOffset = offset;
                        me.data[0] = 0xB0;
                        me.data[1] = ccNum;
                        me.data[2] = (uint8_t)clamp((int)e.midiCCOut.value, 0, 127);
                    }
                    else if (ccNum == kPitchBend)
                    {
                        const int lsb = clamp((int)e.midiCCOut.value, 0, 127);
                        const int msb = clamp((int)e.midiCCOut.value2, 0, 127);
                        SynthMidiEvent& me = midiEvents[numMidi++];
                        me.sampleOffset = offset;
                        me.data[0] = 0xE0;
                        me.data[1] = (uint8_t)lsb;
                        me.data[2] = (uint8_t)msb;
                    }
                }
            }
        }

        // Sort MIDI events by sampleOffset
        for (int i = 1; i < numMidi; ++i)
        {
            SynthMidiEvent key = midiEvents[i];
            int j = i - 1;
            while (j >= 0 && midiEvents[j].sampleOffset > key.sampleOffset)
            {
                midiEvents[j + 1] = midiEvents[j];
                --j;
            }
            midiEvents[j + 1] = key;
        }

        // 3. Extract tempo from ProcessContext
        double bpm = 120.0;
        if (data.processContext && (data.processContext->state & ProcessContext::kTempoValid) != 0)
        {
            bpm = data.processContext->tempo;
        }

        // 4. Render audio
        AudioBusBuffers& outBus = data.outputs[0];
        if (outBus.numChannels < 2) return kResultOk;
        outBus.silenceFlags = 0;

        const int numFrames = (int)data.numSamples;
        if (data.symbolicSampleSize == kSample32)
        {
            float* outL = outBus.channelBuffers32 ? outBus.channelBuffers32[0] : nullptr;
            float* outR = outBus.channelBuffers32 ? outBus.channelBuffers32[1] : nullptr;
            if (outL && outR)
            {
                engine_.processBlock(outL, outR, numFrames, bpm, midiEvents, numMidi);
            }
        }
        else if (data.symbolicSampleSize == kSample64)
        {
            double* outL = outBus.channelBuffers64 ? outBus.channelBuffers64[0] : nullptr;
            double* outR = outBus.channelBuffers64 ? outBus.channelBuffers64[1] : nullptr;
            if (outL && outR)
            {
                const int sliceCap = std::max(1, (int)scratchL_.size());
                int pos = 0;
                int evCursor = 0;
                while (pos < numFrames)
                {
                    const int slice = std::min(sliceCap, numFrames - pos);
                    SynthMidiEvent localEvents[kMaxEvents];
                    int localCount = 0;
                    while (evCursor < numMidi && midiEvents[evCursor].sampleOffset < pos + slice)
                    {
                        localEvents[localCount] = midiEvents[evCursor++];
                        localEvents[localCount].sampleOffset = std::max(0, localEvents[localCount].sampleOffset - pos);
                        ++localCount;
                    }
                    engine_.processBlock(scratchL_.data(), scratchR_.data(), slice, bpm, localEvents, localCount);
                    for (int i = 0; i < slice; ++i)
                    {
                        outL[pos + i] = (double)sanitizeClamp(scratchL_[(size_t)i], -1.0f, 1.0f);
                        outR[pos + i] = (double)sanitizeClamp(scratchR_[(size_t)i], -1.0f, 1.0f);
                    }
                    pos += slice;
                }
            }
        }

        if (!engine_.isAudioActive() && numMidi == 0 && engine_.auditionNote() < 0)
            outBus.silenceFlags = 3u;

        return kResultOk;
    }

    uint32 VST3_API getTailSamples() override
    {
        // ~8 seconds max reverb/delay tail
        return (uint32)(sampleRate_ * 8.0);
    }

    // -----------------------------------------------------------------------
    // IProcessContextRequirements
    // -----------------------------------------------------------------------
    uint32 VST3_API getProcessContextRequirements() override
    {
        return kNeedTempo | kNeedProjectTimeMusic | kNeedBarPositionMusic |
               kNeedTimeSignature | kNeedTransportState;
    }

    // -----------------------------------------------------------------------
    // IEditController
    // -----------------------------------------------------------------------
    tresult VST3_API setComponentState(IBStream* state) override
    {
        return setState(state);
    }

    int32 VST3_API getParameterCount() override
    {
        // 62 synth parameters + 4 extra (Program, PitchBend, Sustain, ModWheel)
        return (int32)engine_.numParams() + 4;
    }

    tresult VST3_API getParameterInfo(int32 paramIndex, ParameterInfo& info) override
    {
        std::memset(&info, 0, sizeof(ParameterInfo));
        const int32 nSynth = (int32)engine_.numParams();

        if (paramIndex >= 0 && paramIndex < nSynth)
        {
            const ParamSpec& pr = engine_.param(paramIndex);
            info.id = (ParamID)paramIndex;
            copyWString(info.title, 128, pr.name.c_str());
            copyWString(info.shortTitle, 128, pr.name.c_str());
            copyWString(info.units, 128, pr.unit.c_str());
            info.stepCount = pr.stepCount();
            info.defaultNormalizedValue = (ParamValue)pr.toNormalised(pr.def);
            info.unitId = 0;
            info.flags = ParameterInfo::kCanAutomate |
                         ((pr.kind == ParamSpec::Kind::Choice) ? ParameterInfo::kIsList : 0);
            return kResultOk;
        }

        const int32 extraIdx = paramIndex - nSynth;
        if (extraIdx == 0)
        {
            info.id = kParamProgram;
            copyWString(info.title, 128, "Preset Program");
            copyWString(info.shortTitle, 128, "Preset");
            info.stepCount = std::max(0, engine_.numPrograms() - 1);
            info.defaultNormalizedValue = 0.0;
            info.unitId = 0;
            info.flags = ParameterInfo::kCanAutomate | ParameterInfo::kIsProgramChange | ParameterInfo::kIsList;
            return kResultOk;
        }
        if (extraIdx == 1)
        {
            info.id = kParamPitchBend;
            copyWString(info.title, 128, "Pitch Bend");
            copyWString(info.shortTitle, 128, "Bend");
            info.stepCount = 0;
            info.defaultNormalizedValue = 0.5;
            info.unitId = 0;
            info.flags = ParameterInfo::kCanAutomate | ParameterInfo::kIsHidden;
            return kResultOk;
        }
        if (extraIdx == 2)
        {
            info.id = kParamSustain;
            copyWString(info.title, 128, "Sustain Pedal");
            copyWString(info.shortTitle, 128, "Sustain");
            info.stepCount = 1;
            info.defaultNormalizedValue = 0.0;
            info.unitId = 0;
            info.flags = ParameterInfo::kCanAutomate | ParameterInfo::kIsHidden;
            return kResultOk;
        }
        if (extraIdx == 3)
        {
            info.id = kParamModWheel;
            copyWString(info.title, 128, "Mod Wheel");
            copyWString(info.shortTitle, 128, "ModWhl");
            info.stepCount = 0;
            info.defaultNormalizedValue = 0.0;
            info.unitId = 0;
            info.flags = ParameterInfo::kCanAutomate | ParameterInfo::kIsHidden;
            return kResultOk;
        }

        return kInvalidArgument;
    }

    tresult VST3_API getParamStringByValue(ParamID id, ParamValue valueNormalized, String128 string) override
    {
        if ((int)id >= 0 && (int)id < engine_.numParams())
        {
            const ParamSpec& pr = engine_.param((int)id);
            const std::string s = pr.display(pr.toPlain((float)valueNormalized));
            copyWString(string, 128, s.c_str());
            return kResultOk;
        }
        if (id == kParamProgram)
        {
            const int n = std::max(1, engine_.numPrograms());
            const int idx = clamp((int)std::lround(valueNormalized * (double)(n - 1)), 0, n - 1);
            copyWString(string, 128, engine_.programName(idx));
            return kResultOk;
        }
        copyWString(string, 128, "");
        return kResultOk;
    }

    tresult VST3_API getParamValueByString(ParamID id, TChar* string, ParamValue& valueNormalized) override
    {
        if (!string) return kInvalidArgument;
        char ascii[128];
        size_t i = 0;
        while (string[i] != 0 && i + 1 < sizeof(ascii))
        {
            ascii[i] = (char)(string[i] & 0x7F);
            ++i;
        }
        ascii[i] = '\0';

        if ((int)id >= 0 && (int)id < engine_.numParams())
        {
            const ParamSpec& pr = engine_.param((int)id);
            if (pr.kind == ParamSpec::Kind::Choice)
            {
                for (size_t k = 0; k < pr.choices.size(); ++k)
                {
                    if (pr.choices[k] == ascii)
                    {
                        valueNormalized = (ParamValue)pr.toNormalised((float)k);
                        return kResultOk;
                    }
                }
                return kResultFalse;
            }
            char* end = nullptr;
            const double v = std::strtod(ascii, &end);
            if (end == ascii || !isFiniteDouble(v)) return kResultFalse;
            valueNormalized = (ParamValue)pr.toNormalised((float)v);
            return kResultOk;
        }
        return kResultFalse;
    }

    ParamValue VST3_API normalizedParamToPlain(ParamID id, ParamValue valueNormalized) override
    {
        const double safe = isFiniteDouble(valueNormalized) ? clamp(valueNormalized, 0.0, 1.0) : 0.0;
        if ((int)id >= 0 && (int)id < engine_.numParams())
            return (ParamValue)engine_.param((int)id).toPlain((float)safe);
        if (id == kParamProgram)
            return std::round(safe * (double)std::max(1, engine_.numPrograms() - 1));
        return safe;
    }

    ParamValue VST3_API plainParamToNormalized(ParamID id, ParamValue plainValue) override
    {
        if (!isFiniteDouble(plainValue)) return 0.0;
        if ((int)id >= 0 && (int)id < engine_.numParams())
            return (ParamValue)engine_.param((int)id).toNormalised((float)plainValue);
        if (id == kParamProgram)
            return clamp(plainValue / (double)std::max(1, engine_.numPrograms() - 1), 0.0, 1.0);
        return clamp(plainValue, 0.0, 1.0);
    }

    ParamValue VST3_API getParamNormalized(ParamID id) override
    {
        if ((int)id >= 0 && (int)id < engine_.numParams())
            return (ParamValue)engine_.getNormalised((int)id);
        if (id == kParamProgram)
            return (ParamValue)engine_.currentProgram() / (ParamValue)std::max(1, engine_.numPrograms() - 1);
        if (id == kParamPitchBend)
            return (ParamValue)engine_.getPitchBendNorm();
        if (id == kParamSustain)
            return (ParamValue)engine_.getSustainNorm();
        if (id == kParamModWheel)
            return (ParamValue)engine_.getModWheelNorm();
        return 0.0;
    }

    tresult VST3_API setParamNormalized(ParamID id, ParamValue value) override
    {
        applyNormalizedParam(id, value);
        return kResultOk;
    }

    tresult VST3_API setComponentHandler(IComponentHandler* handler) override
    {
        componentHandler_ = handler;
        return kResultOk;
    }

    IPlugView* VST3_API createView(FIDString name) override
    {
        if (name && std::strcmp(name, "editor") == 0)
        {
            return new DubSynthPlugView(this);
        }
        return nullptr;
    }

    // -----------------------------------------------------------------------
    // IUnitInfo (Exposes the Factory Programs to VST3 hosts)
    // -----------------------------------------------------------------------
    int32 VST3_API getUnitCount() override { return 1; }

    tresult VST3_API getUnitInfo(int32 unitIndex, UnitInfo& info) override
    {
        if (unitIndex != 0) return kInvalidArgument;
        std::memset(&info, 0, sizeof(UnitInfo));
        info.id = 0;
        info.parentUnitId = -1;
        copyWString(info.name, 128, "Root");
        info.programListId = 1;
        return kResultOk;
    }

    int32 VST3_API getProgramListCount() override { return 1; }

    tresult VST3_API getProgramListInfo(int32 listIndex, ProgramListInfo& info) override
    {
        if (listIndex != 0) return kInvalidArgument;
        std::memset(&info, 0, sizeof(ProgramListInfo));
        info.id = 1;
        copyWString(info.name, 128, "Factory Presets");
        info.programCount = engine_.numPrograms();
        return kResultOk;
    }

    tresult VST3_API getProgramName(ProgramListID listId, int32 programIndex, String128 name) override
    {
        if (listId != 1 || programIndex < 0 || programIndex >= engine_.numPrograms())
            return kInvalidArgument;
        copyWString(name, 128, engine_.programName(programIndex));
        return kResultOk;
    }

    tresult VST3_API getProgramInfo(ProgramListID /*listId*/, int32 /*programIndex*/,
                                    const char* /*attributeId*/, String128 /*attributeValue*/) override
    {
        return kNotImplemented;
    }

    tresult VST3_API hasProgramPitchNames(ProgramListID /*listId*/, int32 /*programIndex*/) override
    {
        return kResultFalse;
    }

    tresult VST3_API getProgramPitchName(ProgramListID /*listId*/, int32 /*programIndex*/,
                                         int16 /*midiPitch*/, String128 /*name*/) override
    {
        return kNotImplemented;
    }

    UnitID VST3_API getSelectedUnit() override { return 0; }
    tresult VST3_API selectUnit(UnitID /*unitId*/) override { return kResultOk; }

    tresult VST3_API getUnitByBus(MediaType /*type*/, BusDirection /*dir*/, int32 /*busIndex*/,
                                  int32 /*channel*/, UnitID& unitId) override
    {
        unitId = 0;
        return kResultOk;
    }

    tresult VST3_API setUnitProgramData(int32 /*listOrUnitId*/, int32 /*programIndex*/, IBStream* /*data*/) override
    {
        return kNotImplemented;
    }

    // -----------------------------------------------------------------------
    // IMidiMapping
    // -----------------------------------------------------------------------
    tresult VST3_API getMidiControllerAssignment(int32 busIndex, int16 /*channel*/,
                                                 CtrlNumber midiControllerNumber, ParamID& id) override
    {
        if (busIndex != 0) return kResultFalse;
        switch (midiControllerNumber)
        {
            case kPitchBend:        id = kParamPitchBend; return kResultTrue;
            case kCtrlSustainOnOff: id = kParamSustain;   return kResultTrue;
            case kCtrlModWheel:     id = kParamModWheel;  return kResultTrue;
            default: break;
        }
        return kResultFalse;
    }

    // -----------------------------------------------------------------------
    // IGuiParameterBridge
    // -----------------------------------------------------------------------
    DubSynthEngine& engine() override { return engine_; }

    void beginEditParam(ParamID id) override
    {
        if (componentHandler_) componentHandler_->beginEdit(id);
    }

    void performEditParam(ParamID id, double normValue) override
    {
        if (componentHandler_) componentHandler_->performEdit(id, normValue);
    }

    void endEditParam(ParamID id) override
    {
        if (componentHandler_) componentHandler_->endEdit(id);
    }

    void selectPresetFromGui(int programIndex) override
    {
        engine_.setProgram(programIndex);
        if (componentHandler_)
        {
            const double progNorm = (double)programIndex / (double)std::max(1, engine_.numPrograms() - 1);
            componentHandler_->beginEdit(kParamProgram);
            componentHandler_->performEdit(kParamProgram, progNorm);
            componentHandler_->endEdit(kParamProgram);
            for (int i = 0; i < engine_.numParams(); ++i)
            {
                const double v = (double)engine_.getNormalised(i);
                componentHandler_->beginEdit((ParamID)i);
                componentHandler_->performEdit((ParamID)i, v);
                componentHandler_->endEdit((ParamID)i);
            }
        }
    }

    void getViewSize(int& w, int& h) const override
    {
        w = viewWidth_;
        h = viewHeight_;
    }

    void setViewSize(int w, int h) override
    {
        viewWidth_ = w;
        viewHeight_ = h;
    }

private:
    void applyNormalizedParam(ParamID id, ParamValue value)
    {
        if (!isFiniteDouble(value))
            return;
        const float norm = (float)clamp(value, 0.0, 1.0);
        if ((int)id >= 0 && (int)id < engine_.numParams())
        {
            engine_.setNormalised((int)id, norm);
        }
        else if (id == kParamProgram)
        {
            const int n = std::max(1, engine_.numPrograms());
            const int prog = clamp((int)std::lround(norm * (float)(n - 1)), 0, n - 1);
            engine_.setProgram(prog);
        }
        else if (id == kParamPitchBend)
        {
            engine_.setPitchBendNorm(norm);
        }
        else if (id == kParamSustain)
        {
            engine_.setSustainNorm(norm);
        }
        else if (id == kParamModWheel)
        {
            engine_.setModWheelNorm(norm);
        }
    }

    std::atomic<uint32> refCount_{1};
    DubSynthEngine engine_;
    IComponentHandler* componentHandler_ = nullptr;
    double sampleRate_ = 44100.0;
    bool audioOutActive_ = true;
    bool eventInActive_  = true;
    int viewWidth_  = 1180;
    int viewHeight_ = 720;
    std::vector<float> scratchL_, scratchR_;
};

// ---------------------------------------------------------------------------
// VST3 Plugin Factory (IPluginFactory3)
// ---------------------------------------------------------------------------
class DubSynthFactory final : public IPluginFactory3
{
public:
    tresult VST3_API queryInterface(const TUID _iid, void** obj) override
    {
        if (!obj) return kInvalidArgument;
        if (iidEqual(_iid, 0x00000000, 0x00000000, 0xC0000000, 0x00000046) || // FUnknown
            iidEqual(_iid, 0x7A4D811C, 0x52114A1F, 0xAED9D2EE, 0x0B43BF9F) || // IPluginFactory
            iidEqual(_iid, 0x0007B650, 0xF24B4C0B, 0xA464EDB9, 0xF00B2ABB) || // IPluginFactory2
            iidEqual(_iid, 0x4555A2AB, 0xC1234E57, 0x9B122910, 0x36878931))   // IPluginFactory3
        {
            addRef();
            *obj = static_cast<IPluginFactory3*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }

    uint32 VST3_API addRef() override  { return 100; }
    uint32 VST3_API release() override { return 100; }

    tresult VST3_API getFactoryInfo(PFactoryInfo* info) override
    {
        if (!info) return kInvalidArgument;
        std::memset(info, 0, sizeof(PFactoryInfo));
        copyCString(info->vendor, PFactoryInfo::kNameSize,  "Forgery");
        copyCString(info->url,    PFactoryInfo::kUrlSize,   "https://forgery.audio");
        copyCString(info->email,  PFactoryInfo::kEmailSize, "info@forgery.audio");
        info->flags = PFactoryInfo::kUnicode;
        return kResultOk;
    }

    int32 VST3_API countClasses() override
    {
        return 1;
    }

    tresult VST3_API getClassInfo(int32 index, PClassInfo* info) override
    {
        if (index != 0 || !info) return kInvalidArgument;
        std::memset(info, 0, sizeof(PClassInfo));
        const char cid[16] = VST3_NATIVE_UID(kProcessorUID_1, kProcessorUID_2, kProcessorUID_3, kProcessorUID_4);
        std::memcpy(info->cid, cid, 16);
        info->cardinality = PClassInfo::kManyInstances;
        copyCString(info->category, PClassInfo::kCategorySize, "Audio Module Class");
        copyCString(info->name,     PClassInfo::kNameSize,     "Dub Synth");
        return kResultOk;
    }

    tresult VST3_API getClassInfo2(int32 index, PClassInfo2* info) override
    {
        if (index != 0 || !info) return kInvalidArgument;
        std::memset(info, 0, sizeof(PClassInfo2));
        const char cid[16] = VST3_NATIVE_UID(kProcessorUID_1, kProcessorUID_2, kProcessorUID_3, kProcessorUID_4);
        std::memcpy(info->cid, cid, 16);
        info->cardinality = PClassInfo::kManyInstances;
        copyCString(info->category,      PClassInfo::kCategorySize,      "Audio Module Class");
        copyCString(info->name,          PClassInfo::kNameSize,          "Dub Synth");
        info->classFlags = 0;
        copyCString(info->subCategories, PClassInfo2::kSubCategoriesSize, "Instrument|Synth");
        copyCString(info->vendor,        PClassInfo2::kVendorSize,        "Forgery");
        copyCString(info->version,       PClassInfo2::kVersionSize,       "1.0.0.0");
        copyCString(info->sdkVersion,    PClassInfo2::kVersionSize,       "VST 3.7.8");
        return kResultOk;
    }

    tresult VST3_API getClassInfoUnicode(int32 index, PClassInfoW* info) override
    {
        if (index != 0 || !info) return kInvalidArgument;
        std::memset(info, 0, sizeof(PClassInfoW));
        const char cid[16] = VST3_NATIVE_UID(kProcessorUID_1, kProcessorUID_2, kProcessorUID_3, kProcessorUID_4);
        std::memcpy(info->cid, cid, 16);
        info->cardinality = PClassInfo::kManyInstances;
        copyCString(info->category,      PClassInfo::kCategorySize,       "Audio Module Class");
        copyWString(info->name,          PClassInfo::kNameSize,           "Dub Synth");
        info->classFlags = 0;
        copyCString(info->subCategories, PClassInfoW::kSubCategoriesSize, "Instrument|Synth");
        copyWString(info->vendor,        PClassInfoW::kVendorSize,        "Forgery");
        copyWString(info->version,       PClassInfoW::kVersionSize,       "1.0.0.0");
        copyWString(info->sdkVersion,    PClassInfoW::kVersionSize,       "VST 3.7.8");
        return kResultOk;
    }

    tresult VST3_API setHostContext(FUnknown* /*context*/) override
    {
        return kResultOk;
    }

    tresult VST3_API createInstance(FIDString cid, FIDString _iid, void** obj) override
    {
        if (!cid || !_iid || !obj) return kInvalidArgument;
        if (iidEqual(cid, kProcessorUID_1, kProcessorUID_2, kProcessorUID_3, kProcessorUID_4))
        {
            auto* inst = new DubSynthVST3();
            tresult res = inst->queryInterface(_iid, obj);
            inst->release();
            return res;
        }
        *obj = nullptr;
        return kNoInterface;
    }
};

} // namespace dubsynth

extern "C" {

VST3_EXPORT vst3::IPluginFactory* VST3_API GetPluginFactory()
{
    static dubsynth::DubSynthFactory factory;
    return &factory;
}

#if defined(_WIN32)
VST3_EXPORT bool VST3_API InitDll()
{
    return true;
}

VST3_EXPORT bool VST3_API ExitDll()
{
    return true;
}
#elif defined(__APPLE__)
VST3_EXPORT bool bundleEntry(void* /*bundleRef*/)
{
    return true;
}

VST3_EXPORT bool bundleExit(void)
{
    return true;
}
#endif

} // extern "C"
