// Licensed under the MIT License
// The binary interface between an ASIO host and an ASIO driver, written for this project.
// No Steinberg SDK files are used or needed. Hosts depend on every value, field order and function order here.
// ASIO is a trademark of Steinberg Media Technologies GmbH.

#pragma once

#include <windows.h>
#include <unknwn.h>
#include <cstddef>
#include <cstdint>

using ASIOInt32 = std::int32_t;
using ASIOError = ASIOInt32;
using ASIOBool = ASIOInt32;
using ASIOSampleType = ASIOInt32;
using ASIOIoFormatType = ASIOInt32;
using ASIOSampleRate = double;

constexpr ASIOBool ASIOFalse = 0;
constexpr ASIOBool ASIOTrue = 1;

enum : ASIOError
{
    ASE_OK = 0,
    ASE_SUCCESS = 0x3f4847a0, // success, for future() only
    ASE_NotPresent = -1000,
    ASE_HWMalfunction = -999,
    ASE_InvalidParameter = -998,
    ASE_InvalidMode = -997,
    ASE_SPNotAdvancing = -996,
    ASE_NoClock = -995,
    ASE_NoMemory = -994,
};

// Little-endian sample types only.
enum : ASIOSampleType
{
    ASIOSTInt16LSB = 16,
    ASIOSTInt24LSB = 17,
    ASIOSTInt32LSB = 18,
    ASIOSTFloat32LSB = 19,
    ASIOSTFloat64LSB = 20,
    ASIOSTInt32LSB16 = 24,
    ASIOSTInt32LSB18 = 25,
    ASIOSTInt32LSB20 = 26,
    ASIOSTInt32LSB24 = 27,
    ASIOSTDSDInt8LSB1 = 32,
    ASIOSTDSDInt8MSB1 = 33,
    ASIOSTDSDInt8NER8 = 40,
};

// Driver to host, through ASIOCallbacks::asioMessage.
enum : ASIOInt32
{
    kAsioSelectorSupported = 1,
    kAsioEngineVersion = 2,
    kAsioResetRequest = 3,
    kAsioBufferSizeChange = 4,
    kAsioResyncRequest = 5,
    kAsioLatenciesChanged = 6,
    kAsioSupportsTimeInfo = 7,
    kAsioSupportsTimeCode = 8,
    kAsioOverload = 15,
};

// Host to driver, through IASIO::future.
enum : ASIOInt32
{
    kAsioEnableTimeCodeRead = 1,
    kAsioDisableTimeCodeRead = 2,
    kAsioSetInputMonitor = 3,
    kAsioTransport = 4,
    kAsioSetInputGain = 5,
    kAsioGetInputMeter = 6,
    kAsioSetOutputGain = 7,
    kAsioGetOutputMeter = 8,
    kAsioCanInputMonitor = 9,
    kAsioCanTimeInfo = 10,
    kAsioCanTimeCode = 11,
    kAsioCanTransport = 12,
    kAsioCanInputGain = 13,
    kAsioCanInputMeter = 14,
    kAsioCanOutputGain = 15,
    kAsioCanOutputMeter = 16,
    kAsioOptionalOne = 17,
    kAsioSetIoFormat = 0x23111961,
    kAsioGetIoFormat = 0x23111983,
    kAsioCanDoIoFormat = 0x23112004,
    kAsioCanReportOverload = 0x24042012,
    kAsioGetInternalBufferSamples = 0x25042012,
};

enum : ASIOIoFormatType
{
    kASIOFormatInvalid = -1,
    kASIOPCMFormat = 0,
    kASIODSDFormat = 1,
};

enum : std::uint32_t // ASIOTimeInfo::flags
{
    kSystemTimeValid = 1u << 0,
    kSamplePositionValid = 1u << 1,
    kSampleRateValid = 1u << 2,
    kSpeedValid = 1u << 3,
    kSampleRateChanged = 1u << 4,
    kClockSourceChanged = 1u << 5,
};

enum : std::uint32_t // ASIOTimeCode::flags
{
    kTcValid = 1u << 0,
    kTcRunning = 1u << 1,
    kTcReverse = 1u << 2,
    kTcOnspeed = 1u << 3,
    kTcStill = 1u << 4,
    kTcSpeedValid = 1u << 8,
};

#pragma pack(push, 4)

// 64-bit values are split in two, high half first.
struct ASIOSamples
{
    std::uint32_t hi;
    std::uint32_t lo;
};

struct ASIOTimeStamp // nanoseconds
{
    std::uint32_t hi;
    std::uint32_t lo;
};

struct ASIOClockSource
{
    ASIOInt32 index;
    ASIOInt32 associatedChannel;
    ASIOInt32 associatedGroup;
    ASIOBool  isCurrentSource;
    char      name[32];
};

struct ASIOChannelInfo
{
    ASIOInt32      channel; // set by the host
    ASIOBool       isInput; // set by the host
    ASIOBool       isActive;
    ASIOInt32      channelGroup;
    ASIOSampleType type;
    char           name[32];
};

struct ASIOBufferInfo
{
    ASIOBool  isInput;    // set by the host
    ASIOInt32 channelNum; // set by the host
    void *    buffers[2];
};

struct ASIOTimeInfo
{
    double         speed;
    ASIOTimeStamp  systemTime;
    ASIOSamples    samplePosition;
    ASIOSampleRate sampleRate;
    std::uint32_t  flags;
    char           reserved[12];
};

struct ASIOTimeCode
{
    double        speed;
    ASIOSamples   timeCodeSamples;
    std::uint32_t flags;
    char          future[64];
};

struct ASIOTime
{
    ASIOInt32    reserved[4];
    ASIOTimeInfo timeInfo;
    ASIOTimeCode timeCode;
};

struct ASIOCallbacks
{
    void (*bufferSwitch)(ASIOInt32 doubleBufferIndex, ASIOBool directProcess);
    void (*sampleRateDidChange)(ASIOSampleRate sampleRate);
    ASIOInt32 (*asioMessage)(ASIOInt32 selector, ASIOInt32 value, void * message, double * opt);
    ASIOTime * (*bufferSwitchTimeInfo)(ASIOTime * params, ASIOInt32 doubleBufferIndex, ASIOBool directProcess);
};

struct ASIOIoFormat
{
    ASIOIoFormatType FormatType;
    char             future[512 - sizeof(ASIOIoFormatType)];
};

struct ASIOInternalBufferInfo
{
    ASIOInt32 inputSamples;
    ASIOInt32 outputSamples;
};

#pragma pack(pop)

static_assert(sizeof(ASIOClockSource) == 48);
static_assert(sizeof(ASIOChannelInfo) == 52);
static_assert(offsetof(ASIOBufferInfo, buffers) == 8);
static_assert(sizeof(ASIOBufferInfo) == 8 + 2 * sizeof(void *));
static_assert(offsetof(ASIOTime, timeInfo) == 16);
static_assert(offsetof(ASIOTime, timeCode) == 64);
static_assert(sizeof(ASIOIoFormat) == 512);

// A COM-style interface. The driver's class ID doubles as its interface ID.
struct IASIO : public IUnknown
{
    virtual ASIOBool  init(void * sysRef) = 0;
    virtual void      getDriverName(char * name) = 0; // 32 bytes
    virtual ASIOInt32 getDriverVersion() = 0;
    virtual void      getErrorMessage(char * errorMessage) = 0; // 124 bytes
    virtual ASIOError start() = 0;
    virtual ASIOError stop() = 0;
    virtual ASIOError getChannels(ASIOInt32 * numInputChannels, ASIOInt32 * numOutputChannels) = 0;
    virtual ASIOError getLatencies(ASIOInt32 * inputLatency, ASIOInt32 * outputLatency) = 0;
    virtual ASIOError getBufferSize(ASIOInt32 * minSize, ASIOInt32 * maxSize, ASIOInt32 * preferredSize, ASIOInt32 * granularity) = 0;
    virtual ASIOError canSampleRate(ASIOSampleRate sampleRate) = 0;
    virtual ASIOError getSampleRate(ASIOSampleRate * sampleRate) = 0;
    virtual ASIOError setSampleRate(ASIOSampleRate sampleRate) = 0;
    virtual ASIOError getClockSources(ASIOClockSource * clocks, ASIOInt32 * numSources) = 0;
    virtual ASIOError setClockSource(ASIOInt32 index) = 0;
    virtual ASIOError getSamplePosition(ASIOSamples * samplePosition, ASIOTimeStamp * timeStamp) = 0;
    virtual ASIOError getChannelInfo(ASIOChannelInfo * info) = 0;
    virtual ASIOError createBuffers(ASIOBufferInfo * bufferInfos, ASIOInt32 numChannels, ASIOInt32 bufferSize, ASIOCallbacks * callbacks) = 0;
    virtual ASIOError disposeBuffers() = 0;
    virtual ASIOError controlPanel() = 0;
    virtual ASIOError future(ASIOInt32 selector, void * option) = 0;
    virtual ASIOError outputReady() = 0;
};
