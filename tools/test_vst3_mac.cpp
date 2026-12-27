// test_vst3_mac.cpp - Standalone macOS VST3 Host Validator & Audio Smoke Tester.
//
// SPDX-License-Identifier: MIT

#include "../src/vst3_abi.h"
#include "../src/dsp/math.h"
#include "../src/dsp/safety_limiter.h"

#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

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
        int64 next = (int64)pos_;
        if (mode == kIBSeekSet)      next = pos;
        else if (mode == kIBSeekCur) next = (int64)pos_ + pos;
        else if (mode == kIBSeekEnd) next = (int64)data_.size() + pos;
        if (next < 0) next = 0;
        pos_ = (size_t)next;
        if (result) *result = next;
        return kResultOk;
    }

    tresult VST3_API tell(int64* pos) override
    {
        if (!pos) return kInvalidArgument;
        *pos = (int64)pos_;
        return kResultOk;
    }

    size_t size() const { return data_.size(); }

private:
    std::vector<uint8_t> data_;
    size_t pos_ = 0;
};

class SimpleEventList final : public IEventList
{
public:
    tresult VST3_API queryInterface(const TUID _iid, void** obj) override
    {
        if (!obj) return kInvalidArgument;
        if (iidEqual(_iid, 0x00000000, 0x00000000, 0xC0000000, 0x00000046) ||
            iidEqual(_iid, 0x3A2C4214, 0x346349FE, 0xB2C4F397, 0xB9695A44))
        {
            *obj = static_cast<IEventList*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 VST3_API addRef() override  { return 1; }
    uint32 VST3_API release() override { return 1; }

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

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "Usage: %s <path-to-Dub Synth.vst3/Contents/MacOS/Dub Synth>\n", argv[0]);
        return 1;
    }

    const char* binPath = argv[1];
    void* handle = dlopen(binPath, RTLD_NOW | RTLD_LOCAL);
    if (!handle)
    {
        std::fprintf(stderr, "FAIL: dlopen(%s): %s\n", binPath, dlerror());
        return 1;
    }

    using BundleEntryFn = bool(*)(void*);
    using BundleExitFn  = bool(*)(void);
    using GetFactoryFn  = IPluginFactory*(*)(void);

    auto bundleEntry = reinterpret_cast<BundleEntryFn>(dlsym(handle, "bundleEntry"));
    auto bundleExit  = reinterpret_cast<BundleExitFn>(dlsym(handle, "bundleExit"));
    auto getFactory  = reinterpret_cast<GetFactoryFn>(dlsym(handle, "GetPluginFactory"));

    if (!bundleEntry || !bundleExit || !getFactory)
    {
        std::fprintf(stderr, "FAIL: Missing required macOS VST3 symbols (bundleEntry/bundleExit/GetPluginFactory)\n");
        dlclose(handle);
        return 1;
    }

    if (!bundleEntry(nullptr))
    {
        std::fprintf(stderr, "FAIL: bundleEntry returned false\n");
        dlclose(handle);
        return 1;
    }

    IPluginFactory* factory = getFactory();
    if (!factory || factory->countClasses() < 1)
    {
        std::fprintf(stderr, "FAIL: GetPluginFactory returned null or 0 classes\n");
        dlclose(handle);
        return 1;
    }

    PFactoryInfo fInfo{};
    factory->getFactoryInfo(&fInfo);
    PClassInfo cInfo{};
    factory->getClassInfo(0, &cInfo);
    std::printf("[OK] Factory: vendor='%s', class='%s' (%s)\n", fInfo.vendor, cInfo.name, cInfo.category);

    void* compRaw = nullptr;
    const char iidComponent[16] = VST3_NATIVE_UID(0xE831FF31, 0xF2D54301, 0x928EBBEE, 0x25697802);
    if (factory->createInstance(cInfo.cid, iidComponent, &compRaw) != kResultOk || !compRaw)
    {
        std::fprintf(stderr, "FAIL: createInstance(IComponent) failed\n");
        dlclose(handle);
        return 1;
    }
    auto* comp = static_cast<IComponent*>(compRaw);
    if (comp->initialize(nullptr) != kResultOk)
    {
        std::fprintf(stderr, "FAIL: IComponent::initialize failed\n");
        return 1;
    }

    void* procRaw = nullptr;
    const char iidProc[16] = VST3_NATIVE_UID(0x42043F99, 0xB7DA453C, 0xA569E79D, 0x9AAEC33D);
    if (comp->queryInterface(iidProc, &procRaw) != kResultOk || !procRaw)
    {
        std::fprintf(stderr, "FAIL: queryInterface(IAudioProcessor) failed\n");
        return 1;
    }
    auto* proc = static_cast<IAudioProcessor*>(procRaw);

    void* ctrlRaw = nullptr;
    const char iidCtrl[16] = VST3_NATIVE_UID(0xDCD7BBE3, 0x7742448D, 0xA874AACC, 0x979C759E);
    if (comp->queryInterface(iidCtrl, &ctrlRaw) != kResultOk || !ctrlRaw)
    {
        std::fprintf(stderr, "FAIL: queryInterface(IEditController) failed\n");
        return 1;
    }
    auto* ctrl = static_cast<IEditController*>(ctrlRaw);

    const int32 paramCount = ctrl->getParameterCount();
    std::printf("[OK] Parameters: %d\n", paramCount);
    if (paramCount < 77)
    {
        std::fprintf(stderr, "FAIL: Expected >= 77 parameters, got %d\n", paramCount);
        return 1;
    }

    // Verify IPlugView supports NSView
    IPlugView* view = ctrl->createView("editor");
    if (!view)
    {
        std::fprintf(stderr, "FAIL: createView('editor') returned null\n");
        return 1;
    }
    if (view->isPlatformTypeSupported("NSView") != kResultTrue)
    {
        std::fprintf(stderr, "FAIL: IPlugView does not support NSView\n");
        return 1;
    }
    ViewRect vrc{};
    view->getSize(&vrc);
    std::printf("[OK] PlugView: NSView supported, default size %dx%d\n", vrc.getWidth(), vrc.getHeight());
    view->release();

    // State round-trip
    MemoryStream stateStream;
    if (comp->getState(&stateStream) != kResultOk || stateStream.size() == 0)
    {
        std::fprintf(stderr, "FAIL: getState failed or returned 0 bytes\n");
        return 1;
    }
    stateStream.seek(0, IBStream::kIBSeekSet, nullptr);
    if (comp->setState(&stateStream) != kResultOk)
    {
        std::fprintf(stderr, "FAIL: setState failed\n");
        return 1;
    }
    std::printf("[OK] State serialization round-trip (%zu bytes)\n", stateStream.size());

    // Audio processing smoke test
    ProcessSetup setup{};
    setup.processMode = 0;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = 512;
    setup.sampleRate = 48000.0;
    proc->setupProcessing(setup);
    const uint32 lat = proc->getLatencySamples();
    const uint32 expLat = (uint32)mpc::dsp::StereoSafetyLimiter::computeLookaheadSamples(48000.0);
    if (lat != expLat || lat == 0)
    {
        std::fprintf(stderr, "FAIL: Reported latency=%u expected=%u\n", lat, expLat);
        return 1;
    }
    std::printf("[OK] Reported latency: %u samples\n", lat);
    comp->setActive(1);
    proc->setProcessing(1);

    std::vector<float> bufL(512, 0.0f), bufR(512, 0.0f);
    float* outs[2] = { bufL.data(), bufR.data() };
    AudioBusBuffers outBus{};
    outBus.numChannels = 2;
    outBus.silenceFlags = 0;
    outBus.channelBuffers32 = outs;

    ProcessContext pctx{};
    pctx.state = ProcessContext::kPlaying | ProcessContext::kTempoValid;
    pctx.sampleRate = 48000.0;
    pctx.tempo = 122.0;

    SimpleEventList evList;
    Event noteOn{};
    noteOn.busIndex = 0;
    noteOn.sampleOffset = 0;
    noteOn.type = Event::kNoteOnEvent;
    noteOn.noteOn.channel = 0;
    noteOn.noteOn.pitch = 60;
    noteOn.noteOn.velocity = 0.85f;
    noteOn.noteOn.noteId = 1;
    evList.addEvent(noteOn);

    float peak = 0.0f;
    bool hasNonFinite = false;
    for (int blk = 0; blk < 20; ++blk)
    {
        ProcessData pd{};
        pd.processMode = 0;
        pd.symbolicSampleSize = kSample32;
        pd.numSamples = 512;
        pd.numInputs = 0;
        pd.numOutputs = 1;
        pd.outputs = &outBus;
        pd.inputEvents = (blk == 0) ? &evList : nullptr;
        pd.processContext = &pctx;

        if (proc->process(pd) != kResultOk)
        {
            std::fprintf(stderr, "FAIL: process() failed on block %d\n", blk);
            return 1;
        }
        constexpr float kCeilingLimit = mpc::dsp::StereoSafetyLimiter::kPeakCeiling + 1.0e-5f;
        for (int i = 0; i < 512; ++i)
        {
            if (!mpc::dsp::isFiniteFloat(bufL[(size_t)i]) || !mpc::dsp::isFiniteFloat(bufR[(size_t)i]) ||
                std::fabs(bufL[(size_t)i]) > kCeilingLimit || std::fabs(bufR[(size_t)i]) > kCeilingLimit)
                hasNonFinite = true;
            peak = std::max(peak, std::max(std::fabs(bufL[(size_t)i]), std::fabs(bufR[(size_t)i])));
        }
    }

    if (hasNonFinite || peak < 1e-4f)
    {
        std::fprintf(stderr, "FAIL: Audio check failed (peak=%.6f, nonFinite=%d)\n", peak, (int)hasNonFinite);
        return 1;
    }
    std::printf("[OK] Audio render: peak=%.4f, finite=yes\n", peak);

    proc->setProcessing(0);
    comp->setActive(0);
    comp->terminate();
    ctrl->release();
    proc->release();
    comp->release();
    bundleExit();
    dlclose(handle);

    std::printf("ALL MACOS VST3 CHECKS PASSED!\n");
    return 0;
}
