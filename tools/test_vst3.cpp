// test_vst3.cpp - Standalone VST3 Host Validator, Audio Renderer & Win32 GUI Tester.
//
// SPDX-License-Identifier: MIT

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "../src/vst3_abi.h"
#include "../src/dsp/math.h"
#include "../src/dsp/safety_limiter.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static bool writeWav16Stereo(const char* path, const float* L, const float* R, int numFrames, int sampleRate)
{
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t dataSize = (uint32_t)(numFrames * 2 * 2);
    const uint32_t riffSize = 36 + dataSize;
    const uint16_t audioFormat = 1, numCh = 2, blockAlign = 4, bitsPerSample = 16;
    const uint32_t sr = (uint32_t)sampleRate, byteRate = sr * 4, fmtSize = 16;
    std::fwrite("RIFF", 1, 4, f);
    std::fwrite(&riffSize, 4, 1, f);
    std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&fmtSize, 4, 1, f);
    std::fwrite(&audioFormat, 2, 1, f);
    std::fwrite(&numCh, 2, 1, f);
    std::fwrite(&sr, 4, 1, f);
    std::fwrite(&byteRate, 4, 1, f);
    std::fwrite(&blockAlign, 2, 1, f);
    std::fwrite(&bitsPerSample, 2, 1, f);
    std::fwrite("data", 1, 4, f);
    std::fwrite(&dataSize, 4, 1, f);
    for (int i = 0; i < numFrames; ++i)
    {
        const float cl = std::max(-1.0f, std::min(1.0f, L[i]));
        const float cr = std::max(-1.0f, std::min(1.0f, R[i]));
        const int16_t sl = (int16_t)std::lround(cl * 32767.0f);
        const int16_t sr16 = (int16_t)std::lround(cr * 32767.0f);
        std::fwrite(&sl, 2, 1, f);
        std::fwrite(&sr16, 2, 1, f);
    }
    std::fclose(f);
    return true;
}

using namespace vst3;

class MemoryStream final : public IBStream
{
public:
    tresult VST3_API queryInterface(const TUID _iid, void** obj) override
    {
        if (!obj) return kInvalidArgument;
        if (iidEqual(_iid, 0x00000000, 0x00000000, 0xC0000000, 0x00000046) ||
            iidEqual(_iid, 0xC3BF6EA2, 0x30994752, 0x9B6BF990, 0x1EE33E9B))
        {
            *obj = static_cast<IBStream*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 VST3_API addRef() override  { return 1; }
    uint32 VST3_API release() override { return 1; }

    tresult VST3_API read(void* buffer, int32 numBytes, int32* numBytesRead) override
    {
        if (!buffer || numBytes < 0) return kInvalidArgument;
        const size_t avail = (pos_ < data_.size()) ? (data_.size() - pos_) : 0;
        const size_t toRead = std::min((size_t)numBytes, avail);
        if (toRead > 0) std::memcpy(buffer, data_.data() + pos_, toRead);
        pos_ += toRead;
        if (numBytesRead) *numBytesRead = (int32)toRead;
        return kResultOk;
    }

    tresult VST3_API write(void* buffer, int32 numBytes, int32* numBytesWritten) override
    {
        if (!buffer || numBytes < 0) return kInvalidArgument;
        const uint8_t* src = static_cast<const uint8_t*>(buffer);
        if (pos_ + (size_t)numBytes > data_.size())
            data_.resize(pos_ + (size_t)numBytes);
        std::memcpy(data_.data() + pos_, src, (size_t)numBytes);
        pos_ += (size_t)numBytes;
        if (numBytesWritten) *numBytesWritten = numBytes;
        return kResultOk;
    }

    tresult VST3_API seek(int64 pos, int32 mode, int64* result) override
    {
        int64 next = 0;
        if (mode == kIBSeekSet)      next = pos;
        else if (mode == kIBSeekCur) next = (int64)pos_ + pos;
        else if (mode == kIBSeekEnd) next = (int64)data_.size() + pos;
        if (next < 0) next = 0;
        pos_ = (size_t)next;
        if (result) *result = (int64)pos_;
        return kResultOk;
    }

    tresult VST3_API tell(int64* pos) override
    {
        if (!pos) return kInvalidArgument;
        *pos = (int64)pos_;
        return kResultOk;
    }

    void rewind() { pos_ = 0; }
    size_t size() const { return data_.size(); }

private:
    std::vector<uint8_t> data_;
    size_t pos_ = 0;
};

class SimpleEventList final : public IEventList
{
public:
    tresult VST3_API queryInterface(const TUID, void** obj) override { *obj = nullptr; return kNoInterface; }
    uint32  VST3_API addRef() override  { return 1; }
    uint32  VST3_API release() override { return 1; }

    int32 VST3_API getEventCount() override { return (int32)events_.size(); }
    tresult VST3_API getEvent(int32 index, Event& e) override
    {
        if (index < 0 || index >= (int32)events_.size()) return kInvalidArgument;
        e = events_[(size_t)index];
        return kResultOk;
    }
    tresult VST3_API addEvent(Event& e) override
    {
        events_.push_back(e);
        return kResultOk;
    }
    void clear() { events_.clear(); }

private:
    std::vector<Event> events_;
};

class SinglePointParamQueue final : public IParamValueQueue
{
public:
    SinglePointParamQueue(ParamID id, ParamValue val) : id_(id), val_(val) {}
    tresult VST3_API queryInterface(const TUID, void** obj) override { *obj = nullptr; return kNoInterface; }
    uint32  VST3_API addRef() override  { return 1; }
    uint32  VST3_API release() override { return 1; }
    ParamID VST3_API getParameterId() override { return id_; }
    int32   VST3_API getPointCount() override { return 1; }
    tresult VST3_API getPoint(int32 index, int32& sampleOffset, ParamValue& value) override
    {
        if (index != 0) return kInvalidArgument;
        sampleOffset = 0;
        value = val_;
        return kResultOk;
    }
    tresult VST3_API addPoint(int32, ParamValue, int32&) override { return kNotImplemented; }
private:
    ParamID id_;
    ParamValue val_;
};

class SimpleParamChanges final : public IParameterChanges
{
public:
    tresult VST3_API queryInterface(const TUID, void** obj) override { *obj = nullptr; return kNoInterface; }
    uint32  VST3_API addRef() override  { return 1; }
    uint32  VST3_API release() override { return 1; }
    int32   VST3_API getParameterCount() override { return (int32)queues_.size(); }
    IParamValueQueue* VST3_API getParameterData(int32 index) override
    {
        if (index < 0 || index >= (int32)queues_.size()) return nullptr;
        return &queues_[(size_t)index];
    }
    IParamValueQueue* VST3_API addParameterData(const ParamID&, int32&) override { return nullptr; }
    void add(ParamID id, ParamValue val) { queues_.emplace_back(id, val); }
    void clear() { queues_.clear(); }
private:
    std::vector<SinglePointParamQueue> queues_;
};

static std::string wstrToAscii(const TChar* ws)
{
    std::string s;
    for (int i = 0; ws && ws[i] != 0 && i < 128; ++i)
        s.push_back((char)(ws[i] & 0x7F));
    return s;
}

static bool writeBmp24(const char* path, int w, int h, const uint32_t* pixels)
{
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const int rowStride = (w * 3 + 3) & ~3;
    const uint32_t dataSize = (uint32_t)(rowStride * h);
    const uint32_t fileSize = 54 + dataSize;

    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    std::memcpy(hdr + 2, &fileSize, 4);
    const uint32_t offset = 54;
    std::memcpy(hdr + 10, &offset, 4);
    const uint32_t biSize = 40;
    std::memcpy(hdr + 14, &biSize, 4);
    std::memcpy(hdr + 18, &w, 4);
    std::memcpy(hdr + 22, &h, 4); // bottom-up
    const uint16_t planes = 1, bpp = 24;
    std::memcpy(hdr + 26, &planes, 2);
    std::memcpy(hdr + 28, &bpp, 2);
    std::memcpy(hdr + 34, &dataSize, 4);
    std::fwrite(hdr, 1, 54, f);

    std::vector<uint8_t> row((size_t)rowStride, 0);
    for (int y = h - 1; y >= 0; --y)
    {
        const uint32_t* src = pixels + y * w;
        for (int x = 0; x < w; ++x)
        {
            const uint32_t c = src[x];
            row[(size_t)x * 3 + 0] = (uint8_t)(c & 0xFF);
            row[(size_t)x * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);
            row[(size_t)x * 3 + 2] = (uint8_t)((c >> 16) & 0xFF);
        }
        std::fwrite(row.data(), 1, (size_t)rowStride, f);
    }
    std::fclose(f);
    return true;
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "Usage: test_vst3 <path-to-vst3> [out.wav] [out.bmp]\n");
        return 1;
    }

    const char* vst3Path = argv[1];
    const char* wavPath  = (argc >= 3) ? argv[2] : "test_vst3.wav";
    const char* bmpPath  = (argc >= 4) ? argv[3] : "gui_preview.bmp";

    HMODULE mod = LoadLibraryA(vst3Path);
    if (!mod)
    {
        std::fprintf(stderr, "ERROR: LoadLibraryA failed for %s (err=%lu)\n", vst3Path, GetLastError());
        return 1;
    }

    using InitModuleProc = bool (VST3_API *)();
    using GetFactoryProc = IPluginFactory* (VST3_API *)();

    auto initDll = reinterpret_cast<InitModuleProc>(GetProcAddress(mod, "InitDll"));
    auto exitDll = reinterpret_cast<InitModuleProc>(GetProcAddress(mod, "ExitDll"));
    auto getFac  = reinterpret_cast<GetFactoryProc>(GetProcAddress(mod, "GetPluginFactory"));

    if (!getFac)
    {
        std::fprintf(stderr, "ERROR: GetPluginFactory export not found!\n");
        return 1;
    }
    if (initDll && !initDll())
    {
        std::fprintf(stderr, "ERROR: InitDll() returned false!\n");
        return 1;
    }

    IPluginFactory* fac = getFac();
    if (!fac)
    {
        std::fprintf(stderr, "ERROR: GetPluginFactory() returned null!\n");
        return 1;
    }

    PFactoryInfo finfo{};
    fac->getFactoryInfo(&finfo);
    std::printf("[VST3] Vendor: %s | Classes: %d\n", finfo.vendor, fac->countClasses());

    PClassInfo cinfo{};
    if (fac->getClassInfo(0, &cinfo) != kResultOk)
    {
        std::fprintf(stderr, "ERROR: getClassInfo(0) failed!\n");
        return 1;
    }
    std::printf("[VST3] Class 0: '%s' (%s)\n", cinfo.name, cinfo.category);

    const char compIid[16] = VST3_COM_UID(0xE831FF31, 0xF2D54301, 0x928EBBEE, 0x25697802);
    IComponent* comp = nullptr;
    if (fac->createInstance(cinfo.cid, compIid, reinterpret_cast<void**>(&comp)) != kResultOk || !comp)
    {
        std::fprintf(stderr, "ERROR: createInstance(IComponent) failed!\n");
        return 1;
    }
    comp->initialize(nullptr);

    const char procIid[16] = VST3_COM_UID(0x42043F99, 0xB7DA453C, 0xA569E79D, 0x9AAEC33D);
    IAudioProcessor* proc = nullptr;
    if (comp->queryInterface(procIid, reinterpret_cast<void**>(&proc)) != kResultOk || !proc)
    {
        std::fprintf(stderr, "ERROR: queryInterface(IAudioProcessor) failed!\n");
        return 1;
    }

    const char ctrlIid[16] = VST3_COM_UID(0xDCD7BBE3, 0x7742448D, 0xA874AACC, 0x979C759E);
    IEditController* ctrl = nullptr;
    if (comp->queryInterface(ctrlIid, reinterpret_cast<void**>(&ctrl)) != kResultOk || !ctrl)
    {
        std::fprintf(stderr, "ERROR: queryInterface(IEditController) failed!\n");
        return 1;
    }

    const char unitIid[16] = VST3_COM_UID(0x3D4BD6B5, 0x913A4FD2, 0xA886E768, 0xA5EB92C1);
    IUnitInfo* unitInfo = nullptr;
    if (comp->queryInterface(unitIid, reinterpret_cast<void**>(&unitInfo)) != kResultOk || !unitInfo)
    {
        std::fprintf(stderr, "ERROR: queryInterface(IUnitInfo) failed!\n");
        return 1;
    }

    const int32 paramCount = ctrl->getParameterCount();
    std::printf("[VST3] Parameters: %d\n", paramCount);
    if (paramCount != 81)
    {
        std::fprintf(stderr, "ERROR: Expected 81 parameters (77 synth + 4 VST3), got %d\n", paramCount);
        return 1;
    }
    for (int32 i = 0; i < 6; ++i)
    {
        ParameterInfo pi{};
        ctrl->getParameterInfo(i, pi);
        String128 valStr{};
        ctrl->getParamStringByValue(pi.id, pi.defaultNormalizedValue, valStr);
        std::printf("  Param[%02d] id=%u '%s' = %s %s\n",
                    i, pi.id, wstrToAscii(pi.title).c_str(),
                    wstrToAscii(valStr).c_str(), wstrToAscii(pi.units).c_str());
    }

    ProgramListInfo pli{};
    unitInfo->getProgramListInfo(0, pli);
    std::printf("[VST3] Factory Programs (%d):\n", pli.programCount);
    for (int32 p = 0; p < pli.programCount; ++p)
    {
        String128 pname{};
        unitInfo->getProgramName(pli.id, p, pname);
        std::printf("  Program[%02d]: %s\n", p + 1, wstrToAscii(pname).c_str());
    }

    // Test state save/load
    MemoryStream stream;
    if (comp->getState(&stream) != kResultOk || stream.size() == 0)
    {
        std::fprintf(stderr, "ERROR: getState failed!\n");
        return 1;
    }
    stream.rewind();
    if (comp->setState(&stream) != kResultOk)
    {
        std::fprintf(stderr, "ERROR: setState failed!\n");
        return 1;
    }
    std::printf("[VST3] State save/load verified (%zu bytes)\n", stream.size());

    // Setup audio processing & render a 3-second dub chord stab
    ProcessSetup setup{};
    setup.processMode = 0;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = 256;
    setup.sampleRate = 44100.0;
    proc->setupProcessing(setup);
    const uint32 reportedLatency = proc->getLatencySamples();
    const uint32 expectedLatency = (uint32)mpc::dsp::StereoSafetyLimiter::computeLookaheadSamples(44100.0);
    std::printf("[VST3] Reported Latency: %u samples (expected %u)\n", reportedLatency, expectedLatency);
    if (reportedLatency != expectedLatency || reportedLatency == 0)
    {
        std::fprintf(stderr, "ERROR: Invalid latency reporting: got %u expected %u\n", reportedLatency, expectedLatency);
        return 1;
    }
    comp->activateBus(kAudio, kOutput, 0, 1);
    comp->activateBus(kEvent, kInput, 0, 1);
    comp->setActive(1);
    proc->setProcessing(1);

    const int totalFrames = 44100 * 3;
    const int blockSize = 256;
    std::vector<float> audioL((size_t)totalFrames, 0.0f);
    std::vector<float> audioR((size_t)totalFrames, 0.0f);

    SimpleEventList events;
    ProcessContext pctx{};
    pctx.state = ProcessContext::kPlaying | ProcessContext::kTempoValid;
    pctx.sampleRate = 44100.0;
    pctx.tempo = 120.0;

    float peakL = 0.0f, peakR = 0.0f;
    double sumSq = 0.0;
    const auto tAudio0 = std::chrono::steady_clock::now();

    for (int pos = 0; pos < totalFrames; pos += blockSize)
    {
        const int n = std::min(blockSize, totalFrames - pos);
        events.clear();

        if (pos == 0)
        {
            Event e{};
            e.busIndex = 0;
            e.sampleOffset = 0;
            e.type = Event::kNoteOnEvent;
            e.noteOn.channel = 0;
            e.noteOn.pitch = 60; // C4 Dub Stab
            e.noteOn.velocity = 0.9f;
            e.noteOn.noteId = 1;
            events.addEvent(e);
        }
        else if (pos <= 44100 && pos + n > 44100)
        {
            Event e{};
            e.busIndex = 0;
            e.sampleOffset = 44100 - pos;
            e.type = Event::kNoteOffEvent;
            e.noteOff.channel = 0;
            e.noteOff.pitch = 60;
            e.noteOff.velocity = 0.0f;
            e.noteOff.noteId = 1;
            events.addEvent(e);
        }

        float* chans[2] = {audioL.data() + pos, audioR.data() + pos};
        AudioBusBuffers outBus{};
        outBus.numChannels = 2;
        outBus.silenceFlags = 0;
        outBus.channelBuffers32 = chans;

        ProcessData data{};
        data.processMode = 0;
        data.symbolicSampleSize = kSample32;
        data.numSamples = n;
        data.numInputs = 0;
        data.numOutputs = 1;
        data.outputs = &outBus;
        data.inputEvents = &events;
        data.processContext = &pctx;

        proc->process(data);

        for (int i = 0; i < n; ++i)
        {
            const float l = chans[0][i];
            const float r = chans[1][i];
            peakL = std::max(peakL, std::fabs(l));
            peakR = std::max(peakR, std::fabs(r));
            sumSq += (double)l * (double)l + (double)r * (double)r;
        }
    }

    const double audioElapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tAudio0).count();
    const double audioCpuPct = (audioElapsedSec / 3.0) * 100.0;
    const double rms = std::sqrt(sumSq / (double)(totalFrames * 2));
    std::printf("[VST3] Audio render complete: Peak L=%.3f R=%.3f | RMS=%.4f | Audio CPU (2x HQ): %.2f%%\n",
                peakL, peakR, rms, audioCpuPct);
    constexpr float kCeilingLimit = mpc::dsp::StereoSafetyLimiter::kPeakCeiling + 1.0e-5f;
    if (peakL < 0.01f || peakR < 0.01f || !mpc::dsp::isFiniteFloat(peakL) || !mpc::dsp::isFiniteFloat(peakR) ||
        peakL > kCeilingLimit || peakR > kCeilingLimit)
    {
        std::fprintf(stderr, "ERROR: Invalid audio output levels!\n");
        return 1;
    }

    writeWav16Stereo(wavPath, audioL.data(), audioR.data(), totalFrames, 44100);
    std::printf("[VST3] Wrote audio to %s\n", wavPath);

    // Verify Dub Spring stability & clean preset-switch reset (no runaway feedback)
    {
        // Select Program 5 ("Deep Spring", index 4) via kParamProgram (id 1000)
        const double deepSpringNorm = 4.0 / (double)std::max(1, (int)pli.programCount - 1);
        ctrl->setParamNormalized(1000, deepSpringNorm);

        float tmpL[256] = {0}, tmpR[256] = {0};
        float* chans[2] = {tmpL, tmpR};
        AudioBusBuffers outBus{2, 0, {chans}};

        // Trigger a note for 0.5s, then release and let it decay for 10s
        float earlyPeak = 0.0f, latePeak = 0.0f;
        const int testBlocks = (44100 * 11) / 256;
        for (int b = 0; b < testBlocks; ++b)
        {
            events.clear();
            if (b == 1)
            {
                Event e{};
                e.type = Event::kNoteOnEvent;
                e.noteOn.pitch = 60;
                e.noteOn.velocity = 0.9f;
                events.addEvent(e);
            }
            else if (b == (44100 / 2) / 256)
            {
                Event e{};
                e.type = Event::kNoteOffEvent;
                e.noteOff.pitch = 60;
                events.addEvent(e);
            }
            ProcessData data{0, kSample32, 256, 0, 1, nullptr, &outBus, nullptr, nullptr, &events, nullptr, &pctx};
            proc->process(data);
            float blkPeak = 0.0f;
            for (int i = 0; i < 256; ++i)
                blkPeak = std::max(blkPeak, std::max(std::fabs(tmpL[i]), std::fabs(tmpR[i])));
            if (b >= 10 && b < 200) earlyPeak = std::max(earlyPeak, blkPeak);
            if (b >= testBlocks - 40) latePeak = std::max(latePeak, blkPeak);
        }
        if (latePeak >= earlyPeak * 0.85f || !mpc::dsp::isFiniteFloat(latePeak))
        {
            std::fprintf(stderr, "ERROR: Deep Spring tail did not decay! earlyPeak=%.4f latePeak=%.4f\n", earlyPeak, latePeak);
            return 1;
        }

        // Now switch back to Program 1 ("Sub Dub Stab", index 0) and confirm instant silence reset
        ctrl->setParamNormalized(1000, 0.0);
        events.clear();
        ProcessData data{0, kSample32, 256, 0, 1, nullptr, &outBus, nullptr, nullptr, &events, nullptr, &pctx};
        proc->process(data);
        float switchPeak = 0.0f;
        for (int i = 0; i < 256; ++i)
            switchPeak = std::max(switchPeak, std::max(std::fabs(tmpL[i]), std::fabs(tmpR[i])));
        if (switchPeak > 1e-4f)
        {
            std::fprintf(stderr, "ERROR: Preset switch left residual feedback/audio! switchPeak=%.6f\n", switchPeak);
            return 1;
        }
        std::printf("[VST3] Spring decay & preset-switch reset verified (early=%.3f -> late=%.4f, post-switch=%.6f)\n",
                    earlyPeak, latePeak, switchPeak);
    }

    // Adversarial VST3 wrapper stress: NaN/+-Inf param queue, NaN velocity, NaN tempo, max overload in 32-bit & 64-bit
    {
        uint32_t fNanBits = 0x7FC00000u;
        uint64_t dNanBits = 0x7FF8000000000000ULL;
        uint64_t dInfBits = 0x7FF0000000000000ULL;
        float fNan = 0.0f;
        double dNan = 0.0, dInf = 0.0;
        std::memcpy(&fNan, &fNanBits, 4);
        std::memcpy(&dNan, &dNanBits, 8);
        std::memcpy(&dInf, &dInfBits, 8);

        // Max out drives, stage gains, resonance, feedback, reverb
        for (ParamID p = 0; p < 77; ++p)
            ctrl->setParamNormalized(p, 1.0);
        // Inject NaN / Inf via controller and via process parameter queue
        ctrl->setParamNormalized(11, dNan);
        ctrl->setParamNormalized(12, dInf);

        SimpleParamChanges badChanges;
        badChanges.add(0, dNan);
        badChanges.add(11, dInf);
        badChanges.add(52, -dInf);

        events.clear();
        Event badNote{};
        badNote.type = Event::kNoteOnEvent;
        badNote.noteOn.pitch = 60;
        badNote.noteOn.velocity = fNan;
        events.addEvent(badNote);
        Event hotNote{};
        hotNote.type = Event::kNoteOnEvent;
        hotNote.noteOn.pitch = 48;
        hotNote.noteOn.velocity = 1.0f;
        events.addEvent(hotNote);

        ProcessContext badCtx = pctx;
        badCtx.tempo = dNan;

        float fL[256], fR[256];
        for (int i = 0; i < 256; ++i) { fL[i] = fNan; fR[i] = fNan; }
        float* fCh[2] = {fL, fR};
        AudioBusBuffers fBus{2, 0, {fCh}};
        float advPeak32 = 0.0f;
        for (int b = 0; b < 40; ++b)
        {
            ProcessData pd{0, kSample32, 256, 0, 1, nullptr, &fBus, (b == 0) ? &badChanges : nullptr, nullptr, (b == 0) ? &events : nullptr, nullptr, &badCtx};
            proc->process(pd);
            for (int i = 0; i < 256; ++i)
            {
                if (!mpc::dsp::isFiniteFloat(fL[i]) || !mpc::dsp::isFiniteFloat(fR[i]) ||
                    std::fabs(fL[i]) > kCeilingLimit || std::fabs(fR[i]) > kCeilingLimit)
                {
                    std::fprintf(stderr, "ERROR: VST3 32-bit adversarial safety breach blk %d[%d]: L=%g R=%g\n", b, i, fL[i], fR[i]);
                    return 1;
                }
                advPeak32 = std::max(advPeak32, std::max(std::fabs(fL[i]), std::fabs(fR[i])));
            }
        }

        double dL[256], dR[256];
        for (int i = 0; i < 256; ++i) { dL[i] = dNan; dR[i] = dInf; }
        double* dCh[2] = {dL, dR};
        AudioBusBuffers dBus{};
        dBus.numChannels = 2;
        dBus.channelBuffers64 = dCh;
        double advPeak64 = 0.0;
        for (int b = 0; b < 20; ++b)
        {
            ProcessData pd{0, kSample64, 256, 0, 1, nullptr, &dBus, nullptr, nullptr, nullptr, nullptr, &badCtx};
            proc->process(pd);
            for (int i = 0; i < 256; ++i)
            {
                if (!mpc::dsp::isFiniteDouble(dL[i]) || !mpc::dsp::isFiniteDouble(dR[i]) ||
                    std::fabs(dL[i]) > (double)kCeilingLimit || std::fabs(dR[i]) > (double)kCeilingLimit)
                {
                    std::fprintf(stderr, "ERROR: VST3 64-bit adversarial safety breach blk %d[%d]: L=%g R=%g\n", b, i, dL[i], dR[i]);
                    return 1;
                }
                advPeak64 = std::max(advPeak64, std::max(std::fabs(dL[i]), std::fabs(dR[i])));
            }
        }

        // Restore clean preset 0 for GUI screenshot capture
        ctrl->setParamNormalized(1000, 0.0);
        std::printf("[VST3] Adversarial 32/64-bit NaN/Inf/overload test PASSED (peak32=%.4f, peak64=%.4f <= %.4f)\n",
                    advPeak32, advPeak64, kCeilingLimit);
    }

    // Trigger a note right before capturing the GUI so the voice LEDs and meters light up!
    {
        events.clear();
        Event e{};
        e.type = Event::kNoteOnEvent;
        e.noteOn.pitch = 60;
        e.noteOn.velocity = 0.92f;
        events.addEvent(e);
        float tmpL[256] = {0}, tmpR[256] = {0};
        float* chans[2] = {tmpL, tmpR};
        AudioBusBuffers outBus{2, 0, {chans}};
        ProcessData data{0, kSample32, 256, 0, 1, nullptr, &outBus, nullptr, nullptr, &events, nullptr, &pctx};
        proc->process(data);
    }

    // Test IPlugView Win32 GUI attachment & capture rendered screenshot
    IPlugView* view = ctrl->createView("editor");
    if (!view)
    {
        std::fprintf(stderr, "ERROR: createView('editor') returned null!\n");
        return 1;
    }
    if (view->isPlatformTypeSupported("HWND") != kResultTrue)
    {
        std::fprintf(stderr, "ERROR: IPlugView does not support HWND!\n");
        return 1;
    }
    ViewRect vr{};
    view->getSize(&vr);
    std::printf("[VST3] IPlugView size: %d x %d (canResize=%s)\n",
                vr.getWidth(), vr.getHeight(),
                (view->canResize() == kResultTrue) ? "YES" : "NO");
    if (view->canResize() != kResultTrue)
    {
        std::fprintf(stderr, "ERROR: IPlugView::canResize() did not return kResultTrue!\n");
        return 1;
    }

    HWND hostWnd = CreateWindowExW(
        0, L"STATIC", L"VST3HostTest",
        WS_POPUP | WS_VISIBLE,
        0, 0, vr.getWidth(), vr.getHeight(),
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);

    if (view->attached(hostWnd, "HWND") != kResultOk)
    {
        std::fprintf(stderr, "ERROR: IPlugView::attached() failed!\n");
        return 1;
    }

    HWND childWnd = GetWindow(hostWnd, GW_CHILD);

    // Verify dynamic resize constraints and WM_PRINTCLIENT rendering at 50%, 75% and 125%
    const char* extraBmpDir = (argc >= 5) ? argv[4] : nullptr;
    auto verifyResizeRender = [&](int reqW, int reqH, int expW, int expH, const char* tag) -> bool {
        ViewRect rc{0, 0, reqW, reqH};
        if (view->checkSizeConstraint(&rc) != kResultOk || rc.getWidth() != expW || rc.getHeight() != expH)
        {
            std::fprintf(stderr, "ERROR: checkSizeConstraint(%dx%d) returned %dx%d (expected %dx%d)\n",
                         reqW, reqH, rc.getWidth(), rc.getHeight(), expW, expH);
            return false;
        }
        if (view->onSize(&rc) != kResultOk)
        {
            std::fprintf(stderr, "ERROR: onSize(%dx%d) failed!\n", expW, expH);
            return false;
        }
        SetWindowPos(hostWnd, nullptr, 0, 0, expW, expH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ViewRect cur{};
        view->getSize(&cur);
        if (cur.getWidth() != expW || cur.getHeight() != expH)
        {
            std::fprintf(stderr, "ERROR: getSize() mismatch after onSize: %dx%d\n", cur.getWidth(), cur.getHeight());
            return false;
        }
        HDC wndDC = GetDC(childWnd ? childWnd : hostWnd);
        HDC capDC = CreateCompatibleDC(wndDC);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = expW;
        bmi.bmiHeader.biHeight = -expH;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP capBmp = CreateDIBSection(capDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old = SelectObject(capDC, capBmp);
        if (childWnd) SendMessageW(childWnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(capDC), PRF_CLIENT);
        if (bits && extraBmpDir && tag)
        {
            char outBmp[512];
            std::snprintf(outBmp, sizeof(outBmp), "%s/preview_%s.bmp", extraBmpDir, tag);
            writeBmp24(outBmp, expW, expH, static_cast<const uint32_t*>(bits));
        }
        SelectObject(capDC, old);
        DeleteObject(capBmp);
        DeleteDC(capDC);
        ReleaseDC(childWnd ? childWnd : hostWnd, wndDC);
        return (bits != nullptr);
    };

    if (!verifyResizeRender(590, 360, 590, 360, "50") ||
        !verifyResizeRender(885, 540, 885, 540, "75") ||
        !verifyResizeRender(1475, 900, 1475, 900, "125"))
    {
        return 1;
    }
    std::printf("[VST3] Resizable view verified at 50%% (590x360), 75%% (885x540), and 125%% (1475x900)\n");

    // Restore 100% (1180 x 720) for GUI screenshot capture
    ViewRect restoreRect{0, 0, vr.getWidth(), vr.getHeight()};
    view->onSize(&restoreRect);
    SetWindowPos(hostWnd, nullptr, 0, 0, vr.getWidth(), vr.getHeight(), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    if (childWnd)
    {
        InvalidateRect(childWnd, nullptr, FALSE);
        UpdateWindow(childWnd);
    }

    // Capture rendered GUI from child window DC into a 32-bit DIB and save to BMP
    {
        const int w = vr.getWidth();
        const int h = vr.getHeight();
        HDC wndDC = GetDC(childWnd ? childWnd : hostWnd);
        HDC capDC = CreateCompatibleDC(wndDC);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP capBmp = CreateDIBSection(capDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old = SelectObject(capDC, capBmp);

        if (childWnd)
        {
            SendMessageW(childWnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(capDC), PRF_CLIENT);
            constexpr int kBenchFrames = 20;
            const auto tGui0 = std::chrono::steady_clock::now();
            for (int f = 0; f < kBenchFrames; ++f)
                SendMessageW(childWnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(capDC), PRF_CLIENT);
            const double guiMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tGui0).count() / (double)kBenchFrames;
            std::printf("[VST3] GUI Render (%d-frame avg @ %dx%d): %.2f ms\n", kBenchFrames, w, h, guiMs);
        }

        if (bits)
        {
            writeBmp24(bmpPath, w, h, static_cast<const uint32_t*>(bits));
            std::printf("[VST3] Captured GUI screenshot to %s\n", bmpPath);
        }

        SelectObject(capDC, old);
        DeleteObject(capBmp);
        DeleteDC(capDC);
        ReleaseDC(childWnd ? childWnd : hostWnd, wndDC);
    }

    view->removed();
    view->release();
    DestroyWindow(hostWnd);

    proc->setProcessing(0);
    comp->setActive(0);
    unitInfo->release();
    ctrl->release();
    proc->release();
    comp->terminate();
    comp->release();

    if (exitDll) exitDll();
    FreeLibrary(mod);
    std::printf("[VST3] All checks PASSED!\n");
    return 0;
}
