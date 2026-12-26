// Copyright (c) Yamaha Corporation.
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    USBAsio.cpp

Abstract:

    TBD

Environment:

    TBD

--*/

#include "framework.h"
#include <new>
#include <devioctl.h>
#include <initguid.h> // Guid definition
#include <ks.h>
#include <ksmedia.h>
#include <timeapi.h>
#include <math.h>
#include <intsafe.h>
#include <process.h>
#include "ChannelName.h"
#include "USBAsio.h"
#include "USBDevice.h"
#include "print_.h"
#include "resource.h"

static constexpr double c_TwoRaisedTo32 = 4294967296.;
static constexpr double c_TwoRaisedTo32Reciprocal = 1. / c_TwoRaisedTo32;

#define ASIODRV_NAME            _T("Ka6Asio.dll")
#define CONTROLPANELPROGRAMNAME _T("Ka6Panel.exe")
#define DRIVER_NAME_8b          "Komplete Audio 6 (open driver)"
#define DRIVER_NAME             _T(DRIVER_NAME_8b)

static constexpr ULONG c_BytesPerSample = 4; // 24 bits in 32

static const TCHAR * c_ServiceName = _T("Ka6Audio");
static const TCHAR * c_ReferenceName = _T("RenderDevice");

extern HRESULT UnregisterAsioDriver(
    _In_ CLSID   clsId,
    _In_ LPCTSTR dllName,
    _In_ LPCTSTR regName
);

extern HRESULT RegisterAsioDriver(
    _In_ CLSID   clsId,
    _In_ LPCTSTR dllName,
    _In_ LPCTSTR regName,
    _In_ LPCTSTR asioDescriptor,
    _In_ LPCTSTR threadModel
);

static void getNanoSeconds(ASIOTimeStamp * timeStamp)
{
    double nanoSeconds = (double)((unsigned long)timeGetTime()) * 1000000.;
    timeStamp->hi = (unsigned long)(nanoSeconds / c_TwoRaisedTo32);
    timeStamp->lo = (unsigned long)(nanoSeconds - (timeStamp->hi * c_TwoRaisedTo32));
}

// {B7A1D6F2-2C95-4E38-A0D4-5F6E93C1B82D}
CLSID IID_ASIO_DRIVER = {0xb7a1d6f2, 0x2c95, 0x4e38, {0xa0, 0xd4, 0x5f, 0x6e, 0x93, 0xc1, 0xb8, 0x2d}};

CFactoryTemplate g_Templates[] = {
    {L"USB_ASIO", &IID_ASIO_DRIVER, CUSBAsio::CreateInstance}
};

int g_NumOfTemplates = sizeof(g_Templates) / sizeof(g_Templates[0]);

// ASIO buffer sizes double at 88.2 and 96 kHz.
static long BufferCoefficient(ULONG sampleRate)
{
    return (sampleRate > 50000) ? 2 : 1;
}

HRESULT RegisterAsioDriver()
{
    HRESULT result = RegisterAsioDriver(IID_ASIO_DRIVER, ASIODRV_NAME, DRIVER_NAME, DRIVER_NAME, TEXT("Apartment"));

    if (!SUCCEEDED(result))
    {
        TCHAR message[ERROR_MESSAGE_LENGTH] = {0};
        _stprintf_s(message, ERROR_MESSAGE_LENGTH, TEXT("Register Server failed ! (%d)"), result);
        MessageBox(nullptr, message, DRIVER_NAME, MB_OK);
    }

    return result;
}

HRESULT UnregisterAsioDriver()
{
    HRESULT result = UnregisterAsioDriver(IID_ASIO_DRIVER, ASIODRV_NAME, DRIVER_NAME);

    if (!SUCCEEDED(result))
    {
        TCHAR message[ERROR_MESSAGE_LENGTH] = {0};
        _stprintf_s(message, ERROR_MESSAGE_LENGTH, TEXT("Unregister Server failed ! (%d)"), result);
        MessageBox(nullptr, message, DRIVER_NAME, MB_OK);
    }

    return result;
}

_Use_decl_annotations_
CUnknown *
CUSBAsio::CreateInstance(
    LPUNKNOWN unknown,
    HRESULT * result
)
{
    return (CUnknown *)new (std::nothrow) CUSBAsio(unknown, result);
}

_Use_decl_annotations_
HRESULT STDMETHODCALLTYPE
CUSBAsio::NonDelegatingQueryInterface(
    REFIID  riid,
    void ** object
)
{
    if (riid == IID_ASIO_DRIVER)
    {
        return GetInterface(this, object);
    }
    return CUnknown::NonDelegatingQueryInterface(riid, object);
}

_Use_decl_annotations_
CUSBAsio::CUSBAsio(
    LPUNKNOWN unknown,
    HRESULT * result
)
    : CUnknown((TCHAR *)_T("CUSBAsio"), unknown, result)
{
#ifdef _DEBUG
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
#endif
    bool isSuccess = true;

    info_print_(_T("USB ASIO created.\n"));

    m_usbDeviceHandle = OpenUsbDevice((const LPGUID)&KSCATEGORY_AUDIO, c_ServiceName, c_ReferenceName);
    if (m_usbDeviceHandle == INVALID_HANDLE_VALUE)
    {
        SetErrorMessage(IDS_ERRMSG_CONSTRUCT);
        return;
    }

    const ULONG maxRetry = 6;
    for (ULONG retry = 0; retry < maxRetry; ++retry)
    {
        isSuccess = GetAsioOwnership(m_usbDeviceHandle);
        if (isSuccess)
        {
            break;
        }
        if (retry < maxRetry - 1)
        {
            Sleep(500);
        }
    }

    if (!isSuccess)
    {
        SetErrorMessage(IDS_ERRMSG_CONSTRUCT);
        CloseHandle(m_usbDeviceHandle);
        m_usbDeviceHandle = INVALID_HANDLE_VALUE;
        return;
    }

    isSuccess = GetPeriodFrames(m_usbDeviceHandle, &m_blockFrames);
    if (isSuccess != true)
    {
        m_blockFrames = UAC_DEFAULT_ASIO_BUFFER_SIZE;
    }

    isSuccess = ObtainDeviceParameter();
    if (!isSuccess)
    {
        return;
    }

    GetClockInfo(m_usbDeviceHandle, &m_clockInfo);

    m_stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);

    m_asioResetEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    m_terminateAsioResetEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);

    m_outputReadyBlockEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);

    auto beginThreadResult = _beginthreadex(nullptr, 0, AsioResetThread, this, 0, nullptr);
    if (beginThreadResult <= 0)
    {
        return;
    }
    m_asioResetThread = (HANDLE)beginThreadResult;
    SetThreadPriority(m_asioResetThread, THREAD_PRIORITY_ABOVE_NORMAL);
}

CUSBAsio::~CUSBAsio()
{
    DWORD result = 0;

    disposeBuffers();

    if (m_channelInfo != nullptr)
    {
        delete[] ((UCHAR *)m_channelInfo);
    }
    if (m_clockInfo != nullptr)
    {
        delete[] ((UCHAR *)m_clockInfo);
    }
    if (m_usbDeviceHandle != INVALID_HANDLE_VALUE)
    {
        ReleaseAsioOwnership(m_usbDeviceHandle);
        CloseHandle(m_usbDeviceHandle);
        m_usbDeviceHandle = INVALID_HANDLE_VALUE;
    }
    if (m_terminateAsioResetEvent != nullptr)
    {
        if (m_asioResetThread != nullptr)
        {
            DWORD timeout = (DWORD)(NOTIFICATION_TIMEOUT) * 2;
            SetEvent(m_terminateAsioResetEvent);
            result = WaitForSingleObject(m_asioResetThread, timeout);
            if (result == WAIT_OBJECT_0)
            {
                CloseHandle(m_asioResetThread);
            }
        }
        CloseHandle(m_terminateAsioResetEvent);
    }
    if (m_asioResetEvent != nullptr)
    {
        CloseHandle(m_asioResetEvent);
    }
    if (m_stopEvent != nullptr)
    {
        CloseHandle(m_stopEvent);
    }
    if (m_outputReadyBlockEvent != nullptr)
    {
        CloseHandle(m_outputReadyBlockEvent);
    }

    info_print_(_T("USB ASIO destructed.\n"));
}

_Use_decl_annotations_
void CUSBAsio::getDriverName(char * name)
{
    //
    // name uses multibyte character sets,
    // so strcpy_s is used.
    //
    strcpy_s(name, DRIVER_NAME_LENGTH, DRIVER_NAME_8b);
}

ASIOInt32 CUSBAsio::getDriverVersion()
{
    info_print_(_T("getDriverVersion\n"));
    return 0x00010000L;
}

_Use_decl_annotations_
void CUSBAsio::getErrorMessage(char * errorMessage)
{
    info_print_(_T("getErrorMessage\n"));

    // The buffer size for errorMessage is determined by the host DAW.
    //
    // To detect this issue, debug builds of this driver intentionally rely on
    // the runtime checks provided by strcpy_s(). Passing a size value that
    // exceeds the actual buffer size supplied by the DAW can trigger a buffer
    // overrun detection.
    //
    // If a buffer overrun is detected, a STATUS_STACK_BUFFER_OVERRUN exception
    // is raised, causing the application to terminate.
    //
    // To minimize the risk of this issue, use the smaller value of
    // ERROR_MESSAGE_LENGTH and the length of m_errorMessage when copying
    // the string.
    //
    // TCHAR is char -> direct copy
    strcpy_s(errorMessage, ERROR_MESSAGE_LENGTH, m_errorMessage);
}

_Use_decl_annotations_
ASIOBool CUSBAsio::init(void * /* sysRef */)
{
    info_print_(_T("init\n"));
    if (!IsReady())
    {
        return ASIOFalse;
    }
    return ASIOTrue;
}

ASIOError CUSBAsio::start()
{
    info_print_(_T("start\n"));
    if (!IsReady())
    {
        return ASE_NotPresent;
    }

    if (!m_isActive)
    {
        return ASE_NotPresent;
    }

    if (m_isStarted)
    {
        return ASE_OK;
    }

    if (m_callbacks)
    {
        m_samplePosition = 0;
        m_theSystemTime.lo = m_theSystemTime.hi = 0;
        m_toggle = 0;

        m_isStarted = true;

        if (!ThreadStart())
        {
            m_isStarted = false;
            return ASE_HWMalfunction;
        }

        return ASE_OK;
    }
    return ASE_NotPresent;
}

ASIOError CUSBAsio::stop()
{
    info_print_(_T("stop\n"));

    if (!IsReady())
    {
        return ASE_NotPresent;
    }

    if (!m_isStarted)
    {
        return ASE_OK;
    }
    m_isStarted = false;
    ThreadStop(); // de-activate 'hardware'
    StopAsioStream(m_usbDeviceHandle);

    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::getChannels(ASIOInt32 * numInputChannels, ASIOInt32 * numOutputChannels)
{
    info_print_(_T("getChannels\n"));
    if (numInputChannels == nullptr || numOutputChannels == nullptr)
    {
        return ASE_InvalidParameter;
    }
    if (!IsReady())
    {
        *numInputChannels = 0;
        *numOutputChannels = 0;
        return ASE_NotPresent;
    }
    {
        auto lockDevice = m_deviceInfoCS.lock();
        *numInputChannels = m_inAvailableChannels;
        *numOutputChannels = m_outAvailableChannels;
    }
    info_print_(_T("Channels: IN %d, OUT %d.\n"), *numInputChannels, *numOutputChannels);
    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::getLatencies(ASIOInt32 * inputLatency, ASIOInt32 * outputLatency)
{
    info_print_(_T("getLatencies\n"));

    if (inputLatency == nullptr || outputLatency == nullptr)
    {
        return ASE_InvalidParameter;
    }

    *inputLatency = 0;
    *outputLatency = 0;

    if (!IsReady())
    {
        return ASE_NotPresent;
    }

    if (!GetLatency())
    {
        return ASE_NotPresent;
    }

    *inputLatency = m_inputLatency;
    *outputLatency = m_outputLatency;

    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::getBufferSize(ASIOInt32 * minSize, ASIOInt32 * maxSize, ASIOInt32 * preferredSize, ASIOInt32 * granularity)
{
    info_print_(_T("getBufferSize\n"));

    if (minSize == nullptr || maxSize == nullptr || preferredSize == nullptr || granularity == nullptr)
    {
        return ASE_InvalidParameter;
    }

    *minSize = 0;
    *maxSize = 0;
    *preferredSize = 0;
    *granularity = 0;

    if (!IsReady())
    {
        return ASE_NotPresent;
    }
    *minSize = *maxSize = *preferredSize = m_blockFrames; // allow this size only
    *granularity = 0;
    // No error is returned even if the hardware is unusable.
    // Some DAWs will crash if 0 is returned, so the initial value of m_blockFrames is 1024.
    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::canSampleRate(ASIOSampleRate sampleRate)
{
    info_print_(_T("canSampleRate\n"));
    if (!IsReady())
    {
        return ASE_NotPresent;
    }
    info_print_(_T("requested %lf Hz\n"), sampleRate);

    // The KA6 has these four and no others.
    if (sampleRate == 44100. || sampleRate == 48000. || sampleRate == 88200. || sampleRate == 96000.)
    {
        return ASE_OK;
    }
    info_print_(_T("This device does not work at requested sample rate.\n"));
    return ASE_NoClock;
}

_Use_decl_annotations_
ASIOError CUSBAsio::getSampleRate(ASIOSampleRate * sampleRate)
{
    info_print_(_T("getSampleRate\n"));

    if (sampleRate == nullptr)
    {
        return ASE_InvalidParameter;
    }

    *sampleRate = {};

    if (!IsReady())
    {
        return ASE_NotPresent;
    }
    // Do not return 0 because some DAWs will crash due to division by 0.
    // (The initial value of m_sampleRate is 44100)
    {
        auto lockDevice = m_deviceInfoCS.lock();
        *sampleRate = m_sampleRate;
    }
    // info_print_(_T("getSampleRate\n"));
    // info_print_(_T("current %lf Hz, device current %u Hz\n"),this->m_sampleRate,m_audioProperty.SampleRate);
    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::setSampleRate(ASIOSampleRate sampleRate)
{
    if (!IsReady())
    {
        return ASE_NotPresent;
    }
    info_print_(_T("setSampleRate\n"));
    info_print_(_T("current %lf Hz, device current %u Hz, request %lf Hz\n"), this->m_sampleRate, m_audioProperty.SampleRate, sampleRate);
    if (canSampleRate(sampleRate) != ASE_OK)
    {
        return ASE_NoClock;
    }
    {
        auto lockClient = m_clientInfoCS.lock();
        auto lockDevice = m_deviceInfoCS.lock();

        if (sampleRate != this->m_sampleRate)
        {
            if (!ChangeSampleRate(m_usbDeviceHandle, (ULONG)sampleRate))
            {
                // The rate is refused while an external clock is in use and has a different one.
                return ASE_NoClock;
            }
            this->m_sampleRate = sampleRate;

            if (!RequestClockInfoChange())
            {
                return ASE_NotPresent;
            }
        }
    }
    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::getClockSources(ASIOClockSource * clocks, ASIOInt32 * numSources)
{
    info_print_(_T("getClockSources\n"));

    if ((clocks == nullptr) || (numSources == nullptr))
    {
        return ASE_InvalidParameter;
    }

    const long numOfAllocatedArrayMembers = *numSources;
    if (numOfAllocatedArrayMembers <= 0)
    {
        *numSources = 0;
        return ASE_InvalidParameter;
    }
    *clocks = {};

    if (!IsReady())
    {
        *numSources = 0;
        return ASE_NotPresent;
    }
    if (numOfAllocatedArrayMembers < (long)m_audioProperty.ClockSources)
    {
        info_print_(_T("too small buffers. *NumSources %d, m_audioProperty.ClockSources %d.\n"), *numSources, m_audioProperty.ClockSources);
        // return ASE_InvalidParameter;
    }

    {
        auto lockDevice = m_deviceInfoCS.lock();

        // Read it again: the driver goes back to the internal clock by itself when the external one is lost.
        PUAC_GET_CLOCK_INFO_CONTEXT currentClockInfo = nullptr;
        if (GetClockInfo(m_usbDeviceHandle, &currentClockInfo))
        {
            delete[] ((UCHAR *)m_clockInfo);
            m_clockInfo = currentClockInfo;
        }
        if (m_clockInfo == nullptr)
        {
            *numSources = 0;
            return ASE_HWMalfunction;
        }
        UAC_GET_CLOCK_INFO_CONTEXT * clockInfo = m_clockInfo;

        long numDeviceClocks = clockInfo->NumClockSource;
        if (numOfAllocatedArrayMembers < (long)clockInfo->NumClockSource)
        {
            numDeviceClocks = numOfAllocatedArrayMembers;
        }

        for (long i = 0; i < numDeviceClocks; ++i)
        {
            clocks[i].index = i;
            clocks[i].associatedChannel = -1;
            clocks[i].associatedGroup = -1;
            clocks[i].isCurrentSource = clockInfo->ClockSource[i].IsCurrentSource ? ASIOTrue : ASIOFalse;

            static_assert(sizeof(((ASIOClockSource *)0)->name) == CLOCK_SOURCE_NAME_LENGTH, "ASIOClockSource::name size mismatch");
            static_assert(CLOCK_SOURCE_NAME_LENGTH == UAC_MAX_CLOCK_SOURCE_NAME_LENGTH, "CLOCK_SOURCE_NAME_LENGTH and UAC_MAX_CLOCK_SOURCE_NAME_LENGTH must be identical");
            //
            // ASIOClockSource::name uses multibyte character sets. Device-provided
            // names can exceed the fixed ASIO buffer, so truncate them safely.
            //
            _snprintf_s(clocks[i].name, CLOCK_SOURCE_NAME_LENGTH, _TRUNCATE, "%S", clockInfo->ClockSource[i].Name);
        }
        *numSources = numDeviceClocks;
    }
    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::setClockSource(ASIOInt32 index)
{
    info_print_(_T("setClockSource\n"));
    BOOL result = FALSE;
    if (!IsReady())
    {
        return ASE_NotPresent;
    }
    {
        auto lockClient = m_clientInfoCS.lock();
        auto lockDevice = m_deviceInfoCS.lock();
        if ((index >= 0) && (index < (long)m_audioProperty.ClockSources))
        {
            if (SetClockSource(m_usbDeviceHandle, index))
            {
                if (m_clockInfo != nullptr)
                {
                    delete[] ((UCHAR *)m_clockInfo);
                    m_clockInfo = nullptr;
                }
                GetClockInfo(m_usbDeviceHandle, &m_clockInfo);
                result = RequestClockInfoChange();
                if (!result)
                {
                    return ASE_NotPresent;
                }
                return ASE_OK;
            }
        }
    }
    return ASE_InvalidMode;
}

_Use_decl_annotations_
ASIOError CUSBAsio::getSamplePosition(ASIOSamples * samplePosition, ASIOTimeStamp * timeStamp)
{
    // info_print_(_T("getSamplePosition\n"));

    if (samplePosition == nullptr || timeStamp == nullptr)
    {
        return ASE_InvalidParameter;
    }

    *samplePosition = {};
    *timeStamp = {};

    if (!IsReady())
    {
        return ASE_NotPresent;
    }
    timeStamp->lo = m_theSystemTime.lo;
    timeStamp->hi = m_theSystemTime.hi;
    if (m_samplePosition >= c_TwoRaisedTo32)
    {
        samplePosition->hi = (unsigned long)(m_samplePosition * c_TwoRaisedTo32Reciprocal);
        samplePosition->lo = (unsigned long)(m_samplePosition - (samplePosition->hi * c_TwoRaisedTo32));
    }
    else
    {
        samplePosition->hi = 0;
        samplePosition->lo = (unsigned long)m_samplePosition;
    }
    // info_print_(_T("getSamplePosition SamplePosition %u, TimeStamp %u\n"), samplePosition->lo, timeStamp->lo);
    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::getChannelInfo(ASIOChannelInfo * info)
{
    info_print_(_T("getChannelInfo\n"));

    if (info == nullptr)
    {
        return ASE_InvalidParameter;
    }

    if (!IsReady())
    {
        return ASE_NotPresent;
    }
    {
        auto lockDevice = m_deviceInfoCS.lock();
        if (info->channel < 0 || (info->isInput ? (ULONG)info->channel >= m_inAvailableChannels : (ULONG)info->channel >= m_outAvailableChannels))
        {
            return ASE_InvalidParameter;
        }
        info->type = toInt(m_audioProperty.SampleType);
        info->channelGroup = 0;
        info->isActive = ASIOFalse;
        ULONG i;
        if (info->isInput)
        {
            for (i = 0; i < m_activeInputs; i++)
            {
                if (m_inMap[i] == info->channel)
                {
                    info->isActive = ASIOTrue;
                    break;
                }
            }
        }
        else
        {
            for (i = 0; i < m_activeOutputs; i++)
            {
                if (m_outMap[i] == info->channel)
                {
                    info->isActive = ASIOTrue;
                    break;
                }
            }
        }
        static_assert(sizeof(((ASIOChannelInfo *)0)->name) == CHANNEL_INFO_NAME_LENGTH, "ASIOChannelInfo::name size mismatch");
        static_assert(CHANNEL_INFO_NAME_LENGTH == UAC_MAX_CHANNEL_NAME_LENGTH, "CHANNEL_INFO_NAME_LENGTH and UAC_MAX_CHANNEL_NAME_LENGTH must be identical");
        CopyAsioChannelName(
            m_channelInfo->Channel,
            m_channelInfo->NumChannels,
            info->channel,
            info->isInput != ASIOFalse,
            info->name
        );
    }
    info_print_(_T("getChannelInfo(): channel %d, isInput %d, isActive %d, channelGroup %d, type %d, name %s\n"), info->channel, info->isInput, info->isActive, info->channelGroup, info->type, info->name);

    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::createBuffers(ASIOBufferInfo * bufferInfos, ASIOInt32 numChannels, ASIOInt32 bufferSize, ASIOCallbacks * callbacks)
{
    info_print_(_T("createBuffers\n"));
    ASIOBufferInfo * info = bufferInfos;
    long             i;
    BOOL             result = FALSE;

    if (!IsReady())
    {
        info_print_(_T("createBuffers : device not ready.\n"));
        return ASE_NotPresent;
    }
    if ((bufferInfos == nullptr) || (callbacks == nullptr) || (numChannels <= 0))
    {
        return ASE_InvalidParameter;
    }

    if ((ULONG)m_sampleRate != m_audioProperty.SampleRate)
    {
        info_print_(_T("createBuffers : wrong rate, requested %lf, current %u.\n"), m_sampleRate, m_audioProperty.SampleRate);
        return ASE_InvalidMode;
    }

    ASIOError error = ASE_OK;
    bool      callDisposeBuffers = false;
    auto      createBuffersScope = wil::scope_exit([&]() {
        if (error != ASE_OK)
        {
            if (callDisposeBuffers)
            {
                disposeBuffers();
            }
            {
                auto lockClient = m_clientInfoCS.lock();

                m_isActive = false;
                m_activeInputs = 0;
                m_activeOutputs = 0;
                for (long channel = 0; channel < NUMOFINPUTS; channel++)
                {
                    m_inMap[channel] = 0;
                }
                for (long channel = 0; channel < NUMOFOUTPUTS; channel++)
                {
                    m_outMap[channel] = 0;
                }
            }
        }
    });

    {
        auto lockClient = m_clientInfoCS.lock();

        if (m_isActive)
        {
            // The caller's buffer pointers would stay unset. The buffers in use are left alone.
            info_print_(_T("createBuffers : already initialized.\n"));
            return ASE_InvalidMode;
        }

        m_isActive = true;

        {
            auto lockDevice = m_deviceInfoCS.lock();

            result = StopAsioStream(m_usbDeviceHandle);

            result = UnsetAsioBuffer(m_usbDeviceHandle);

            m_activeInputs = 0;
            m_activeOutputs = 0;
            ULONGLONG recChannelsMap = {0};
            ULONGLONG playChannelsMap = {0};

            for (i = 0; i < numChannels; ++i, ++info)
            {
                if (info->isInput)
                {
                    if (info->channelNum < 0)
                    {
                        info_print_(_T("createBuffers : invalid parameter.\n"));
                        error = ASE_InvalidParameter;
                        return error;
                    }
                    if ((ULONG)info->channelNum >= m_inAvailableChannels)
                    {
                        info_print_(_T("createBuffers : over channel.\n"));
                        error = ASE_InvalidMode;
                        return error;
                    }
                    if (((recChannelsMap & (1ULL << info->channelNum)) != 0) || (m_activeInputs >= m_inAvailableChannels))
                    {
                        info_print_(_T("createBuffers : duplicate or over channel.\n"));
                        error = ASE_InvalidMode;
                        return error;
                    }
                    m_inMap[m_activeInputs] = info->channelNum;
                    ++m_activeInputs;
                    recChannelsMap |= 1ULL << info->channelNum;
                }
                else
                {
                    if (info->channelNum < 0)
                    {
                        info_print_(_T("createBuffers : invalid parameter.\n"));
                        error = ASE_InvalidParameter;
                        return error;
                    }
                    if ((ULONG)info->channelNum >= m_outAvailableChannels)
                    {
                        info_print_(_T("createBuffers : over channel.\n"));
                        error = ASE_InvalidMode;
                        return error;
                    }
                    if (((playChannelsMap & (1ULL << info->channelNum)) != 0) || (m_activeOutputs >= m_outAvailableChannels))
                    {
                        info_print_(_T("createBuffers : duplicate or over channel.\n"));
                        error = ASE_InvalidMode;
                        return error;
                    }
                    m_outMap[m_activeOutputs] = info->channelNum;
                    ++m_activeOutputs;
                    playChannelsMap |= 1ULL << info->channelNum;
                }
            }

            if (bufferSize != m_blockFrames)
            {
                info_print_(_T("createBuffers : requested buffer size %u differs from preferred %u.\n"), bufferSize, m_blockFrames);
                //
                // Return an error if the specified ASIO buffer size differs from the kernel driver setting, to support applications that cannot handle kAsioResetRequest immediately after ASIOCreateBuffers().
                //
                error = ASE_InvalidMode;
                return error;
            }

            ULONG blockFrames = 0, bufferSizeBytes = 0, playDataSize = 0, recDataSize = 0;
            ULONG playSize = 0, recSize = 0, playAllocSize = 0;

            // bufferSizeBytes = m_blockFrames * c_BytesPerSample;
            // playSize = sizeof(UAC_ASIO_PLAY_BUFFER_HEADER) + m_outAvailableChannels * bufferSizeBytes * 2;
            // recSize = sizeof(UAC_ASIO_REC_BUFFER_HEADER) + m_inAvailableChannels * bufferSizeBytes * 2;
            // playAllocSize = sizeof(KSPROPERTY) + playSize;
            // playDataSize = m_outAvailableChannels * bufferSizeBytes * 2;
            if (m_blockFrames <= 0 ||
                FAILED(LongToULong(m_blockFrames, &blockFrames)) ||
                FAILED(ULongMult(blockFrames, c_BytesPerSample, &bufferSizeBytes)) ||
                FAILED(ULongMult(m_outAvailableChannels, bufferSizeBytes, &playDataSize)) ||
                FAILED(ULongMult(playDataSize, 2, &playDataSize)) ||
                FAILED(ULongAdd(sizeof(UAC_ASIO_PLAY_BUFFER_HEADER), playDataSize, &playSize)) ||
                FAILED(ULongAdd(sizeof(KSPROPERTY), playSize, &playAllocSize)) ||
                FAILED(ULongMult(m_inAvailableChannels, bufferSizeBytes, &recDataSize)) ||
                FAILED(ULongMult(recDataSize, 2, &recDataSize)) ||
                FAILED(ULongAdd(sizeof(UAC_ASIO_REC_BUFFER_HEADER), recDataSize, &recSize)))
            {
                info_print_(_T("createBuffers : buffer size overflow.\n"));
                error = ASE_InvalidMode;
                return error;
            }

            m_driverPlayBufferWithKsProperty = new (std::nothrow) UCHAR[playAllocSize];
            m_driverPlayBuffer = (m_driverPlayBufferWithKsProperty != nullptr) ? &(m_driverPlayBufferWithKsProperty[sizeof(KSPROPERTY)]) : nullptr;
            {
                auto lockRecBuffer = m_recBufferCS.lock();
                callDisposeBuffers = true;
                m_driverRecBuffer = new (std::nothrow) UCHAR[recSize];
                if (m_driverPlayBuffer == nullptr || m_driverRecBuffer == nullptr)
                {
                    info_print_(_T("createBuffers : insufficient resources.\n"));
                    error = ASE_NoMemory;
                    return error;
                }

                info_print_(_T("play buffer at %p, %u bytes, rec buffer at %p, %u bytes, period %d samples.\n"), m_driverPlayBuffer, playSize, m_driverRecBuffer, recSize, m_blockFrames);

                ZeroMemory((void *)m_driverPlayBuffer, playSize);
                ZeroMemory((void *)m_driverRecBuffer, recSize);

                m_playReadyPosition = 0LL;

                m_activeInputs = 0;
                m_activeOutputs = 0;
                info = bufferInfos;
                for (i = 0; i < numChannels; i++, info++)
                {
                    if (info->isInput)
                    {
                        volatile UCHAR * buffer = m_driverRecBuffer + sizeof(UAC_ASIO_REC_BUFFER_HEADER) + bufferSizeBytes * 2 * info->channelNum;
                        info->buffers[0] = (void *)buffer;
                        info->buffers[1] = (void *)(buffer + bufferSizeBytes);
                        m_inMap[m_activeInputs] = info->channelNum;
                        ++m_activeInputs;
                    }
                    else // output
                    {
                        UCHAR * buffer = m_driverPlayBuffer + sizeof(UAC_ASIO_PLAY_BUFFER_HEADER) + bufferSizeBytes * 2 * info->channelNum;
                        info->buffers[0] = (void *)buffer;
                        info->buffers[1] = (void *)(buffer + bufferSizeBytes);
                        m_outMap[m_activeOutputs] = info->channelNum;
                        ++m_activeOutputs;
                    }
                }

                m_notificationEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
                if (m_notificationEvent == nullptr)
                {
                    info_print_(_T("createBuffers : insufficient resources.\n"));
                    error = ASE_NoMemory;
                    return error;
                }

                m_outputReadyEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
                if (m_outputReadyEvent == nullptr)
                {
                    info_print_(_T("createBuffers : insufficient resources.\n"));
                    error = ASE_NoMemory;
                    return error;
                }

                m_deviceReadyEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
                if (m_deviceReadyEvent == nullptr)
                {
                    info_print_(_T("createBuffers : insufficient resources.\n"));
                    error = ASE_NoMemory;
                    return error;
                }

                UAC_ASIO_PLAY_BUFFER_HEADER *         playHdr = (UAC_ASIO_PLAY_BUFFER_HEADER *)m_driverPlayBuffer;
                volatile UAC_ASIO_REC_BUFFER_HEADER * recHdr = (volatile UAC_ASIO_REC_BUFFER_HEADER *)m_driverRecBuffer;

                playHdr->AsioDriverVersion = UAC_ASIO_DRIVER_VERSION;
                playHdr->HeaderLength = sizeof(UAC_ASIO_PLAY_BUFFER_HEADER);
                playHdr->PeriodSamples = m_blockFrames;
                playHdr->PlayChannels = m_outAvailableChannels; // m_activeOutputs;
                playHdr->RecChannels = m_inAvailableChannels;   // m_activeInputs;
                playHdr->PlayChannelsMap = playChannelsMap;
                playHdr->RecChannelsMap = recChannelsMap;
                recHdr->HeaderLength = sizeof(UAC_ASIO_REC_BUFFER_HEADER);
                playHdr->NotificationEvent.p64 = m_notificationEvent;
                playHdr->OutputReadyEvent.p64 = m_outputReadyEvent;
                playHdr->DeviceReadyEvent.p64 = m_deviceReadyEvent;
                playHdr->Training = 0;
                result = SetAsioBuffer(m_usbDeviceHandle, m_driverPlayBufferWithKsProperty, sizeof(KSPROPERTY) + playSize, (UCHAR *)m_driverRecBuffer, recSize);

                if (!result)
                {
                    DWORD lastError = GetLastError();
                    if (lastError == ERROR_REVISION_MISMATCH)
                    {
                        SetErrorMessage(IDS_ERRMSG_VERSION_MISMATCH);
                        info_print_(_T("createBuffers : driver version mismatch.\n"));
                    }
                    else
                    {
                        info_print_(_T("createBuffers : physical driver reports error.\n"));
                    }
                    error = ASE_NotPresent;

                    return error;
                }

                this->m_callbacks = callbacks;
                if (callbacks->asioMessage(kAsioSupportsTimeInfo, 0, 0, 0))
                {
                    info_print_(_T("time info mode.\n"));
                    m_isTimeInfoMode = true;
                    m_asioTime.timeInfo.speed = 1.;
                    m_asioTime.timeInfo.systemTime.hi = m_asioTime.timeInfo.systemTime.lo = 0;
                    m_asioTime.timeInfo.samplePosition.hi = m_asioTime.timeInfo.samplePosition.lo = 0;
                    m_asioTime.timeInfo.sampleRate = m_sampleRate;
                    m_asioTime.timeInfo.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid;
                    m_asioTime.timeCode.flags = 0;
                }
                else
                {
                    info_print_(_T("NOT time info mode.\n"));
                    m_isTimeInfoMode = false;
                }
                for (i = 0; i < numChannels; i++)
                {
                    info_print_(_T("buffer %2u: isInput %d, channelNum %d, buffer0 %p, buffer1 %p.\n"), i, bufferInfos[i].isInput, bufferInfos[i].channelNum, bufferInfos[i].buffers[0], bufferInfos[i].buffers[1]);
                }
            }
        }
    }
    info_print_(_T("createBuffers : completed.\n"));
    error = ASE_OK;
    return error;
}

ASIOError CUSBAsio::disposeBuffers()
{
    info_print_(_T("disposeBuffers\n"));
    BOOL result;

    if (!IsReady())
    {
        info_print_(_T("disposeBuffers : device not ready.\n"));
        return ASE_NotPresent;
    }

    {
        auto lockClient = m_clientInfoCS.lock();

        if (!m_isActive)
        {
            return ASE_InvalidMode;
        }
        m_isActive = false;

        {
            auto lockDevice = m_deviceInfoCS.lock();

            stop(); // first, because the worker thread uses the callbacks
            m_callbacks = nullptr;
            result = UnsetAsioBuffer(m_usbDeviceHandle);
            if (m_isWorkerLeftBehind)
            {
                // It may still be inside the application's callback, using these. Losing a few kilobytes beats crashing the application.
                m_driverPlayBufferWithKsProperty = nullptr;
                m_driverPlayBuffer = nullptr;
                {
                    auto lockRecBuffer = m_recBufferCS.lock();
                    m_driverRecBuffer = nullptr;
                }
                m_isWorkerLeftBehind = false;
            }
            m_activeInputs = 0;
            m_activeOutputs = 0;
            if (m_driverPlayBufferWithKsProperty != nullptr)
            {
                delete[] m_driverPlayBufferWithKsProperty;
                m_driverPlayBufferWithKsProperty = nullptr;
                m_driverPlayBuffer = nullptr;
            }
            {
                auto lockRecBuffer = m_recBufferCS.lock();
                if (m_driverRecBuffer != nullptr)
                {
                    delete[] m_driverRecBuffer;
                    m_driverRecBuffer = nullptr;
                }
            }
            if (m_deviceReadyEvent != nullptr)
            {
                result = CloseHandle(m_deviceReadyEvent);
                m_deviceReadyEvent = nullptr;
            }
            if (m_outputReadyEvent != nullptr)
            {
                result = CloseHandle(m_outputReadyEvent);
                m_outputReadyEvent = nullptr;
            }
            if (m_notificationEvent != nullptr)
            {
                result = CloseHandle(m_notificationEvent);
                m_notificationEvent = nullptr;
            }
        }
    }
    return ASE_OK;
}

ASIOError CUSBAsio::controlPanel()
{
    info_print_(_T("controlPanel\n"));

    ExecuteControlPanel();
    return ASE_OK;
}

_Use_decl_annotations_
ASIOError CUSBAsio::future(ASIOInt32 selector, void * option) // !!! check properties
{
    switch (selector)
    {
    case kAsioCanTimeInfo:
        return ASE_SUCCESS;
    case kAsioCanReportOverload:
        m_isSupportDropoutDetection = true;
        return ASE_SUCCESS;
    // The KA6 only has PCM.
    case kAsioSetIoFormat:
    case kAsioCanDoIoFormat:
        return ((option != nullptr) && (((ASIOIoFormat *)option)->FormatType == kASIOPCMFormat)) ? ASE_SUCCESS : ASE_NotPresent;
    case kAsioGetIoFormat:
        if (option == nullptr)
        {
            return ASE_NotPresent;
        }
        ((ASIOIoFormat *)option)->FormatType = kASIOPCMFormat;
        return ASE_SUCCESS;
    case kAsioEnableTimeCodeRead:
    case kAsioDisableTimeCodeRead:
    case kAsioSetInputMonitor:
    case kAsioTransport:
    case kAsioSetInputGain:
    case kAsioGetInputMeter:
    case kAsioSetOutputGain:
    case kAsioGetOutputMeter:
    case kAsioCanInputMonitor:
    case kAsioCanTimeCode:
    case kAsioCanTransport:
    case kAsioCanInputGain:
    case kAsioCanInputMeter:
    case kAsioCanOutputGain:
    case kAsioCanOutputMeter:
    case kAsioOptionalOne:
        return ASE_NotPresent;
    case kAsioGetInternalBufferSamples: {
        if (option == nullptr)
        {
            return ASE_InvalidParameter;
        }
        ASIOInternalBufferInfo * internalBufferInfo = (ASIOInternalBufferInfo *)option;
        internalBufferInfo->inputSamples = m_audioProperty.InputDriverBuffer;
        internalBufferInfo->outputSamples = m_audioProperty.OutputDriverBuffer;
        info_print_(_T("kAsioGetInternalBufferSamples request. in %u samples, out %u samples.\n"), internalBufferInfo->inputSamples, internalBufferInfo->outputSamples);
        return ASE_SUCCESS;
    }
    }
    return ASE_InvalidParameter;
}

//--------------------------------------------------------------------------------------------------------
// private methods
//--------------------------------------------------------------------------------------------------------
void CUSBAsio::BufferSwitch()
{
    if (m_isStarted && m_callbacks)
    {
        getNanoSeconds(&m_theSystemTime); // latch system time
        m_samplePosition += m_blockFrames;
        if (m_isTimeInfoMode)
        {
            BufferSwitchX();
        }
        else
        {
            m_callbacks->bufferSwitch(m_toggle, ASIOTrue);
        }
        m_toggle = m_toggle ? 0 : 1;
    }
}

void CUSBAsio::BufferSwitchX()
{
    getSamplePosition(&m_asioTime.timeInfo.samplePosition, &m_asioTime.timeInfo.systemTime);
    m_callbacks->bufferSwitchTimeInfo(&m_asioTime, m_toggle, ASIOTrue);
    m_asioTime.timeInfo.flags &= ~(kSampleRateChanged | kClockSourceChanged);
}

ASIOError CUSBAsio::outputReady()
{
    if (!m_isActive)
    {
        return ASE_OK;
    }
    auto                                  lockRecBuffer = m_recBufferCS.lock();
    volatile UAC_ASIO_REC_BUFFER_HEADER * recHdr = (volatile UAC_ASIO_REC_BUFFER_HEADER *)m_driverRecBuffer;
    if (recHdr != nullptr)
    {
        InterlockedOr((LONG *)&recHdr->OutputReady, toInt(UserThreadStatuses::OutputReady));
        recHdr->PlayReadyPosition = m_playReadyPosition;
    }
    SetEvent(m_outputReadyEvent);
    SetEvent(m_outputReadyBlockEvent);
    InterlockedOr(&m_outputReadyBlock, 1);
    return ASE_OK;
}

// The constructor leaves these unset if the KA6 could not be opened.
bool CUSBAsio::IsReady() const
{
    return m_usbDeviceHandle != INVALID_HANDLE_VALUE && m_inputLatency != 0 && m_outputLatency != 0;
}

_Use_decl_annotations_
void CUSBAsio::SetErrorMessage(UINT id)
{
    LoadString(GetModuleHandle(ASIODRV_NAME), id, m_errorMessage, ERROR_MESSAGE_LENGTH);
}

// Always returns false, for the caller to pass on.
_Use_decl_annotations_
bool CUSBAsio::GiveUpDevice(UINT id)
{
    SetErrorMessage(id);
    ReleaseAsioOwnership(m_usbDeviceHandle);
    CloseHandle(m_usbDeviceHandle);
    m_usbDeviceHandle = INVALID_HANDLE_VALUE;
    return false;
}

//---------------------------------------------------------------------------------------------
bool CUSBAsio::GetLatency()
{
    info_print_(_T("CUSBAsio::GetLatency\n"));

    if (m_activeInputs != 0 || m_activeOutputs != 0)
    {
        return true;
    }

    if (!GetDriverLatency(m_usbDeviceHandle, &m_inputLatency, &m_outputLatency))
    {
        return false;
    }

    //
    // m_blockFrames is already adjusted using sample rate-dependent coefficients.
    //
    m_inputLatency += m_blockFrames;
    m_outputLatency += m_blockFrames;

    info_print_(_T("latency is in:%d, out:%d samples.\n"), m_inputLatency, m_outputLatency);

    return true;
}

bool CUSBAsio::ExecuteControlPanel()
{
    TCHAR path[MAX_PATH] = {0};
    TCHAR drive[_MAX_DRIVE] = {0};
    TCHAR dir[_MAX_DIR] = {0};

    GetModuleFileNameEx(GetCurrentProcess(), GetModuleHandle(ASIODRV_NAME), path, MAX_PATH);
    _tsplitpath_s(path, drive, _MAX_DRIVE, dir, _MAX_DIR, nullptr, 0, nullptr, 0);
    _stprintf_s(path, MAX_PATH, TEXT("%s%s%s"), drive, dir, CONTROLPANELPROGRAMNAME);

    STARTUPINFO startupInfo;
    ZeroMemory(&startupInfo, sizeof(STARTUPINFO));
    startupInfo.cb = sizeof(STARTUPINFO);

    PROCESS_INFORMATION processInfo{};

    const BOOL isStarted = CreateProcess(
        path,
        nullptr,
        nullptr,
        nullptr,
        FALSE,
        NORMAL_PRIORITY_CLASS,
        nullptr,
        nullptr,
        &startupInfo,
        &processInfo
    );
    if (!isStarted)
    {
        info_print_(_T("could not start %s, error %u\n"), path, GetLastError());
        return false;
    }

    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    return true;
}

bool CUSBAsio::ObtainDeviceParameter()
{
    bool isLatencyObtained = true;
    BOOL result = TRUE;

    auto lockDevice = m_deviceInfoCS.lock();

    ULONG maxRetry = 6;
    for (ULONG retry = 0; retry < maxRetry; ++retry)
    {
        if (m_channelInfo != nullptr)
        {
            delete[] ((UCHAR *)m_channelInfo);
            m_channelInfo = nullptr;
        }
        m_inputLatency = 0;
        m_outputLatency = 0;

        m_blockFrames /= BufferCoefficient(m_audioProperty.SampleRate);

        result = GetAudioProperty(m_usbDeviceHandle, &m_audioProperty);
        if (!result || !m_audioProperty.IsAccessible)
        {
            info_print_(_T("failed to obtain device property\n"));
            return GiveUpDevice(IDS_ERRMSG_CONSTRUCT);
        }
        if ((m_audioProperty.InputAsioChannels < 1) && (m_audioProperty.OutputAsioChannels < 1))
        {
            return GiveUpDevice(IDS_ERRMSG_CONSTRUCT);
        }
        UCHAR * channelInfoBuffer = nullptr;
        result = GetChannelInfo(m_usbDeviceHandle, (PUAC_GET_CHANNEL_INFO_CONTEXT *)&channelInfoBuffer);
        if (result)
        {
            m_channelInfo = (PUAC_GET_CHANNEL_INFO_CONTEXT)channelInfoBuffer;
        }
        else
        {
            return GiveUpDevice(IDS_ERRMSG_CONSTRUCT);
        }

        m_blockFrames *= BufferCoefficient(m_audioProperty.SampleRate);

        m_inAvailableChannels = m_audioProperty.InputAsioChannels;
        m_outAvailableChannels = m_audioProperty.OutputAsioChannels;
        m_sampleRate = (double)m_audioProperty.SampleRate;

        isLatencyObtained = GetLatency();
        if (isLatencyObtained)
        {
            break;
        }
        if (retry < maxRetry - 1)
        {
            Sleep(500);
            continue;
        }
    }
    if (!isLatencyObtained)
    {
        return GiveUpDevice(IDS_ERRMSG_LATENCY);
    }
    if (m_inAvailableChannels > NUMOFINPUTS)
    {
        m_inAvailableChannels = NUMOFINPUTS;
    }
    if (m_outAvailableChannels > NUMOFOUTPUTS)
    {
        m_outAvailableChannels = NUMOFOUTPUTS;
    }
    return true;
}

bool CUSBAsio::RequestClockInfoChange()
{
    info_print_(_T("RequestClockInfoChange\n"));

    auto lockClient = m_clientInfoCS.lock();
    if (m_isActive)
    {
        auto lockRecBuffer = m_recBufferCS.lock();
        // Issues a callback when a buffer is allocated but stopped.
        volatile UAC_ASIO_REC_BUFFER_HEADER * recHdr = (volatile UAC_ASIO_REC_BUFFER_HEADER *)m_driverRecBuffer;
        if (recHdr != nullptr && (recHdr->DeviceStatus & toInt(DeviceStatuses::SampleRateChanged)) != 0 && recHdr->CurrentSampleRate != 0)
        {
            m_requireSampleRateChange = true;
            m_nextSampleRate = (ASIOSampleRate)(recHdr->CurrentSampleRate);
            SetEvent(m_asioResetEvent);
            InterlockedAnd((volatile LONG *)&recHdr->DeviceStatus, ~toInt(DeviceStatuses::SampleRateChanged)); // the kernel driver sets bits here too
        }
        if (recHdr != nullptr && (recHdr->DeviceStatus & toInt(DeviceStatuses::ResetRequired)) != 0)
        {
            m_isRequireAsioReset = true;
            SetEvent(m_asioResetEvent);
            InterlockedAnd((volatile LONG *)&recHdr->DeviceStatus, ~toInt(DeviceStatuses::ResetRequired)); // the kernel driver sets bits here too
        }
    }
    else
    {
        // If the fs/clock source is changed before the buffer is acquired, the device information is acquired again and the latency is calculated again.
        bool result = ObtainDeviceParameter();
        info_print_(_T("ObtainDeviceParameter() completed, result %u, current rate %u\n"), result, m_audioProperty.SampleRate);
        if (!result)
        {
            return false;
        }
    }
    return true;
}

_Use_decl_annotations_
// The lock is not held while the application is called: it may close its buffers from another thread and wait for that.
const ASIOCallbacks * CUSBAsio::GetCallbacks()
{
    auto lockClient = m_clientInfoCS.lock();
    return m_callbacks;
}

unsigned int __stdcall CUSBAsio::AsioResetThread(void * param)
{
    CUSBAsio *     self = (CUSBAsio *)param;
    bool           done = false;
    DWORD          status = 0;
    ASIOSampleRate oldSampleRate = 0;
    ULONG          resetQueue = 0;
    ULONG          resetExecuted = 0;

    info_print_(_T("entering ASIO reset thread.\n"));

    HANDLE handlesForWait[] = {self->m_terminateAsioResetEvent, self->m_asioResetEvent};

    do
    {
        if (resetQueue > 0)
        {
            const ASIOCallbacks * callbacks = self->GetCallbacks();
            if (callbacks != nullptr && callbacks->asioMessage != nullptr)
            {
                info_print_(_T("AsioResetThread: ASIO reset callback try %u, thread ID %u.\n"), resetExecuted, GetCurrentThreadId());
                callbacks->asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
                --resetQueue;
                ++resetExecuted;
            }
        }
        status = WaitForMultipleObjects(sizeof(handlesForWait) / sizeof(handlesForWait[0]), handlesForWait, FALSE, ASIO_RESET_TIMEOUT);
        switch (status)
        {
        case WAIT_OBJECT_0:
            done = true;
            break;
        case WAIT_OBJECT_0 + 1:
            if (self->m_requireSampleRateChange)
            {
                self->m_requireSampleRateChange = false;
                const ASIOCallbacks * callbacks = self->GetCallbacks();
                if (callbacks != nullptr && callbacks->sampleRateDidChange != nullptr && oldSampleRate != self->m_nextSampleRate)
                {
                    info_print_(_T("AsioResetThread: sample rate change callback, new %lf.\n"), self->m_nextSampleRate);
                    callbacks->sampleRateDidChange(self->m_nextSampleRate);
                    oldSampleRate = self->m_nextSampleRate;
                }
            }
            if (InterlockedExchange(&self->m_isRequireReportDropout, FALSE) && self->m_isSupportDropoutDetection)
            {
                const ASIOCallbacks * callbacks = self->GetCallbacks();
                if (callbacks != nullptr && callbacks->asioMessage != nullptr)
                {
                    info_print_(_T("AsioResetThread: dropout detect callback.\n"));
                    callbacks->asioMessage(kAsioOverload, 0, nullptr, nullptr);
                }
            }
            if (self->m_isRequireLatencyChange)
            {
                self->m_isRequireLatencyChange = false;
                const ASIOCallbacks * callbacks = self->GetCallbacks();
                if (callbacks != nullptr && callbacks->asioMessage != nullptr)
                {
                    info_print_(_T("AsioResetThread: latency change callback.\n"));
                    callbacks->asioMessage(kAsioLatenciesChanged, 0, nullptr, nullptr);
                }
            }
            if (self->m_isRequireAsioReset)
            {
                self->m_isRequireAsioReset = false;
                ++resetQueue;
            }
            break;
        case WAIT_TIMEOUT:
            break;
        default:
            done = true;
            break;
        }
    } while (!done);

    info_print_(_T("exiting ASIO reset thread.\n"));

    return 0;
}

bool CUSBAsio::ThreadStart()
{
    ResetEvent(m_stopEvent);
    // A notification the kernel driver sent after the previous worker stopped belongs to the old session.
    if (m_notificationEvent != nullptr)
    {
        ResetEvent(m_notificationEvent);
    }
    unsigned int threadId = 0;
    m_workerThread = (HANDLE)_beginthreadex(nullptr, 0, WorkerThread, this, CREATE_SUSPENDED, &threadId);
    if (m_workerThread == nullptr)
    {
        _tcscpy_s(m_errorMessage, ERROR_MESSAGE_LENGTH, _T("Could not create the ASIO audio thread."));
        return false;
    }
    InterlockedExchange(&m_workerThreadId, static_cast<LONG>(threadId)); // the thread only runs while this is its own number
    ResumeThread(m_workerThread);
    return true;
}

void CUSBAsio::ThreadStop()
{
    DWORD status;
    SetEvent(m_stopEvent);
    if (m_workerThread != nullptr)
    {
        // The application may call this from inside its callback, on the worker thread. Waiting would then never end well.
        const bool isWorker = (InterlockedExchange(&m_workerThreadId, 0) == static_cast<LONG>(GetCurrentThreadId()));
        DWORD      timeout = isWorker ? 0 : (DWORD)(NOTIFICATION_TIMEOUT) * 2;
        status = WaitForSingleObject(m_workerThread, timeout);
        if (status != WAIT_OBJECT_0)
        {
            // It is not killed: it ends by itself as soon as the application's callback returns.
            m_isWorkerLeftBehind = true;
            error_print_(_T("the worker thread did not stop in time.\n"));
        }
        CloseHandle(m_workerThread);
    }
    m_workerThread = nullptr;
}

// One buffer period in whole milliseconds, never less than 1 ms.
DWORD CUSBAsio::GetBlockPeriodMs() const
{
    if ((m_blockFrames <= 0) || (m_audioProperty.SampleRate == 0))
    {
        return 1;
    }
    ULONGLONG periodMs = (ULONGLONG)m_blockFrames * 1000 / m_audioProperty.SampleRate;
    return (periodMs == 0) ? 1 : (DWORD)periodMs;
}

_Use_decl_annotations_
unsigned int __stdcall CUSBAsio::WorkerThread(void * param)
{
    CUSBAsio *                            self = (CUSBAsio *)param;
    volatile UAC_ASIO_REC_BUFFER_HEADER * recHdr = (volatile UAC_ASIO_REC_BUFFER_HEADER *)self->m_driverRecBuffer;
    DWORD                                 status = 0;
    bool                                  done = false;

    UAC_ASIO_REC_BUFFER_HEADER curHdr = {0};
    UAC_ASIO_REC_BUFFER_HEADER prevHdr = {0};
    prevHdr.RecBufferPosition = 0 - self->m_blockFrames;

    info_print_(_T("entering worker thread.\n"));

    HANDLE handlesForWait[] = {self->m_stopEvent, self->m_notificationEvent};

    DWORD  taskIndex = 0;
    HANDLE hTask = AvSetMmThreadCharacteristics(TEXT("Pro Audio"), &taskIndex);
    if (hTask != nullptr)
    {
        AvSetMmThreadPriority(hTask, AVRT_PRIORITY_CRITICAL);
    }

    // Windows can treat a program in the background as unimportant and run even this thread on the slow cores only.
    // Turning power throttling off for the thread keeps it on the fast ones.
    THREAD_POWER_THROTTLING_STATE throttling = {};
    throttling.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    throttling.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    throttling.StateMask = 0;
    if (!SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &throttling, sizeof(throttling)))
    {
        info_print_(_T("could not turn power throttling off, error %u.\n"), GetLastError());
    }

    self->BufferSwitch();

    Sleep(self->GetBlockPeriodMs());

    self->BufferSwitch();

    StartAsioStream(self->m_usbDeviceHandle);

    DWORD timeout = NOTIFICATION_TIMEOUT;

    do
    {
        bool setAsioResetEvent = false;
        status = WaitForMultipleObjects(sizeof(handlesForWait) / sizeof(handlesForWait[0]), handlesForWait, FALSE, timeout);
        switch (status)
        {
        case WAIT_OBJECT_0:
            done = true;
            break;
        case WAIT_OBJECT_0 + 1:
            memcpy(&curHdr, (void *)recHdr, sizeof(curHdr)); // Explicit copy
            if ((curHdr.DeviceStatus & toInt(DeviceStatuses::ClockSourceChanged)) != 0)
            {
                info_print_(_T("clock source change detected, new %u.\n"), curHdr.CurrentClockSource);
                self->m_asioTime.timeInfo.flags |= kClockSourceChanged;
                InterlockedAnd((volatile LONG *)&recHdr->DeviceStatus, ~toInt(DeviceStatuses::ClockSourceChanged)); // the kernel driver sets bits here too
            }
            if (((curHdr.DeviceStatus & toInt(DeviceStatuses::SampleRateChanged)) != 0 && curHdr.CurrentSampleRate != 0) ||
                (curHdr.CurrentSampleRate != (ULONG)self->m_sampleRate))
            {
                info_print_(_T("sample rate change detected, old %u, new %u.\n"), self->m_audioProperty.SampleRate, curHdr.CurrentSampleRate);
                self->m_asioTime.timeInfo.flags |= kSampleRateChanged;
                self->m_requireSampleRateChange = true;
                self->m_nextSampleRate = (ASIOSampleRate)curHdr.CurrentSampleRate;
                setAsioResetEvent = true;
                InterlockedAnd((volatile LONG *)&recHdr->DeviceStatus, ~toInt(DeviceStatuses::SampleRateChanged)); // the kernel driver sets bits here too
            }
            if ((curHdr.DeviceStatus & toInt(DeviceStatuses::OverloadDetected)) != 0)
            {
                info_print_(_T("overload detected.\n"));
                InterlockedAnd((volatile LONG *)&recHdr->DeviceStatus, ~toInt(DeviceStatuses::OverloadDetected)); // the kernel driver sets bits here too
            }
            if ((curHdr.DeviceStatus & toInt(DeviceStatuses::LatencyChanged)) != 0)
            {
                info_print_(_T("latency change detected.\n"));
                self->m_isRequireLatencyChange = true;
                setAsioResetEvent = true;
                InterlockedAnd((volatile LONG *)&recHdr->DeviceStatus, ~toInt(DeviceStatuses::LatencyChanged)); // the kernel driver sets bits here too
            }
            if ((curHdr.DeviceStatus & toInt(DeviceStatuses::ResetRequired)) != 0 ||
                (curHdr.CurrentSampleRate != (ULONG)self->m_sampleRate))
            {
                info_print_(_T("reset request detected.\n"));
                self->m_isRequireAsioReset = true;
                setAsioResetEvent = true;
                // To prevent "Ableton Live" from hanging, callbacks will be processed even after a reset request.
                InterlockedAnd((volatile LONG *)&recHdr->DeviceStatus, ~toInt(DeviceStatuses::ResetRequired)); // the kernel driver sets bits here too
            }
            if (self->m_outputReadyBlock)
            {
                // Give the host up to one more period to finish its last block. A host that has stopped calling outputReady must not stop the audio.
                const HANDLE handlesForReady[] = {self->m_stopEvent, self->m_outputReadyBlockEvent};
                if (WaitForMultipleObjects(ARRAYSIZE(handlesForReady), handlesForReady, FALSE, self->GetBlockPeriodMs()) == WAIT_OBJECT_0)
                {
                    done = true;
                    break;
                }
            }
            {
                LONG positionDiff = (LONG)(curHdr.RecBufferPosition - prevHdr.RecBufferPosition);
                LONG iteration = positionDiff / self->m_blockFrames;
                // A scheduling gap alone is an overload, not a request to reopen the device.
                const bool skipped = iteration > 3 &&
                                     !(curHdr.DeviceStatus & toInt(DeviceStatuses::ResetRequired)) &&
                                     curHdr.CurrentSampleRate == (ULONG)self->m_sampleRate;
                if (self->m_isSupportDropoutDetection &&
                    (skipped || (curHdr.DeviceStatus & toInt(DeviceStatuses::OverloadDetected))))
                {
                    InterlockedExchange(&self->m_isRequireReportDropout, TRUE);
                    setAsioResetEvent = true;
                }
                if (iteration > 3)
                {
                    // The blocks that are left out still count, or the application's position would fall behind the device for good,
                    // and so would its output in the kernel driver.
                    InterlockedAdd(&recHdr->ReadyBuffers, iteration - iteration % 2);
                    self->m_samplePosition += static_cast<double>(iteration - iteration % 2) * self->m_blockFrames;
                    iteration %= 2;
                }
                while (iteration > 0)
                {
                    self->m_playReadyPosition = recHdr->RecBufferPosition;
                    recHdr->PlayReadyPosition = self->m_playReadyPosition;
                    ULONG outputReady = 0;
                    LONG  readyBuffers = 0;
                    {
                        auto lockRecBuffer = self->m_recBufferCS.lock();
                        outputReady = InterlockedExchange((LONG *)&recHdr->OutputReady, toInt(UserThreadStatuses::BufferStart));
                        readyBuffers = InterlockedIncrement(&recHdr->ReadyBuffers);
                    }
                    self->BufferSwitch();
                    {
                        auto lockRecBuffer = self->m_recBufferCS.lock();
                        outputReady = InterlockedExchange(&recHdr->OutputReady, toInt(UserThreadStatuses::BufferStart) | toInt(UserThreadStatuses::BufferEnd) | toInt(UserThreadStatuses::OutputReady));
                        if (self->m_outputReadyBlock && (!(outputReady & toInt(UserThreadStatuses::OutputReady))) && (outputReady & toInt(UserThreadStatuses::BufferStart)))
                        {
                            InterlockedOr(&recHdr->OutputReady, toInt(UserThreadStatuses::OutputReadyDelay));
                            SetEvent(self->m_outputReadyEvent);
                        }
                    }
                    --iteration;
                    if (iteration == 0)
                    {
                        break;
                    }
                    error_print_(_T("out of sync, ASIO callback iteration %u, sleep %u(ms).\n"), iteration, self->m_blockFrames * 500 / (LONG)(self->m_sampleRate));
                    error_print_(_T("prev hdr PC%7u PB%7u RC%7u RB%7u\n"), prevHdr.PlayCurrentPosition, prevHdr.PlayBufferPosition, prevHdr.RecCurrentPosition, prevHdr.RecBufferPosition);
                    error_print_(_T("cur  hdr PC%7u PB%7u RC%7u RB%7u REB%7u\n"), curHdr.PlayCurrentPosition, curHdr.PlayBufferPosition, curHdr.RecCurrentPosition, curHdr.RecBufferPosition, readyBuffers);
                    status = WaitForSingleObject(self->m_stopEvent, 0);
                    if (status == WAIT_TIMEOUT)
                    {
                        continue;
                    }
                    else
                    {
                        done = true;
                        break;
                    }
                }
                prevHdr = curHdr;
            }
            break;
        case WAIT_FAILED:
            done = true;
            break;
        default:
            // If no notification is received from the kernel driver after waiting for a certain period of time,
            // it is assumed that an error has occurred, the thread is terminated, and the application is prompted to reset.
            if (timeout == NOTIFICATION_TIMEOUT)
            {
                error_print_(_T("wait timeout. requesting reset.\n"));
                error_print_(_T("cur  hdr PC%7u PB%7u RC%7u RB%7u\n"), recHdr->PlayCurrentPosition, recHdr->PlayBufferPosition, recHdr->RecCurrentPosition, recHdr->RecBufferPosition);
                self->m_isRequireAsioReset = true;
                setAsioResetEvent = true;
                timeout = self->GetBlockPeriodMs();
            }
            self->BufferSwitch();
            break;
        }
        if (setAsioResetEvent)
        {
            SetEvent(self->m_asioResetEvent);
        }
    } while (!done && (self->m_workerThreadId == static_cast<LONG>(GetCurrentThreadId())));
    info_print_(_T("exiting worker thread...\n"));
    return 0;
}
