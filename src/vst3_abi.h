// vst3_abi.h - Clean-room VST 3.7+ binary interface definitions for Windows x64 & macOS Universal.
//
// SPDX-License-Identifier: MIT
//
// Describes the standard COM-compatible (Windows) and non-COM (macOS/Linux) binary layout,
// vtables, struct alignments, and interface UIDs required by VST3 hosts.

#ifndef DUB_SYNTH_VST3_ABI_H
#define DUB_SYNTH_VST3_ABI_H

#include <cstdint>
#include <cstring>

#if defined(_WIN32)
  #define VST3_API __stdcall
  #define VST3_EXPORT __declspec(dllexport)
#else
  #define VST3_API
  #define VST3_EXPORT __attribute__((visibility("default")))
#endif

#pragma pack(push, 16)

namespace vst3 {

using int8     = int8_t;
using uint8    = uint8_t;
using int16    = int16_t;
using uint16   = uint16_t;
using int32    = int32_t;
using uint32   = uint32_t;
using int64    = int64_t;
using uint64   = uint64_t;
using TSize    = int64_t;
using tresult  = int32_t;
using TBool    = uint8_t;
using char8    = char;
using char16   = char16_t;
using TChar    = char16_t;
using FIDString = const char*;

using TUID        = char[16];
using String128   = TChar[128];
using ParamID     = uint32;
using ParamValue  = double;
using UnitID      = int32;
using ProgramListID = int32;
using CtrlNumber  = int16;
using MediaType   = int32;
using BusDirection = int32;
using BusType     = int32;
using IoMode      = int32;
using SpeakerArrangement = uint64;
using Speaker     = uint64;
using Sample32    = float;
using Sample64    = double;
using SampleRate  = double;
using TSamples    = int64;
using TQuarterNotes = double;

// Platform-appropriate VST3 result codes (COM_COMPATIBLE=1 on Windows, 0 on macOS/Linux)
#if defined(_WIN32)
enum : tresult
{
    kNoInterface     = static_cast<tresult>(0x80004002L), // E_NOINTERFACE
    kResultOk        = static_cast<tresult>(0x00000000L), // S_OK
    kResultTrue      = kResultOk,
    kResultFalse     = static_cast<tresult>(0x00000001L), // S_FALSE
    kInvalidArgument = static_cast<tresult>(0x80070057L), // E_INVALIDARG
    kNotImplemented  = static_cast<tresult>(0x80004001L), // E_NOTIMPL
    kInternalError   = static_cast<tresult>(0x80004005L), // E_FAIL
    kNotInitialized  = static_cast<tresult>(0x8000FFFFL), // E_UNEXPECTED
    kOutOfMemory     = static_cast<tresult>(0x8007000EL)  // E_OUTOFMEMORY
};
#else
enum : tresult
{
    kNoInterface     = -1,
    kResultOk        = 0,
    kResultTrue      = kResultOk,
    kResultFalse     = 1,
    kInvalidArgument = 2,
    kNotImplemented  = 3,
    kInternalError   = 4,
    kNotInitialized  = 5,
    kOutOfMemory     = 6
};
#endif

// Windows COM GUID byte layout for INLINE_UID(l1, l2, l3, l4)
#define VST3_COM_UID(l1, l2, l3, l4) { \
    (char)(((uint32)(l1)      ) & 0xFF), (char)(((uint32)(l1) >>  8) & 0xFF), \
    (char)(((uint32)(l1) >> 16) & 0xFF), (char)(((uint32)(l1) >> 24) & 0xFF), \
    (char)(((uint32)(l2) >> 16) & 0xFF), (char)(((uint32)(l2) >> 24) & 0xFF), \
    (char)(((uint32)(l2)      ) & 0xFF), (char)(((uint32)(l2) >>  8) & 0xFF), \
    (char)(((uint32)(l3) >> 24) & 0xFF), (char)(((uint32)(l3) >> 16) & 0xFF), \
    (char)(((uint32)(l3) >>  8) & 0xFF), (char)(((uint32)(l3)      ) & 0xFF), \
    (char)(((uint32)(l4) >> 24) & 0xFF), (char)(((uint32)(l4) >> 16) & 0xFF), \
    (char)(((uint32)(l4) >>  8) & 0xFF), (char)(((uint32)(l4)      ) & 0xFF)  \
}

// Non-COM big-endian byte layout used on macOS/Linux (COM_COMPATIBLE=0)
#define VST3_RAW_UID(l1, l2, l3, l4) { \
    (char)(((uint32)(l1) >> 24) & 0xFF), (char)(((uint32)(l1) >> 16) & 0xFF), \
    (char)(((uint32)(l1) >>  8) & 0xFF), (char)(((uint32)(l1)      ) & 0xFF), \
    (char)(((uint32)(l2) >> 24) & 0xFF), (char)(((uint32)(l2) >> 16) & 0xFF), \
    (char)(((uint32)(l2) >>  8) & 0xFF), (char)(((uint32)(l2)      ) & 0xFF), \
    (char)(((uint32)(l3) >> 24) & 0xFF), (char)(((uint32)(l3) >> 16) & 0xFF), \
    (char)(((uint32)(l3) >>  8) & 0xFF), (char)(((uint32)(l3)      ) & 0xFF), \
    (char)(((uint32)(l4) >> 24) & 0xFF), (char)(((uint32)(l4) >> 16) & 0xFF), \
    (char)(((uint32)(l4) >>  8) & 0xFF), (char)(((uint32)(l4)      ) & 0xFF)  \
}

#if defined(_WIN32)
  #define VST3_NATIVE_UID(l1, l2, l3, l4) VST3_COM_UID(l1, l2, l3, l4)
#else
  #define VST3_NATIVE_UID(l1, l2, l3, l4) VST3_RAW_UID(l1, l2, l3, l4)
#endif

// Matches both Windows COM byte order and non-COM big-endian byte order
inline bool iidEqual(const char* a, uint32 l1, uint32 l2, uint32 l3, uint32 l4)
{
    if (!a) return false;
    const char com[16] = VST3_COM_UID(l1, l2, l3, l4);
    if (std::memcmp(a, com, 16) == 0) return true;
    const char raw[16] = {
        (char)((l1 >> 24) & 0xFF), (char)((l1 >> 16) & 0xFF), (char)((l1 >> 8) & 0xFF), (char)(l1 & 0xFF),
        (char)((l2 >> 24) & 0xFF), (char)((l2 >> 16) & 0xFF), (char)((l2 >> 8) & 0xFF), (char)(l2 & 0xFF),
        (char)((l3 >> 24) & 0xFF), (char)((l3 >> 16) & 0xFF), (char)((l3 >> 8) & 0xFF), (char)(l3 & 0xFF),
        (char)((l4 >> 24) & 0xFF), (char)((l4 >> 16) & 0xFF), (char)((l4 >> 8) & 0xFF), (char)(l4 & 0xFF)
    };
    return std::memcmp(a, raw, 16) == 0;
}

inline void copyWString(TChar* dst, size_t maxCount, const char* srcAscii)
{
    if (!dst || maxCount == 0) return;
    size_t i = 0;
    while (srcAscii && srcAscii[i] != '\0' && i + 1 < maxCount)
    {
        dst[i] = static_cast<TChar>(static_cast<unsigned char>(srcAscii[i]));
        ++i;
    }
    dst[i] = 0;
}

inline void copyCString(char* dst, size_t maxCount, const char* src)
{
    if (!dst || maxCount == 0) return;
    size_t i = 0;
    while (src && src[i] != '\0' && i + 1 < maxCount)
    {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

// ---------------------------------------------------------------------------
// FUnknown & IPluginBase
// ---------------------------------------------------------------------------
class FUnknown
{
public:
    virtual tresult VST3_API queryInterface(const TUID _iid, void** obj) = 0;
    virtual uint32  VST3_API addRef() = 0;
    virtual uint32  VST3_API release() = 0;
};
// FUnknown IID: 00000000-00000000-C0000000-00000046

class IPluginBase : public FUnknown
{
public:
    virtual tresult VST3_API initialize(FUnknown* context) = 0;
    virtual tresult VST3_API terminate() = 0;
};
// IPluginBase IID: 22888DDB-156E45AE-8358B348-08190625

// ---------------------------------------------------------------------------
// Plugin Factory (IPluginFactory, IPluginFactory2, IPluginFactory3)
// ---------------------------------------------------------------------------
struct PFactoryInfo
{
    enum
    {
        kNoFlags = 0,
        kClassesDiscardable = 1 << 0,
        kLicenseCheck = 1 << 1,
        kComponentNonDiscardable = 1 << 3,
        kUnicode = 1 << 4,
        kNameSize = 64,
        kUrlSize = 256,
        kEmailSize = 128
    };
    char8 vendor[kNameSize];
    char8 url[kUrlSize];
    char8 email[kEmailSize];
    int32 flags;
};

struct PClassInfo
{
    enum
    {
        kManyInstances = 0x7FFFFFFF,
        kCategorySize = 32,
        kNameSize = 64
    };
    TUID  cid;
    int32 cardinality;
    char8 category[kCategorySize];
    char8 name[kNameSize];
};

struct PClassInfo2
{
    TUID  cid;
    int32 cardinality;
    char8 category[PClassInfo::kCategorySize];
    char8 name[PClassInfo::kNameSize];
    enum
    {
        kVendorSize = 64,
        kVersionSize = 64,
        kSubCategoriesSize = 128
    };
    uint32 classFlags;
    char8  subCategories[kSubCategoriesSize];
    char8  vendor[kVendorSize];
    char8  version[kVersionSize];
    char8  sdkVersion[kVersionSize];
};

struct PClassInfoW
{
    TUID   cid;
    int32  cardinality;
    char8  category[PClassInfo::kCategorySize];
    char16 name[PClassInfo::kNameSize];
    enum
    {
        kVendorSize = 64,
        kVersionSize = 64,
        kSubCategoriesSize = 128
    };
    uint32 classFlags;
    char8  subCategories[kSubCategoriesSize];
    char16 vendor[kVendorSize];
    char16 version[kVersionSize];
    char16 sdkVersion[kVersionSize];
};

class IPluginFactory : public FUnknown
{
public:
    virtual tresult VST3_API getFactoryInfo(PFactoryInfo* info) = 0;
    virtual int32   VST3_API countClasses() = 0;
    virtual tresult VST3_API getClassInfo(int32 index, PClassInfo* info) = 0;
    virtual tresult VST3_API createInstance(FIDString cid, FIDString _iid, void** obj) = 0;
};
// IPluginFactory IID: 7A4D811C-52114A1F-AED9D2EE-0B43BF9F

class IPluginFactory2 : public IPluginFactory
{
public:
    virtual tresult VST3_API getClassInfo2(int32 index, PClassInfo2* info) = 0;
};
// IPluginFactory2 IID: 0007B650-F24B4C0B-A464EDB9-F00B2ABB

class IPluginFactory3 : public IPluginFactory2
{
public:
    virtual tresult VST3_API getClassInfoUnicode(int32 index, PClassInfoW* info) = 0;
    virtual tresult VST3_API setHostContext(FUnknown* context) = 0;
};
// IPluginFactory3 IID: 4555A2AB-C1234E57-9B122910-36878931

// ---------------------------------------------------------------------------
// IBStream
// ---------------------------------------------------------------------------
class IBStream : public FUnknown
{
public:
    enum ISeekMode
    {
        kIBSeekSet = 0,
        kIBSeekCur,
        kIBSeekEnd
    };
    virtual tresult VST3_API read(void* buffer, int32 numBytes, int32* numBytesRead = nullptr) = 0;
    virtual tresult VST3_API write(void* buffer, int32 numBytes, int32* numBytesWritten = nullptr) = 0;
    virtual tresult VST3_API seek(int64 pos, int32 mode, int64* result = nullptr) = 0;
    virtual tresult VST3_API tell(int64* pos) = 0;
};
// IBStream IID: C3BF6EA2-30994752-9B6BF990-1EE33E9B

// ---------------------------------------------------------------------------
// Bus, Speaker, Component
// ---------------------------------------------------------------------------
enum MediaTypes
{
    kAudio = 0,
    kEvent,
    kNumMediaTypes
};

enum BusDirections
{
    kInput = 0,
    kOutput
};

enum BusTypes
{
    kMain = 0,
    kAux
};

namespace SpeakerArr
{
    constexpr SpeakerArrangement kEmpty  = 0;
    constexpr SpeakerArrangement kMono   = 1ULL << 19; // kSpeakerM
    constexpr SpeakerArrangement kStereo = (1ULL << 0) | (1ULL << 1); // kSpeakerL | kSpeakerR
}

struct BusInfo
{
    MediaType    mediaType;
    BusDirection direction;
    int32        channelCount;
    String128    name;
    BusType      busType;
    uint32       flags;
    enum BusFlags
    {
        kDefaultActive = 1 << 0,
        kIsControlVoltage = 1 << 1
    };
};

struct RoutingInfo
{
    MediaType mediaType;
    int32     busIndex;
    int32     channel;
};

class IComponent : public IPluginBase
{
public:
    virtual tresult VST3_API getControllerClassId(TUID classId) = 0;
    virtual tresult VST3_API setIoMode(IoMode mode) = 0;
    virtual int32   VST3_API getBusCount(MediaType type, BusDirection dir) = 0;
    virtual tresult VST3_API getBusInfo(MediaType type, BusDirection dir, int32 index, BusInfo& bus) = 0;
    virtual tresult VST3_API getRoutingInfo(RoutingInfo& inInfo, RoutingInfo& outInfo) = 0;
    virtual tresult VST3_API activateBus(MediaType type, BusDirection dir, int32 index, TBool state) = 0;
    virtual tresult VST3_API setActive(TBool state) = 0;
    virtual tresult VST3_API setState(IBStream* state) = 0;
    virtual tresult VST3_API getState(IBStream* state) = 0;
};
// IComponent IID: E831FF31-F2D54301-928EBBEE-25697802

// ---------------------------------------------------------------------------
// Parameters & Events
// ---------------------------------------------------------------------------
class IParamValueQueue : public FUnknown
{
public:
    virtual ParamID VST3_API getParameterId() = 0;
    virtual int32   VST3_API getPointCount() = 0;
    virtual tresult VST3_API getPoint(int32 index, int32& sampleOffset, ParamValue& value) = 0;
    virtual tresult VST3_API addPoint(int32 sampleOffset, ParamValue value, int32& index) = 0;
};
// IParamValueQueue IID: 01263A18-ED074F6F-98C9D356-4686F9BA

class IParameterChanges : public FUnknown
{
public:
    virtual int32             VST3_API getParameterCount() = 0;
    virtual IParamValueQueue* VST3_API getParameterData(int32 index) = 0;
    virtual IParamValueQueue* VST3_API addParameterData(const ParamID& id, int32& index) = 0;
};
// IParameterChanges IID: A4779663-0BB64A56-B44384A8-466FEB9D

struct NoteOnEvent
{
    int16 channel;
    int16 pitch;
    float tuning;
    float velocity;
    int32 length;
    int32 noteId;
};

struct NoteOffEvent
{
    int16 channel;
    int16 pitch;
    float velocity;
    int32 noteId;
    float tuning;
};

struct DataEvent
{
    uint32       size;
    uint32       type;
    const uint8* bytes;
};

struct PolyPressureEvent
{
    int16 channel;
    int16 pitch;
    float pressure;
    int32 noteId;
};

struct ChordEvent
{
    int16        root;
    int16        bassNote;
    int16        mask;
    uint16       textLen;
    const TChar* text;
};

struct ScaleEvent
{
    int16        root;
    int16        mask;
    uint16       textLen;
    const TChar* text;
};

struct LegacyMIDICCOutEvent
{
    uint8 controlNumber;
    int8  channel;
    int8  value;
    int8  value2;
};

struct Event
{
    int32         busIndex;
    int32         sampleOffset;
    TQuarterNotes ppqPosition;
    uint16        flags;
    enum EventFlags
    {
        kIsLive = 1 << 0,
        kUserReserved1 = 1 << 14,
        kUserReserved2 = 1 << 15
    };
    enum EventTypes
    {
        kNoteOnEvent       = 0,
        kNoteOffEvent      = 1,
        kDataEvent         = 2,
        kPolyPressureEvent = 3,
        kNoteExpressionValueEvent = 4,
        kNoteExpressionTextEvent  = 5,
        kChordEvent        = 6,
        kScaleEvent        = 7,
        kLegacyMIDICCOutEvent = 65535
    };
    uint16 type;
    union
    {
        NoteOnEvent          noteOn;
        NoteOffEvent         noteOff;
        DataEvent            data;
        PolyPressureEvent    polyPressure;
        ChordEvent           chord;
        ScaleEvent           scale;
        LegacyMIDICCOutEvent midiCCOut;
    };
};

class IEventList : public FUnknown
{
public:
    virtual int32   VST3_API getEventCount() = 0;
    virtual tresult VST3_API getEvent(int32 index, Event& e) = 0;
    virtual tresult VST3_API addEvent(Event& e) = 0;
};
// IEventList IID: 3A2C4214-346349FE-B2C4F397-B9695A44

// ---------------------------------------------------------------------------
// ProcessContext & AudioProcessor
// ---------------------------------------------------------------------------
struct FrameRate
{
    enum FrameRateFlags
    {
        kPullDownRate = 1 << 0,
        kDropRate     = 1 << 1
    };
    uint32 framesPerSecond;
    uint32 flags;
};

struct Chord
{
    uint8 keyNote;
    uint8 rootNote;
    int16 chordMask;
};

struct ProcessContext
{
    enum StatesAndFlags : uint32
    {
        kPlaying          = 1 << 1,
        kCycleActive      = 1 << 2,
        kRecording        = 1 << 3,
        kSystemTimeValid  = 1 << 8,
        kContTimeValid    = 1 << 17,
        kProjectTimeMusicValid = 1 << 9,
        kBarPositionValid = 1 << 11,
        kCycleValid       = 1 << 12,
        kTempoValid       = 1 << 10,
        kTimeSigValid     = 1 << 13,
        kChordValid       = 1 << 18,
        kSmpteValid       = 1 << 14,
        kClockValid       = 1 << 15
    };
    uint32        state;
    double        sampleRate;
    TSamples      projectTimeSamples;
    int64         systemTime;
    TSamples      continousTimeSamples;
    TQuarterNotes projectTimeMusic;
    TQuarterNotes barPositionMusic;
    TQuarterNotes cycleStartMusic;
    TQuarterNotes cycleEndMusic;
    double        tempo;
    int32         timeSigNumerator;
    int32         timeSigDenominator;
    Chord         chord;
    int32         smpteOffsetSubframes;
    FrameRate     frameRate;
    int32         samplesToNextClock;
};

enum SymbolicSampleSizes
{
    kSample32 = 0,
    kSample64 = 1
};

struct ProcessSetup
{
    int32      processMode;
    int32      symbolicSampleSize;
    int32      maxSamplesPerBlock;
    SampleRate sampleRate;
};

struct AudioBusBuffers
{
    int32  numChannels;
    uint64 silenceFlags;
    union
    {
        Sample32** channelBuffers32;
        Sample64** channelBuffers64;
    };
};

struct ProcessData
{
    int32              processMode;
    int32              symbolicSampleSize;
    int32              numSamples;
    int32              numInputs;
    int32              numOutputs;
    AudioBusBuffers*   inputs;
    AudioBusBuffers*   outputs;
    IParameterChanges* inputParameterChanges;
    IParameterChanges* outputParameterChanges;
    IEventList*        inputEvents;
    IEventList*        outputEvents;
    ProcessContext*    processContext;
};

class IAudioProcessor : public FUnknown
{
public:
    virtual tresult VST3_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
                                                SpeakerArrangement* outputs, int32 numOuts) = 0;
    virtual tresult VST3_API getBusArrangement(BusDirection dir, int32 index, SpeakerArrangement& arr) = 0;
    virtual tresult VST3_API canProcessSampleSize(int32 symbolicSampleSize) = 0;
    virtual uint32  VST3_API getLatencySamples() = 0;
    virtual tresult VST3_API setupProcessing(ProcessSetup& setup) = 0;
    virtual tresult VST3_API setProcessing(TBool state) = 0;
    virtual tresult VST3_API process(ProcessData& data) = 0;
    virtual uint32  VST3_API getTailSamples() = 0;
};
// IAudioProcessor IID: 42043F99-B7DA453C-A569E79D-9AAEC33D

class IProcessContextRequirements : public FUnknown
{
public:
    enum Flags : uint32
    {
        kNeedSystemTime           = 1 << 0,
        kNeedContinousTimeSamples = 1 << 1,
        kNeedProjectTimeMusic     = 1 << 2,
        kNeedBarPositionMusic     = 1 << 3,
        kNeedCycleMusic           = 1 << 4,
        kNeedSamplesToNextClock   = 1 << 5,
        kNeedTempo                = 1 << 6,
        kNeedTimeSignature        = 1 << 7,
        kNeedChord                = 1 << 8,
        kNeedFrameRate            = 1 << 9,
        kNeedTransportState       = 1 << 10
    };
    virtual uint32 VST3_API getProcessContextRequirements() = 0;
};
// IProcessContextRequirements IID: 2A654303-EF764E3D-95B5FE83-730EF6D0

// ---------------------------------------------------------------------------
// IPlugView & IPlugFrame (GUI)
// ---------------------------------------------------------------------------
struct ViewRect
{
    int32 left   = 0;
    int32 top    = 0;
    int32 right  = 0;
    int32 bottom = 0;
    int32 getWidth()  const { return right - left; }
    int32 getHeight() const { return bottom - top; }
};

class IPlugFrame;

class IPlugView : public FUnknown
{
public:
    virtual tresult VST3_API isPlatformTypeSupported(FIDString type) = 0;
    virtual tresult VST3_API attached(void* parent, FIDString type) = 0;
    virtual tresult VST3_API removed() = 0;
    virtual tresult VST3_API onWheel(float distance) = 0;
    virtual tresult VST3_API onKeyDown(char16 key, int16 keyCode, int16 modifiers) = 0;
    virtual tresult VST3_API onKeyUp(char16 key, int16 keyCode, int16 modifiers) = 0;
    virtual tresult VST3_API getSize(ViewRect* size) = 0;
    virtual tresult VST3_API onSize(ViewRect* newSize) = 0;
    virtual tresult VST3_API onFocus(TBool state) = 0;
    virtual tresult VST3_API setFrame(IPlugFrame* frame) = 0;
    virtual tresult VST3_API canResize() = 0;
    virtual tresult VST3_API checkSizeConstraint(ViewRect* rect) = 0;
};
// IPlugView IID: 5BC32507-D06049EA-A6151B52-2B755B29

class IPlugFrame : public FUnknown
{
public:
    virtual tresult VST3_API resizeView(IPlugView* view, ViewRect* newSize) = 0;
};
// IPlugFrame IID: 367FAF01-AFA94693-8D4DA2A0-ED0882A3

// ---------------------------------------------------------------------------
// IEditController, IComponentHandler, IUnitInfo, IMidiMapping
// ---------------------------------------------------------------------------
struct ParameterInfo
{
    ParamID    id;
    String128  title;
    String128  shortTitle;
    String128  units;
    int32      stepCount;
    ParamValue defaultNormalizedValue;
    UnitID     unitId;
    int32      flags;
    enum ParameterFlags
    {
        kNoFlags          = 0,
        kCanAutomate      = 1 << 0,
        kIsReadOnly       = 1 << 1,
        kIsWrapAround     = 1 << 2,
        kIsList           = 1 << 3,
        kIsHidden         = 1 << 4,
        kIsProgramChange  = 1 << 15,
        kIsBypass         = 1 << 16
    };
};

class IComponentHandler : public FUnknown
{
public:
    virtual tresult VST3_API beginEdit(ParamID id) = 0;
    virtual tresult VST3_API performEdit(ParamID id, ParamValue valueNormalized) = 0;
    virtual tresult VST3_API endEdit(ParamID id) = 0;
    virtual tresult VST3_API restartComponent(int32 flags) = 0;
};
// IComponentHandler IID: 93A0BEA3-0BD045DB-8E890B0C-C1E46AC6

enum RestartFlags
{
    kReloadComponent          = 1 << 0,
    kIoChanged                = 1 << 1,
    kParamValuesChanged       = 1 << 2,
    kLatencyChanged           = 1 << 3,
    kParamTitlesChanged       = 1 << 4,
    kMidiCCAssignmentChanged  = 1 << 5,
    kNoteExpressionChanged    = 1 << 6,
    kIoTitlesChanged          = 1 << 7,
    kPrefetchableSupportChanged = 1 << 8,
    kRoutingInfoChanged       = 1 << 9
};

class IEditController : public IPluginBase
{
public:
    virtual tresult     VST3_API setComponentState(IBStream* state) = 0;
    virtual tresult     VST3_API setState(IBStream* state) = 0;
    virtual tresult     VST3_API getState(IBStream* state) = 0;
    virtual int32       VST3_API getParameterCount() = 0;
    virtual tresult     VST3_API getParameterInfo(int32 paramIndex, ParameterInfo& info) = 0;
    virtual tresult     VST3_API getParamStringByValue(ParamID id, ParamValue valueNormalized, String128 string) = 0;
    virtual tresult     VST3_API getParamValueByString(ParamID id, TChar* string, ParamValue& valueNormalized) = 0;
    virtual ParamValue  VST3_API normalizedParamToPlain(ParamID id, ParamValue valueNormalized) = 0;
    virtual ParamValue  VST3_API plainParamToNormalized(ParamID id, ParamValue plainValue) = 0;
    virtual ParamValue  VST3_API getParamNormalized(ParamID id) = 0;
    virtual tresult     VST3_API setParamNormalized(ParamID id, ParamValue value) = 0;
    virtual tresult     VST3_API setComponentHandler(IComponentHandler* handler) = 0;
    virtual IPlugView*  VST3_API createView(FIDString name) = 0;
};
// IEditController IID: DCD7BBE3-7742448D-A874AACC-979C759E

struct UnitInfo
{
    UnitID        id;
    UnitID        parentUnitId;
    String128     name;
    ProgramListID programListId;
};

struct ProgramListInfo
{
    ProgramListID id;
    String128     name;
    int32         programCount;
};

class IUnitInfo : public FUnknown
{
public:
    virtual int32   VST3_API getUnitCount() = 0;
    virtual tresult VST3_API getUnitInfo(int32 unitIndex, UnitInfo& info) = 0;
    virtual int32   VST3_API getProgramListCount() = 0;
    virtual tresult VST3_API getProgramListInfo(int32 listIndex, ProgramListInfo& info) = 0;
    virtual tresult VST3_API getProgramName(ProgramListID listId, int32 programIndex, String128 name) = 0;
    virtual tresult VST3_API getProgramInfo(ProgramListID listId, int32 programIndex, const char* attributeId, String128 attributeValue) = 0;
    virtual tresult VST3_API hasProgramPitchNames(ProgramListID listId, int32 programIndex) = 0;
    virtual tresult VST3_API getProgramPitchName(ProgramListID listId, int32 programIndex, int16 midiPitch, String128 name) = 0;
    virtual UnitID  VST3_API getSelectedUnit() = 0;
    virtual tresult VST3_API selectUnit(UnitID unitId) = 0;
    virtual tresult VST3_API getUnitByBus(MediaType type, BusDirection dir, int32 busIndex, int32 channel, UnitID& unitId) = 0;
    virtual tresult VST3_API setUnitProgramData(int32 listOrUnitId, int32 programIndex, IBStream* data) = 0;
};
// IUnitInfo IID: 3D4BD6B5-913A4FD2-A886E768-A5EB92C1

enum ControllerNumbers : CtrlNumber
{
    kCtrlModWheel       = 1,
    kCtrlVolume         = 7,
    kCtrlPan            = 10,
    kCtrlExpression     = 11,
    kCtrlSustainOnOff   = 64,
    kCtrlAllSoundsOff   = 120,
    kCtrlResetAllCtrls  = 121,
    kCtrlAllNotesOff    = 123,
    kAfterTouch         = 128,
    kPitchBend          = 129,
    kCountCtrlNumber    = 130
};

class IMidiMapping : public FUnknown
{
public:
    virtual tresult VST3_API getMidiControllerAssignment(int32 busIndex, int16 channel,
                                                         CtrlNumber midiControllerNumber, ParamID& id) = 0;
};
// IMidiMapping IID: DF0FF9F7-49B74669-B63AB732-7ADBF5E5

} // namespace vst3

#pragma pack(pop)

#endif // DUB_SYNTH_VST3_ABI_H
