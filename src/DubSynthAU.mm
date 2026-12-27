// DubSynthAU.mm - Native macOS Audio Unit v2 (aumu) Instrument Component for Dub Synth (DUB-01).
//
// SPDX-License-Identifier: MIT
//
// Type: 'aumu', Subtype: 'Dub1', Manufacturer: 'Frgy'
// Bundle ID: com.forgery.dubsynth.au
// Shares 100% of DubSynthEngine and DubSynthGUI (Cocoa NSView) with the VST3 build.

#import <AudioToolbox/AudioToolbox.h>
#import <AudioToolbox/AudioUnitUtilities.h>
#import <AudioUnit/AUCocoaUIView.h>
#import <Cocoa/Cocoa.h>
#import <CoreFoundation/CoreFoundation.h>

#include "DubSynthEngine.h"
#include "DubSynthGUI.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

static constexpr AudioUnitPropertyID kDubSynthAUProp_GetBridge = 64000;
static constexpr OSType kAUType         = 'aumu';
static constexpr OSType kAUSubtype      = 'Dub1';
static constexpr OSType kAUManufacturer = 'Frgy';
static constexpr SInt32 kAUVersion      = 0x00010000;

class ScopedDenormalsOffAU
{
public:
    ScopedDenormalsOffAU()
    {
#if defined(__SSE__) || defined(__x86_64__)
        uint32_t mxcsr = 0;
        __asm__ __volatile__("stmxcsr %0" : "=m"(mxcsr));
        saved32_ = mxcsr;
        mxcsr |= 0x8040u;
        __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
#elif defined(__aarch64__)
        uint64_t fpcr = 0;
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
        saved64_ = fpcr;
        fpcr |= (1ULL << 24);
        __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#endif
    }
    ~ScopedDenormalsOffAU()
    {
#if defined(__SSE__) || defined(__x86_64__)
        uint32_t mxcsr = saved32_;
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
    uint32_t saved32_ = 0;
#endif
};

struct PropertyListenerEntry
{
    AudioUnitPropertyID           propId;
    AudioUnitPropertyListenerProc proc;
    void*                         userData;
};

struct RenderNotifyEntry
{
    AURenderCallback proc;
    void*            userData;
};

class DubSynthAUInstance;

// AudioComponentPlugInInterface must be the first member so `void* self` casts cleanly.
struct DubSynthAUWrapper
{
    AudioComponentPlugInInterface iface;
    DubSynthAUInstance*           impl;
};

static bool isValidScope(AudioUnitScope scope)
{
    return scope == kAudioUnitScope_Global ||
           scope == kAudioUnitScope_Input  ||
           scope == kAudioUnitScope_Output ||
           scope == kAudioUnitScope_Group;
}

class DubSynthAUInstance final : public dubsynth::IGuiParameterBridge
{
public:
    explicit DubSynthAUInstance(AudioComponentInstance comp)
        : component_(comp)
    {
        std::memset(&streamFormat_, 0, sizeof(streamFormat_));
        streamFormat_.mSampleRate       = 44100.0;
        streamFormat_.mFormatID         = kAudioFormatLinearPCM;
        streamFormat_.mFormatFlags      = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
        streamFormat_.mBytesPerPacket   = sizeof(float);
        streamFormat_.mFramesPerPacket  = 1;
        streamFormat_.mBytesPerFrame    = sizeof(float);
        streamFormat_.mChannelsPerFrame = 2;
        streamFormat_.mBitsPerChannel   = 32;

        std::memset(&hostCallbacks_, 0, sizeof(hostCallbacks_));

        scratchL_.resize(maxFrames_, 0.0f);
        scratchR_.resize(maxFrames_, 0.0f);
        engine_.prepare(streamFormat_.mSampleRate);

        const int nParams = engine_.numParams();
        initialDefaults_.resize((size_t)nParams, 0.0f);
        for (int i = 0; i < nParams; ++i)
        {
            const auto& pr = engine_.param(i);
            if (pr.kind == dubsynth::ParamSpec::Kind::Choice)
                initialDefaults_[(size_t)i] = (float)engine_.getInt(i);
            else
                initialDefaults_[(size_t)i] = engine_.getNormalised(i);
        }

        const int nProg = engine_.numPrograms();
        presets_.resize((size_t)nProg);
        for (int i = 0; i < nProg; ++i)
        {
            presets_[(size_t)i].presetNumber = i;
            presets_[(size_t)i].presetName   = CFStringCreateWithCString(
                kCFAllocatorDefault, engine_.programName(i), kCFStringEncodingUTF8);
        }
        presentPresetNumber_ = engine_.currentProgram();
    }

    ~DubSynthAUInstance() override
    {
        for (auto& p : presets_)
        {
            if (p.presetName) CFRelease(p.presetName);
        }
        if (customPresetName_)
        {
            CFRelease(customPresetName_);
            customPresetName_ = nullptr;
        }
        if (contextName_)
        {
            CFRelease(contextName_);
            contextName_ = nullptr;
        }
    }

    // --- IGuiParameterBridge ---
    dubsynth::DubSynthEngine& engine() override { return engine_; }

    void beginEditParam(vst3::ParamID id) override
    {
        sendAUEvent(kAudioUnitEvent_BeginParameterChangeGesture, (AudioUnitParameterID)id);
    }

    void performEditParam(vst3::ParamID id, double /*normValue*/) override
    {
        sendAUEvent(kAudioUnitEvent_ParameterValueChange, (AudioUnitParameterID)id);
    }

    void endEditParam(vst3::ParamID id) override
    {
        sendAUEvent(kAudioUnitEvent_EndParameterChangeGesture, (AudioUnitParameterID)id);
    }

    void selectPresetFromGui(int programIndex) override
    {
        engine_.setProgram(programIndex);
        presentPresetNumber_ = programIndex;
        if (customPresetName_)
        {
            CFRelease(customPresetName_);
            customPresetName_ = nullptr;
        }
        notifyPropertyChanged(kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0);
        notifyPropertyChanged(kAudioUnitProperty_CurrentPreset, kAudioUnitScope_Global, 0);
        for (int i = 0; i < engine_.numParams(); ++i)
            sendAUEvent(kAudioUnitEvent_ParameterValueChange, (AudioUnitParameterID)i);
    }

    void getViewSize(int& w, int& h) const override
    {
        w = viewWidth_;
        h = viewHeight_;
    }

    void setViewSize(int w, int h) override
    {
        viewWidth_  = w;
        viewHeight_ = h;
    }

    // --- Lifecycle ---
    OSStatus initialize()
    {
        scratchL_.assign(maxFrames_, 0.0f);
        scratchR_.assign(maxFrames_, 0.0f);
        engine_.prepare(streamFormat_.mSampleRate);
        initialized_ = true;
        return noErr;
    }

    OSStatus uninitialize()
    {
        engine_.reset();
        initialized_ = false;
        return noErr;
    }

    OSStatus reset(AudioUnitScope /*scope*/, AudioUnitElement /*elem*/)
    {
        {
            std::lock_guard<std::mutex> lock(midiMutex_);
            pendingMidi_.clear();
        }
        engine_.reset();
        return noErr;
    }

    // --- Properties ---
    OSStatus getPropertyInfo(AudioUnitPropertyID propId,
                             AudioUnitScope scope,
                             AudioUnitElement elem,
                             UInt32* outDataSize,
                             Boolean* outWritable)
    {
        UInt32 size = 0;
        Boolean writable = false;

        switch (propId)
        {
            case kAudioUnitProperty_ElementCount:
                if (!isValidScope(scope)) return kAudioUnitErr_InvalidScope;
                size = sizeof(UInt32);
                writable = false;
                break;

            case kAudioUnitProperty_StreamFormat:
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                size = sizeof(AudioStreamBasicDescription);
                writable = true;
                break;

            case kAudioUnitProperty_SampleRate:
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                size = sizeof(Float64);
                writable = true;
                break;

            case kAudioUnitProperty_ShouldAllocateBuffer:
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                size = sizeof(UInt32);
                writable = true;
                break;

            case kAudioUnitProperty_SupportedNumChannels:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(AUChannelInfo);
                writable = false;
                break;

            case kAudioUnitProperty_MaximumFramesPerSlice:
            case kAudioUnitProperty_RenderQuality:
            case kAudioUnitProperty_OfflineRender:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(UInt32);
                writable = true;
                break;

            case kAudioUnitProperty_Latency:
            case kAudioUnitProperty_TailTime:
            case kAudioUnitProperty_CPULoad:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(Float64);
                writable = false;
                break;

            case kAudioUnitProperty_InPlaceProcessing:
            case kMusicDeviceProperty_InstrumentCount:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(UInt32);
                writable = false;
                break;

            case kAudioUnitProperty_ParameterList:
                if (!isValidScope(scope)) return kAudioUnitErr_InvalidScope;
                if (scope == kAudioUnitScope_Global)
                    size = (UInt32)(engine_.numParams() * sizeof(AudioUnitParameterID));
                else
                    size = 0;
                writable = false;
                break;

            case kAudioUnitProperty_ParameterInfo:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if ((int)elem >= engine_.numParams()) return kAudioUnitErr_InvalidParameter;
                size = sizeof(AudioUnitParameterInfo);
                writable = false;
                break;

            case kAudioUnitProperty_ParameterValueStrings:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if ((int)elem >= engine_.numParams()) return kAudioUnitErr_InvalidParameter;
                const auto& pr = engine_.param((int)elem);
                if (pr.kind != dubsynth::ParamSpec::Kind::Choice || pr.choices.empty())
                    return kAudioUnitErr_InvalidProperty;
                size = sizeof(CFArrayRef);
                writable = false;
                break;
            }

            case kAudioUnitProperty_FactoryPresets:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(CFArrayRef);
                writable = false;
                break;

            case kAudioUnitProperty_PresentPreset:
            case kAudioUnitProperty_CurrentPreset:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(AUPreset);
                writable = true;
                break;

            case kAudioUnitProperty_ClassInfo:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(CFDictionaryRef);
                writable = true;
                break;

            case kAudioUnitProperty_ContextName:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(CFStringRef);
                writable = true;
                break;

            case kAudioUnitProperty_HostCallbacks:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(HostCallbackInfo);
                writable = true;
                break;

            case kAudioUnitProperty_CocoaUI:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(AudioUnitCocoaViewInfo);
                writable = false;
                break;

            case kDubSynthAUProp_GetBridge:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                size = sizeof(void*);
                writable = false;
                break;

            default:
                return kAudioUnitErr_InvalidProperty;
        }

        if (outDataSize) *outDataSize = size;
        if (outWritable) *outWritable = writable;
        return noErr;
    }

    OSStatus getProperty(AudioUnitPropertyID propId,
                         AudioUnitScope scope,
                         AudioUnitElement elem,
                         void* outData,
                         UInt32* ioDataSize)
    {
        if (!outData || !ioDataSize) return kAudio_ParamError;

        switch (propId)
        {
            case kAudioUnitProperty_ElementCount:
            {
                if (!isValidScope(scope)) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                UInt32 count = 0;
                if (scope == kAudioUnitScope_Input)       count = 0;
                else if (scope == kAudioUnitScope_Output) count = 1;
                else if (scope == kAudioUnitScope_Global) count = 1;
                else if (scope == kAudioUnitScope_Group)  count = 16;
                *static_cast<UInt32*>(outData) = count;
                *ioDataSize = sizeof(UInt32);
                return noErr;
            }

            case kAudioUnitProperty_StreamFormat:
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                if (*ioDataSize < sizeof(AudioStreamBasicDescription))
                    return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<AudioStreamBasicDescription*>(outData) = streamFormat_;
                *ioDataSize = sizeof(AudioStreamBasicDescription);
                return noErr;

            case kAudioUnitProperty_SampleRate:
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                if (*ioDataSize < sizeof(Float64))
                    return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<Float64*>(outData) = streamFormat_.mSampleRate;
                *ioDataSize = sizeof(Float64);
                return noErr;

            case kAudioUnitProperty_ShouldAllocateBuffer:
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                if (*ioDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<UInt32*>(outData) = shouldAllocateBuffer_;
                *ioDataSize = sizeof(UInt32);
                return noErr;

            case kAudioUnitProperty_SupportedNumChannels:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(AUChannelInfo)) return kAudioUnitErr_InvalidPropertyValue;
                AUChannelInfo info{ 0, 2 };
                *static_cast<AUChannelInfo*>(outData) = info;
                *ioDataSize = sizeof(AUChannelInfo);
                return noErr;
            }

            case kAudioUnitProperty_MaximumFramesPerSlice:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<UInt32*>(outData) = maxFrames_;
                *ioDataSize = sizeof(UInt32);
                return noErr;

            case kAudioUnitProperty_RenderQuality:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<UInt32*>(outData) = renderQuality_;
                *ioDataSize = sizeof(UInt32);
                return noErr;

            case kAudioUnitProperty_OfflineRender:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<UInt32*>(outData) = offlineRender_;
                *ioDataSize = sizeof(UInt32);
                return noErr;

            case kAudioUnitProperty_Latency:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(Float64)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<Float64*>(outData) = dubsynth::StereoSafetyLimiter::computeLatencySeconds(streamFormat_.mSampleRate);
                *ioDataSize = sizeof(Float64);
                return noErr;

            case kAudioUnitProperty_CPULoad:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(Float64)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<Float64*>(outData) = 0.0;
                *ioDataSize = sizeof(Float64);
                return noErr;

            case kAudioUnitProperty_TailTime:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(Float64)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<Float64*>(outData) = 8.0;
                *ioDataSize = sizeof(Float64);
                return noErr;

            case kAudioUnitProperty_InPlaceProcessing:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<UInt32*>(outData) = 0;
                *ioDataSize = sizeof(UInt32);
                return noErr;

            case kMusicDeviceProperty_InstrumentCount:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<UInt32*>(outData) = 1;
                *ioDataSize = sizeof(UInt32);
                return noErr;

            case kAudioUnitProperty_ParameterList:
            {
                if (!isValidScope(scope)) return kAudioUnitErr_InvalidScope;
                if (scope != kAudioUnitScope_Global)
                {
                    *ioDataSize = 0;
                    return noErr;
                }
                const int n = engine_.numParams();
                const UInt32 needed = (UInt32)(n * sizeof(AudioUnitParameterID));
                if (*ioDataSize < needed) return kAudioUnitErr_InvalidPropertyValue;
                auto* ids = static_cast<AudioUnitParameterID*>(outData);
                for (int i = 0; i < n; ++i) ids[i] = (AudioUnitParameterID)i;
                *ioDataSize = needed;
                return noErr;
            }

            case kAudioUnitProperty_ParameterInfo:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if ((int)elem >= engine_.numParams()) return kAudioUnitErr_InvalidParameter;
                if (*ioDataSize < sizeof(AudioUnitParameterInfo))
                    return kAudioUnitErr_InvalidPropertyValue;

                const auto& pr = engine_.param((int)elem);
                AudioUnitParameterInfo info{};
                std::memset(&info, 0, sizeof(info));
                std::strncpy(info.name, pr.name.c_str(), sizeof(info.name) - 1);
                info.cfNameString = CFStringCreateWithCString(kCFAllocatorDefault, pr.name.c_str(), kCFStringEncodingUTF8);
                info.flags = kAudioUnitParameterFlag_IsWritable
                           | kAudioUnitParameterFlag_IsReadable
                           | kAudioUnitParameterFlag_HasCFNameString
                           | kAudioUnitParameterFlag_CFNameRelease;
                if (pr.kind == dubsynth::ParamSpec::Kind::Choice)
                {
                    info.unit         = kAudioUnitParameterUnit_Indexed;
                    info.minValue     = 0.0f;
                    info.maxValue     = (float)std::max(0, (int)pr.choices.size() - 1);
                    info.defaultValue = initialDefaults_[(size_t)elem];
                }
                else
                {
                    info.unit         = kAudioUnitParameterUnit_Generic;
                    info.minValue     = 0.0f;
                    info.maxValue     = 1.0f;
                    info.defaultValue = initialDefaults_[(size_t)elem];
                }
                *static_cast<AudioUnitParameterInfo*>(outData) = info;
                *ioDataSize = sizeof(AudioUnitParameterInfo);
                return noErr;
            }

            case kAudioUnitProperty_ParameterValueStrings:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if ((int)elem >= engine_.numParams()) return kAudioUnitErr_InvalidParameter;
                const auto& pr = engine_.param((int)elem);
                if (pr.kind != dubsynth::ParamSpec::Kind::Choice || pr.choices.empty())
                    return kAudioUnitErr_InvalidProperty;
                if (*ioDataSize < sizeof(CFArrayRef))
                    return kAudioUnitErr_InvalidPropertyValue;

                CFMutableArrayRef arr = CFArrayCreateMutable(kCFAllocatorDefault, (CFIndex)pr.choices.size(), &kCFTypeArrayCallBacks);
                for (const auto& ch : pr.choices)
                {
                    CFStringRef s = CFStringCreateWithCString(kCFAllocatorDefault, ch.c_str(), kCFStringEncodingUTF8);
                    CFArrayAppendValue(arr, s);
                    CFRelease(s);
                }
                *static_cast<CFArrayRef*>(outData) = arr;
                *ioDataSize = sizeof(CFArrayRef);
                return noErr;
            }

            case kAudioUnitProperty_FactoryPresets:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(CFArrayRef)) return kAudioUnitErr_InvalidPropertyValue;
                CFMutableArrayRef arr = CFArrayCreateMutable(kCFAllocatorDefault, (CFIndex)presets_.size(), nullptr);
                for (size_t i = 0; i < presets_.size(); ++i)
                    CFArrayAppendValue(arr, &presets_[i]);
                *static_cast<CFArrayRef*>(outData) = arr;
                *ioDataSize = sizeof(CFArrayRef);
                return noErr;
            }

            case kAudioUnitProperty_PresentPreset:
            case kAudioUnitProperty_CurrentPreset:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(AUPreset)) return kAudioUnitErr_InvalidPropertyValue;

                AUPreset p{};
                p.presetNumber = presentPresetNumber_;
                if (presentPresetNumber_ >= 0 && presentPresetNumber_ < (SInt32)presets_.size())
                {
                    p.presetName = presets_[(size_t)presentPresetNumber_].presetName;
                    if (propId == kAudioUnitProperty_PresentPreset && p.presetName)
                        CFRetain(p.presetName);
                }
                else
                {
                    p.presetName = customPresetName_ ? customPresetName_ : CFSTR("Untitled");
                    if (propId == kAudioUnitProperty_PresentPreset && p.presetName)
                        CFRetain(p.presetName);
                }
                *static_cast<AUPreset*>(outData) = p;
                *ioDataSize = sizeof(AUPreset);
                return noErr;
            }

            case kAudioUnitProperty_ClassInfo:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(CFDictionaryRef)) return kAudioUnitErr_InvalidPropertyValue;
                CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
                    kCFAllocatorDefault, 0,
                    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

                auto putInt32 = [&](CFStringRef key, SInt32 val) {
                    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &val);
                    CFDictionarySetValue(dict, key, num);
                    CFRelease(num);
                };

                putInt32(CFSTR(kAUPresetTypeKey),         (SInt32)kAUType);
                putInt32(CFSTR(kAUPresetSubtypeKey),      (SInt32)kAUSubtype);
                putInt32(CFSTR(kAUPresetManufacturerKey), (SInt32)kAUManufacturer);
                putInt32(CFSTR(kAUPresetVersionKey),      kAUVersion);
                putInt32(CFSTR("preset-number"),          presentPresetNumber_);

                if (presentPresetNumber_ < 0 && customPresetName_)
                {
                    CFDictionarySetValue(dict, CFSTR(kAUPresetNameKey), customPresetName_);
                }
                else
                {
                    CFStringRef pName = CFStringCreateWithCString(
                        kCFAllocatorDefault, engine_.programName(engine_.currentProgram()), kCFStringEncodingUTF8);
                    CFDictionarySetValue(dict, CFSTR(kAUPresetNameKey), pName);
                    CFRelease(pName);
                }

                std::vector<uint8_t> stateBytes;
                engine_.saveState(stateBytes);
                CFDataRef stateData = CFDataCreate(
                    kCFAllocatorDefault,
                    stateBytes.data(),
                    (CFIndex)stateBytes.size());
                CFDictionarySetValue(dict, CFSTR(kAUPresetDataKey), stateData);
                CFRelease(stateData);

                *static_cast<CFDictionaryRef*>(outData) = dict;
                *ioDataSize = sizeof(CFDictionaryRef);
                return noErr;
            }

            case kAudioUnitProperty_ContextName:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(CFStringRef)) return kAudioUnitErr_InvalidPropertyValue;
                if (contextName_) CFRetain(contextName_);
                *static_cast<CFStringRef*>(outData) = contextName_;
                *ioDataSize = sizeof(CFStringRef);
                return noErr;

            case kAudioUnitProperty_HostCallbacks:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(HostCallbackInfo)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<HostCallbackInfo*>(outData) = hostCallbacks_;
                *ioDataSize = sizeof(HostCallbackInfo);
                return noErr;

            case kAudioUnitProperty_CocoaUI:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(AudioUnitCocoaViewInfo)) return kAudioUnitErr_InvalidPropertyValue;
                CFBundleRef bundle = CFBundleGetBundleWithIdentifier(CFSTR("com.forgery.dubsynth.au"));
                if (!bundle) return kAudioUnitErr_InvalidProperty;
                CFURLRef url = CFBundleCopyBundleURL(bundle);
                AudioUnitCocoaViewInfo info{};
                info.mCocoaAUViewBundleLocation = url;
                info.mCocoaAUViewClass[0] = CFSTR("ForgeryDubSynthAUCocoaFactory");
                CFRetain(info.mCocoaAUViewClass[0]);
                *static_cast<AudioUnitCocoaViewInfo*>(outData) = info;
                *ioDataSize = sizeof(AudioUnitCocoaViewInfo);
                return noErr;
            }

            case kDubSynthAUProp_GetBridge:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (*ioDataSize < sizeof(void*)) return kAudioUnitErr_InvalidPropertyValue;
                *static_cast<dubsynth::IGuiParameterBridge**>(outData) = static_cast<dubsynth::IGuiParameterBridge*>(this);
                *ioDataSize = sizeof(void*);
                return noErr;

            default:
                return kAudioUnitErr_InvalidProperty;
        }
    }

    OSStatus setProperty(AudioUnitPropertyID propId,
                         AudioUnitScope scope,
                         AudioUnitElement elem,
                         const void* inData,
                         UInt32 inDataSize)
    {
        if (!inData) return kAudio_ParamError;

        switch (propId)
        {
            case kAudioUnitProperty_StreamFormat:
            {
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                if (initialized_) return kAudioUnitErr_Initialized;
                if (inDataSize < sizeof(AudioStreamBasicDescription))
                    return kAudioUnitErr_InvalidPropertyValue;
                const auto& asbd = *static_cast<const AudioStreamBasicDescription*>(inData);
                const UInt32 reqFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved;
                if (asbd.mFormatID != kAudioFormatLinearPCM ||
                    asbd.mChannelsPerFrame != 2 ||
                    asbd.mBitsPerChannel != 32 ||
                    asbd.mBytesPerFrame != sizeof(float) ||
                    asbd.mBytesPerPacket != sizeof(float) ||
                    asbd.mFramesPerPacket != 1 ||
                    (asbd.mFormatFlags & reqFlags) != reqFlags ||
                    asbd.mSampleRate < 0.0)
                    return kAudioUnitErr_FormatNotSupported;
                if (asbd.mSampleRate > 0.0)
                {
                    if (!dubsynth::isFiniteDouble(asbd.mSampleRate) || asbd.mSampleRate < 8000.0 || asbd.mSampleRate > 384000.0)
                        return kAudioUnitErr_FormatNotSupported;
                    streamFormat_.mSampleRate = asbd.mSampleRate;
                    notifyPropertyChanged(kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0);
                }
                notifyPropertyChanged(propId, scope, elem);
                return noErr;
            }

            case kAudioUnitProperty_SampleRate:
            {
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                if (initialized_) return kAudioUnitErr_Initialized;
                if (inDataSize < sizeof(Float64))
                    return kAudioUnitErr_InvalidPropertyValue;
                const Float64 sr = *static_cast<const Float64*>(inData);
                if (!dubsynth::isFiniteDouble(sr) || sr < 8000.0 || sr > 384000.0)
                    return kAudioUnitErr_InvalidPropertyValue;
                streamFormat_.mSampleRate = sr;
                notifyPropertyChanged(propId, scope, elem);
                notifyPropertyChanged(kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0);
                return noErr;
            }

            case kAudioUnitProperty_ShouldAllocateBuffer:
            {
                if (scope == kAudioUnitScope_Input)  return kAudioUnitErr_InvalidElement;
                if (scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
                if (elem != 0)                       return kAudioUnitErr_InvalidElement;
                if (initialized_) return kAudioUnitErr_Initialized;
                if (inDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                shouldAllocateBuffer_ = (*static_cast<const UInt32*>(inData) != 0) ? 1u : 0u;
                return noErr;
            }

            case kAudioUnitProperty_MaximumFramesPerSlice:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (initialized_) return kAudioUnitErr_Initialized;
                if (inDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                maxFrames_ = std::max<UInt32>(64, *static_cast<const UInt32*>(inData));
                notifyPropertyChanged(propId, scope, elem);
                return noErr;

            case kAudioUnitProperty_RenderQuality:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (inDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                renderQuality_ = *static_cast<const UInt32*>(inData);
                notifyPropertyChanged(propId, scope, elem);
                return noErr;

            case kAudioUnitProperty_OfflineRender:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (inDataSize < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
                offlineRender_ = (*static_cast<const UInt32*>(inData) != 0) ? 1u : 0u;
                notifyPropertyChanged(propId, scope, elem);
                return noErr;

            case kAudioUnitProperty_PresentPreset:
            case kAudioUnitProperty_CurrentPreset:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (inDataSize < sizeof(AUPreset)) return kAudioUnitErr_InvalidPropertyValue;
                const auto& p = *static_cast<const AUPreset*>(inData);
                if (p.presetNumber >= 0)
                {
                    if (p.presetNumber >= engine_.numPrograms())
                        return kAudioUnitErr_InvalidPropertyValue;
                    engine_.setProgram(p.presetNumber);
                    presentPresetNumber_ = p.presetNumber;
                    if (customPresetName_)
                    {
                        CFRelease(customPresetName_);
                        customPresetName_ = nullptr;
                    }
                    for (int i = 0; i < engine_.numParams(); ++i)
                        sendAUEvent(kAudioUnitEvent_ParameterValueChange, (AudioUnitParameterID)i);
                }
                else
                {
                    // Negative presetNumber indicates a host/user custom preset
                    presentPresetNumber_ = p.presetNumber;
                    if (customPresetName_)
                    {
                        CFRelease(customPresetName_);
                        customPresetName_ = nullptr;
                    }
                    if (p.presetName)
                        customPresetName_ = CFStringCreateCopy(kCFAllocatorDefault, p.presetName);
                }
                notifyPropertyChanged(kAudioUnitProperty_PresentPreset, scope, elem);
                notifyPropertyChanged(kAudioUnitProperty_CurrentPreset, scope, elem);
                return noErr;
            }

            case kAudioUnitProperty_ClassInfo:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (inDataSize < sizeof(CFDictionaryRef)) return kAudioUnitErr_InvalidPropertyValue;
                CFDictionaryRef dict = *static_cast<const CFDictionaryRef*>(inData);
                if (!dict || CFGetTypeID(dict) != CFDictionaryGetTypeID())
                    return kAudioUnitErr_InvalidPropertyValue;

                auto checkInt32Key = [&](CFStringRef key, SInt32 expected) -> bool {
                    CFTypeRef v = CFDictionaryGetValue(dict, key);
                    if (!v) return false;
                    if (CFGetTypeID(v) != CFNumberGetTypeID()) return false;
                    SInt32 actual = 0;
                    CFNumberGetValue(static_cast<CFNumberRef>(v), kCFNumberSInt32Type, &actual);
                    return actual == expected;
                };

                if (!checkInt32Key(CFSTR(kAUPresetTypeKey), (SInt32)kAUType) ||
                    !checkInt32Key(CFSTR(kAUPresetSubtypeKey), (SInt32)kAUSubtype) ||
                    !checkInt32Key(CFSTR(kAUPresetManufacturerKey), (SInt32)kAUManufacturer))
                {
                    return kAudioUnitErr_InvalidPropertyValue;
                }

                CFTypeRef numRef = CFDictionaryGetValue(dict, CFSTR("preset-number"));
                if (numRef && CFGetTypeID(numRef) == CFNumberGetTypeID())
                {
                    SInt32 pNum = 0;
                    CFNumberGetValue(static_cast<CFNumberRef>(numRef), kCFNumberSInt32Type, &pNum);
                    presentPresetNumber_ = pNum;
                }

                CFTypeRef nameRef = CFDictionaryGetValue(dict, CFSTR(kAUPresetNameKey));
                if (nameRef && CFGetTypeID(nameRef) == CFStringGetTypeID())
                {
                    if (customPresetName_) CFRelease(customPresetName_);
                    customPresetName_ = CFStringCreateCopy(kCFAllocatorDefault, static_cast<CFStringRef>(nameRef));
                }

                CFTypeRef stateRef = CFDictionaryGetValue(dict, CFSTR(kAUPresetDataKey));
                if (stateRef && CFGetTypeID(stateRef) == CFDataGetTypeID())
                {
                    CFDataRef stateData = static_cast<CFDataRef>(stateRef);
                    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(CFDataGetBytePtr(stateData));
                    const CFIndex len = CFDataGetLength(stateData);
                    if (bytes && len > 0)
                        engine_.loadState(bytes, (size_t)len);
                }
                notifyPropertyChanged(propId, scope, elem);
                return noErr;
            }

            case kAudioUnitProperty_ContextName:
            {
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (inDataSize < sizeof(CFStringRef)) return kAudioUnitErr_InvalidPropertyValue;
                CFStringRef str = *static_cast<const CFStringRef*>(inData);
                if (contextName_)
                {
                    CFRelease(contextName_);
                    contextName_ = nullptr;
                }
                if (str && CFGetTypeID(str) == CFStringGetTypeID())
                    contextName_ = CFStringCreateCopy(kCFAllocatorDefault, str);
                notifyPropertyChanged(propId, scope, elem);
                return noErr;
            }

            case kAudioUnitProperty_HostCallbacks:
                if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
                if (inDataSize < sizeof(HostCallbackInfo)) return kAudioUnitErr_InvalidPropertyValue;
                hostCallbacks_ = *static_cast<const HostCallbackInfo*>(inData);
                return noErr;

            default:
                return kAudioUnitErr_InvalidProperty;
        }
    }

    // --- Parameters ---
    OSStatus getParameter(AudioUnitParameterID paramId,
                          AudioUnitScope scope,
                          AudioUnitElement elem,
                          AudioUnitParameterValue* outValue)
    {
        if (!outValue) return kAudio_ParamError;
        if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
        if (elem != 0) return kAudioUnitErr_InvalidElement;
        if ((int)paramId >= engine_.numParams()) return kAudioUnitErr_InvalidParameter;
        const auto& pr = engine_.param((int)paramId);
        if (pr.kind == dubsynth::ParamSpec::Kind::Choice)
            *outValue = (AudioUnitParameterValue)engine_.getInt((int)paramId);
        else
            *outValue = (AudioUnitParameterValue)engine_.getNormalised((int)paramId);
        return noErr;
    }

    OSStatus setParameter(AudioUnitParameterID paramId,
                          AudioUnitScope scope,
                          AudioUnitElement elem,
                          AudioUnitParameterValue value,
                          UInt32 /*bufferOffset*/)
    {
        if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
        if (elem != 0) return kAudioUnitErr_InvalidElement;
        if ((int)paramId >= engine_.numParams()) return kAudioUnitErr_InvalidParameter;
        if (!dubsynth::isFiniteFloat(value)) return noErr;
        const auto& pr = engine_.param((int)paramId);
        if (pr.kind == dubsynth::ParamSpec::Kind::Choice)
            engine_.set((int)paramId, std::round(value));
        else
            engine_.setNormalised((int)paramId, value);
        return noErr;
    }

    OSStatus scheduleParameters(const AudioUnitParameterEvent* events, UInt32 numEvents)
    {
        if (!events && numEvents > 0) return kAudio_ParamError;
        for (UInt32 i = 0; i < numEvents; ++i)
        {
            const auto& e = events[i];
            if (e.eventType == kParameterEvent_Immediate)
                setParameter(e.parameter, e.scope, e.element, e.eventValues.immediate.value, e.eventValues.immediate.bufferOffset);
            else if (e.eventType == kParameterEvent_Ramped)
                setParameter(e.parameter, e.scope, e.element, e.eventValues.ramp.endValue, 0);
        }
        return noErr;
    }

    // --- Listeners & Render Notifies ---
    OSStatus addPropertyListener(AudioUnitPropertyID propId, AudioUnitPropertyListenerProc proc, void* userData)
    {
        if (!proc) return kAudio_ParamError;
        std::lock_guard<std::mutex> lock(listenerMutex_);
        listeners_.push_back({ propId, proc, userData });
        return noErr;
    }

    OSStatus removePropertyListener(AudioUnitPropertyID propId, AudioUnitPropertyListenerProc proc)
    {
        std::lock_guard<std::mutex> lock(listenerMutex_);
        listeners_.erase(
            std::remove_if(listeners_.begin(), listeners_.end(), [&](const PropertyListenerEntry& e) {
                return e.propId == propId && e.proc == proc;
            }),
            listeners_.end());
        return noErr;
    }

    OSStatus removePropertyListenerWithUserData(AudioUnitPropertyID propId, AudioUnitPropertyListenerProc proc, void* userData)
    {
        std::lock_guard<std::mutex> lock(listenerMutex_);
        listeners_.erase(
            std::remove_if(listeners_.begin(), listeners_.end(), [&](const PropertyListenerEntry& e) {
                return e.propId == propId && e.proc == proc && e.userData == userData;
            }),
            listeners_.end());
        return noErr;
    }

    OSStatus addRenderNotify(AURenderCallback proc, void* userData)
    {
        if (!proc) return kAudio_ParamError;
        std::lock_guard<std::mutex> lock(listenerMutex_);
        renderNotifies_.push_back({ proc, userData });
        return noErr;
    }

    OSStatus removeRenderNotify(AURenderCallback proc, void* userData)
    {
        std::lock_guard<std::mutex> lock(listenerMutex_);
        renderNotifies_.erase(
            std::remove_if(renderNotifies_.begin(), renderNotifies_.end(), [&](const RenderNotifyEntry& e) {
                return e.proc == proc && e.userData == userData;
            }),
            renderNotifies_.end());
        return noErr;
    }

    // --- MIDI ---
    OSStatus midiEvent(UInt32 status, UInt32 data1, UInt32 data2, UInt32 offsetSampleFrame)
    {
        const uint8_t msgType = (uint8_t)(status & 0xF0u);
        if (msgType == 0xC0) // Program Change
        {
            if ((int)data1 < engine_.numPrograms())
            {
                engine_.setProgram((int)data1);
                presentPresetNumber_ = (SInt32)data1;
            }
            return noErr;
        }
        if (msgType == 0xB0)
        {
            const int cc = (int)(data1 & 0x7Fu);
            const float norm = (float)(data2 & 0x7Fu) / 127.0f;
            if (cc == 1)       engine_.setModWheelNorm(norm);
            else if (cc == 64) engine_.setSustainNorm(norm);
            else if (cc == 120 || cc == 123) engine_.requestPanic();
        }
        else if (msgType == 0xE0)
        {
            const int raw14 = (int)((data1 & 0x7Fu) | ((data2 & 0x7Fu) << 7));
            engine_.setPitchBendNorm((float)raw14 / 16383.0f);
        }

        dubsynth::SynthMidiEvent me{};
        me.sampleOffset = (int)offsetSampleFrame;
        me.data[0] = (uint8_t)(status & 0xFFu);
        me.data[1] = (uint8_t)(data1  & 0x7Fu);
        me.data[2] = (uint8_t)(data2  & 0x7Fu);
        std::lock_guard<std::mutex> lock(midiMutex_);
        if (pendingMidi_.size() < 512)
            pendingMidi_.push_back(me);
        return noErr;
    }

    OSStatus startNote(MusicDeviceInstrumentID /*instrId*/,
                       MusicDeviceGroupID /*groupId*/,
                       NoteInstanceID* outNoteId,
                       UInt32 offsetSampleFrame,
                       const MusicDeviceNoteParams* inParams)
    {
        if (!inParams) return kAudio_ParamError;
        const float safePitch = dubsynth::safeClamp(inParams->mPitch, 0.0f, 127.0f, 60.0f);
        const float safeVel   = dubsynth::safeClamp(inParams->mVelocity, 1.0f, 127.0f, 100.0f);
        const int pitch = dubsynth::clamp((int)std::lround(safePitch), 0, 127);
        const int vel   = dubsynth::clamp((int)std::lround(safeVel), 1, 127);
        midiEvent(0x90u, (UInt32)pitch, (UInt32)vel, offsetSampleFrame);
        if (outNoteId) *outNoteId = (NoteInstanceID)pitch;
        return noErr;
    }

    OSStatus stopNote(MusicDeviceGroupID /*groupId*/, NoteInstanceID noteId, UInt32 offsetSampleFrame)
    {
        const int pitch = dubsynth::clamp((int)noteId, 0, 127);
        midiEvent(0x80u, (UInt32)pitch, 0u, offsetSampleFrame);
        return noErr;
    }

    // --- Render ---
    OSStatus render(AudioUnitRenderActionFlags* ioActionFlags,
                    const AudioTimeStamp* inTimeStamp,
                    UInt32 inOutputBusNumber,
                    UInt32 inNumberFrames,
                    AudioBufferList* ioData)
    {
        if (!initialized_) return kAudioUnitErr_Uninitialized;
        if (inOutputBusNumber != 0) return kAudioUnitErr_InvalidElement;
        if (!ioData || ioData->mNumberBuffers < 2) return kAudio_ParamError;
        if (inNumberFrames > maxFrames_) return kAudioUnitErr_TooManyFramesToProcess;

        AudioUnitRenderActionFlags preFlags = (ioActionFlags ? *ioActionFlags : 0) | kAudioUnitRenderAction_PreRender;
        invokeRenderNotifies(&preFlags, inTimeStamp, inOutputBusNumber, inNumberFrames, ioData);

        double bpm = 120.0;
        if (hostCallbacks_.beatAndTempoProc)
        {
            Float64 beat = 0.0, tempo = 120.0;
            if (hostCallbacks_.beatAndTempoProc(hostCallbacks_.hostUserData, &beat, &tempo) == noErr &&
                dubsynth::isFiniteDouble(tempo) && tempo > 0.0)
                bpm = tempo;
        }

        std::vector<dubsynth::SynthMidiEvent> events;
        {
            std::lock_guard<std::mutex> lock(midiMutex_);
            events.swap(pendingMidi_);
        }
        const int maxOff = std::max(0, (int)inNumberFrames - 1);
        for (auto& e : events)
            e.sampleOffset = dubsynth::clamp(e.sampleOffset, 0, maxOff);
        std::stable_sort(events.begin(), events.end(),
            [](const dubsynth::SynthMidiEvent& a, const dubsynth::SynthMidiEvent& b) {
                return a.sampleOffset < b.sampleOffset;
            });

        if (scratchL_.size() < inNumberFrames)
        {
            scratchL_.resize(inNumberFrames, 0.0f);
            scratchR_.resize(inNumberFrames, 0.0f);
        }

        float* outL = static_cast<float*>(ioData->mBuffers[0].mData);
        float* outR = static_cast<float*>(ioData->mBuffers[1].mData);
        if (!outL)
        {
            if (!shouldAllocateBuffer_) return kAudio_ParamError;
            outL = scratchL_.data();
            ioData->mBuffers[0].mData = outL;
        }
        if (!outR)
        {
            if (!shouldAllocateBuffer_) return kAudio_ParamError;
            outR = scratchR_.data();
            ioData->mBuffers[1].mData = outR;
        }
        ioData->mBuffers[0].mDataByteSize = inNumberFrames * sizeof(float);
        ioData->mBuffers[1].mDataByteSize = inNumberFrames * sizeof(float);

        if (inNumberFrames > 0)
        {
            ScopedDenormalsOffAU denormalsGuard;
            engine_.processBlock(
                outL, outR, (int)inNumberFrames, bpm,
                events.empty() ? nullptr : events.data(), (int)events.size());
        }

        AudioUnitRenderActionFlags postFlags = (ioActionFlags ? *ioActionFlags : 0) | kAudioUnitRenderAction_PostRender;
        invokeRenderNotifies(&postFlags, inTimeStamp, inOutputBusNumber, inNumberFrames, ioData);
        return noErr;
    }

private:
    void sendAUEvent(AudioUnitEventType type, AudioUnitParameterID paramId)
    {
        AudioUnitEvent ev{};
        ev.mEventType = type;
        ev.mArgument.mParameter.mAudioUnit   = component_;
        ev.mArgument.mParameter.mParameterID = paramId;
        ev.mArgument.mParameter.mScope       = kAudioUnitScope_Global;
        ev.mArgument.mParameter.mElement     = 0;
        AUEventListenerNotify(nullptr, nullptr, &ev);
    }

    void notifyPropertyChanged(AudioUnitPropertyID propId, AudioUnitScope scope, AudioUnitElement elem)
    {
        std::vector<PropertyListenerEntry> copy;
        {
            std::lock_guard<std::mutex> lock(listenerMutex_);
            copy = listeners_;
        }
        for (const auto& e : copy)
        {
            if (e.propId == propId && e.proc)
                e.proc(e.userData, component_, propId, scope, elem);
        }
    }

    void invokeRenderNotifies(AudioUnitRenderActionFlags* flags,
                              const AudioTimeStamp* ts,
                              UInt32 bus,
                              UInt32 frames,
                              AudioBufferList* data)
    {
        std::vector<RenderNotifyEntry> copy;
        {
            std::lock_guard<std::mutex> lock(listenerMutex_);
            copy = renderNotifies_;
        }
        for (const auto& e : copy)
        {
            if (e.proc)
                e.proc(e.userData, flags, ts, bus, frames, data);
        }
    }

    AudioComponentInstance      component_ = nullptr;
    dubsynth::DubSynthEngine    engine_;
    AudioStreamBasicDescription streamFormat_{};
    HostCallbackInfo            hostCallbacks_{};
    UInt32                      maxFrames_ = 4096;
    UInt32                      shouldAllocateBuffer_ = 1;
    UInt32                      renderQuality_ = 127;
    UInt32                      offlineRender_ = 0;
    bool                        initialized_ = false;
    int                         viewWidth_  = 1180;
    int                         viewHeight_ = 720;
    SInt32                      presentPresetNumber_ = 0;
    CFStringRef                 customPresetName_ = nullptr;
    CFStringRef                 contextName_ = nullptr;
    std::vector<float>          initialDefaults_;
    std::vector<float>          scratchL_, scratchR_;
    std::vector<AUPreset>       presets_;
    std::mutex                  listenerMutex_;
    std::vector<PropertyListenerEntry> listeners_;
    std::vector<RenderNotifyEntry>     renderNotifies_;
    std::mutex                         midiMutex_;
    std::vector<dubsynth::SynthMidiEvent> pendingMidi_;
};

// ---------------------------------------------------------------------------
// AudioComponent C Dispatch Shims
// ---------------------------------------------------------------------------
static inline DubSynthAUInstance* implFrom(void* self)
{
    return static_cast<DubSynthAUWrapper*>(self)->impl;
}

static OSStatus au_Initialize(void* self) { return implFrom(self)->initialize(); }
static OSStatus au_Uninitialize(void* self) { return implFrom(self)->uninitialize(); }
static OSStatus au_Reset(void* self, AudioUnitScope s, AudioUnitElement e) { return implFrom(self)->reset(s, e); }

static OSStatus au_GetPropertyInfo(void* self, AudioUnitPropertyID id, AudioUnitScope s, AudioUnitElement e, UInt32* sz, Boolean* wr)
{ return implFrom(self)->getPropertyInfo(id, s, e, sz, wr); }

static OSStatus au_GetProperty(void* self, AudioUnitPropertyID id, AudioUnitScope s, AudioUnitElement e, void* data, UInt32* sz)
{ return implFrom(self)->getProperty(id, s, e, data, sz); }

static OSStatus au_SetProperty(void* self, AudioUnitPropertyID id, AudioUnitScope s, AudioUnitElement e, const void* data, UInt32 sz)
{ return implFrom(self)->setProperty(id, s, e, data, sz); }

static OSStatus au_AddPropertyListener(void* self, AudioUnitPropertyID id, AudioUnitPropertyListenerProc p, void* ud)
{ return implFrom(self)->addPropertyListener(id, p, ud); }

static OSStatus au_RemovePropertyListener(void* self, AudioUnitPropertyID id, AudioUnitPropertyListenerProc p)
{ return implFrom(self)->removePropertyListener(id, p); }

static OSStatus au_RemovePropertyListenerWithUserData(void* self, AudioUnitPropertyID id, AudioUnitPropertyListenerProc p, void* ud)
{ return implFrom(self)->removePropertyListenerWithUserData(id, p, ud); }

static OSStatus au_AddRenderNotify(void* self, AURenderCallback p, void* ud)
{ return implFrom(self)->addRenderNotify(p, ud); }

static OSStatus au_RemoveRenderNotify(void* self, AURenderCallback p, void* ud)
{ return implFrom(self)->removeRenderNotify(p, ud); }

static OSStatus au_GetParameter(void* self, AudioUnitParameterID id, AudioUnitScope s, AudioUnitElement e, AudioUnitParameterValue* v)
{ return implFrom(self)->getParameter(id, s, e, v); }

static OSStatus au_SetParameter(void* self, AudioUnitParameterID id, AudioUnitScope s, AudioUnitElement e, AudioUnitParameterValue v, UInt32 off)
{ return implFrom(self)->setParameter(id, s, e, v, off); }

static OSStatus au_ScheduleParameters(void* self, const AudioUnitParameterEvent* ev, UInt32 n)
{ return implFrom(self)->scheduleParameters(ev, n); }

static OSStatus au_Render(void* self, AudioUnitRenderActionFlags* f, const AudioTimeStamp* ts, UInt32 bus, UInt32 n, AudioBufferList* data)
{ return implFrom(self)->render(f, ts, bus, n, data); }

static OSStatus au_MIDIEvent(void* self, UInt32 st, UInt32 d1, UInt32 d2, UInt32 off)
{ return implFrom(self)->midiEvent(st, d1, d2, off); }

static OSStatus au_SysEx(void* /*self*/, const UInt8* /*inData*/, UInt32 /*inLength*/)
{ return noErr; }

static OSStatus au_StartNote(void* self, MusicDeviceInstrumentID i, MusicDeviceGroupID g, NoteInstanceID* outId, UInt32 off, const MusicDeviceNoteParams* p)
{ return implFrom(self)->startNote(i, g, outId, off, p); }

static OSStatus au_StopNote(void* self, MusicDeviceGroupID g, NoteInstanceID id, UInt32 off)
{ return implFrom(self)->stopNote(g, id, off); }

static AudioComponentMethod au_Lookup(SInt16 selector)
{
    switch (selector)
    {
        case kAudioUnitInitializeSelect:                        return (AudioComponentMethod)au_Initialize;
        case kAudioUnitUninitializeSelect:                      return (AudioComponentMethod)au_Uninitialize;
        case kAudioUnitGetPropertyInfoSelect:                   return (AudioComponentMethod)au_GetPropertyInfo;
        case kAudioUnitGetPropertySelect:                       return (AudioComponentMethod)au_GetProperty;
        case kAudioUnitSetPropertySelect:                       return (AudioComponentMethod)au_SetProperty;
        case kAudioUnitAddPropertyListenerSelect:               return (AudioComponentMethod)au_AddPropertyListener;
        case kAudioUnitRemovePropertyListenerSelect:            return (AudioComponentMethod)au_RemovePropertyListener;
        case kAudioUnitRemovePropertyListenerWithUserDataSelect:return (AudioComponentMethod)au_RemovePropertyListenerWithUserData;
        case kAudioUnitAddRenderNotifySelect:                   return (AudioComponentMethod)au_AddRenderNotify;
        case kAudioUnitRemoveRenderNotifySelect:                return (AudioComponentMethod)au_RemoveRenderNotify;
        case kAudioUnitGetParameterSelect:                      return (AudioComponentMethod)au_GetParameter;
        case kAudioUnitSetParameterSelect:                      return (AudioComponentMethod)au_SetParameter;
        case kAudioUnitScheduleParametersSelect:                return (AudioComponentMethod)au_ScheduleParameters;
        case kAudioUnitRenderSelect:                            return (AudioComponentMethod)au_Render;
        case kAudioUnitResetSelect:                             return (AudioComponentMethod)au_Reset;
        case kMusicDeviceMIDIEventSelect:                       return (AudioComponentMethod)au_MIDIEvent;
        case kMusicDeviceSysExSelect:                           return (AudioComponentMethod)au_SysEx;
        case kMusicDeviceStartNoteSelect:                       return (AudioComponentMethod)au_StartNote;
        case kMusicDeviceStopNoteSelect:                        return (AudioComponentMethod)au_StopNote;
        default:                                                return nullptr;
    }
}

static OSStatus au_Open(void* self, AudioComponentInstance instance)
{
    auto* wrap = static_cast<DubSynthAUWrapper*>(self);
    wrap->impl = new DubSynthAUInstance(instance);
    return noErr;
}

static OSStatus au_Close(void* self)
{
    auto* wrap = static_cast<DubSynthAUWrapper*>(self);
    delete wrap->impl;
    wrap->impl = nullptr;
    delete wrap;
    return noErr;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Cocoa AU View Wrapper & Factory (<AUCocoaUIBase>)
// ---------------------------------------------------------------------------
@interface ForgeryDubSynthAUContainerView : NSView {
    dubsynth::DubSynthPlugView* plugView_;
    NSView*                     innerView_;
}
- (instancetype)initWithFrame:(NSRect)frame bridge:(dubsynth::IGuiParameterBridge*)bridge;
@end

@implementation ForgeryDubSynthAUContainerView

- (instancetype)initWithFrame:(NSRect)frame bridge:(dubsynth::IGuiParameterBridge*)bridge
{
    self = [super initWithFrame:frame];
    if (self)
    {
        plugView_ = new dubsynth::DubSynthPlugView(bridge);
        void* rawView = plugView_->createStandaloneNSView();
        innerView_ = (__bridge_transfer NSView*)rawView;
        if (innerView_)
        {
            [innerView_ setFrame:[self bounds]];
            [innerView_ setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];
            [self addSubview:innerView_];
        }
    }
    return self;
}

- (void)dealloc
{
    if (plugView_)
    {
        plugView_->removed();
        plugView_->release();
        plugView_ = nullptr;
    }
    innerView_ = nil;
}

@end

@interface ForgeryDubSynthAUCocoaFactory : NSObject <AUCocoaUIBase>
@end

@implementation ForgeryDubSynthAUCocoaFactory

- (unsigned)interfaceVersion
{
    return 0;
}

- (NSString*)description
{
    return @"Forgery Dub Synth (DUB-01)";
}

- (NSView*)uiViewForAudioUnit:(AudioUnit)inAudioUnit withSize:(NSSize)inPreferredSize
{
    dubsynth::IGuiParameterBridge* bridge = nullptr;
    UInt32 size = sizeof(bridge);
    const OSStatus err = AudioUnitGetProperty(
        inAudioUnit, kDubSynthAUProp_GetBridge, kAudioUnitScope_Global, 0, &bridge, &size);
    if (err != noErr || !bridge) return nil;

    int w = 1180, h = 720;
    bridge->getViewSize(w, h);
    if (inPreferredSize.width >= 590 && inPreferredSize.height >= 360)
    {
        w = (int)std::lround(inPreferredSize.width);
        h = (int)std::lround(inPreferredSize.height);
    }
    NSRect frame = NSMakeRect(0, 0, (CGFloat)w, (CGFloat)h);
    return [[ForgeryDubSynthAUContainerView alloc] initWithFrame:frame bridge:bridge];
}

@end

// ---------------------------------------------------------------------------
// AudioComponent Entry Point
// ---------------------------------------------------------------------------
extern "C" __attribute__((visibility("default")))
void* DubSynthAUFactory(const AudioComponentDescription* /*inDesc*/)
{
    auto* wrap = new DubSynthAUWrapper();
    wrap->iface.Open     = au_Open;
    wrap->iface.Close    = au_Close;
    wrap->iface.Lookup   = au_Lookup;
    wrap->iface.reserved = nullptr;
    wrap->impl           = nullptr;
    return &wrap->iface;
}
