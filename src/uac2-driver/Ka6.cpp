// Licensed under the MIT License
// Komplete Audio 6 (Mk1) additions.

#include "Driver.h"
#include "Device.h"
#include "DeviceControl.h"
#include "Public.h"
#include "Common.h"
#include "USBAudio.h"
#include "USBAudioConfiguration.h"
#include "ErrorStatistics.h"
#include "WorkerThread.h"
#include "AudioIsochronousEngine.h"
#include "Ka6.h"
#include "Ka6MidiDevice.h"

#ifndef __INTELLISENSE__
#include "Ka6.tmh"
#endif

// The monitor path runs through feature unit 0x0C. Its mute controls switch the path on and off.
static constexpr UCHAR Ka6MonitorFeatureUnit = 0x0c;
static constexpr UCHAR Ka6MonitorChannelMaster = 0;
static constexpr UCHAR Ka6MonitorChannelOutput12 = 1;
static constexpr UCHAR Ka6MonitorChannelOutput34 = 3;

static constexpr ULONG KA6_FIFO_BYTES = 65536;
static constexpr ULONG KA6_MIX_BYTES = 4096;

DECLARE_CONST_UNICODE_STRING(c_Ka6AsioSendName, L"Ka6AsioSend");
DECLARE_CONST_UNICODE_STRING(c_Ka6WindowsBufferingName, L"Ka6WindowsBuffering");
DECLARE_CONST_UNICODE_STRING(c_Ka6EarlyInputName, L"Ka6EarlyInput");
DECLARE_CONST_UNICODE_STRING(c_Ka6FastOutputName, L"Ka6FastOutput");

static bool Ka6IsAsioSend(_In_ ULONG value)
{
    return (value <= KA6_ASIO_SEND_LOW) || ((value >= KA6_ASIO_LEAD_MIN) && (value <= KA6_ASIO_LEAD_MAX));
}

PAGED_CODE_SEG
static void Ka6LoadOptions(_In_ PDEVICE_CONTEXT deviceContext, _Out_ PKA6_OPTIONS options)
{
    WDFKEY key = nullptr;
    ULONG  value = 0;

    PAGED_CODE();

    *options = {KA6_ASIO_LEAD_DEFAULT, KA6_WINDOWS_BUFFERING_SAFE, 0, 0};
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(deviceContext->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
    {
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &c_Ka6AsioSendName, &value)) && Ka6IsAsioSend(value))
        {
            options->AsioSend = value;
        }
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &c_Ka6WindowsBufferingName, &value)) && (value <= KA6_WINDOWS_BUFFERING_LEAD))
        {
            options->WindowsBuffering = value;
        }
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &c_Ka6EarlyInputName, &value)) && (value <= 2))
        {
            options->EarlyInput = value;
        }
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &c_Ka6FastOutputName, &value)) && (value <= 1))
        {
            options->FastOutput = value;
        }
        WdfRegistryClose(key);
    }
}

PAGED_CODE_SEG
static NTSTATUS Ka6SaveOptions(_In_ PDEVICE_CONTEXT deviceContext, _In_ const KA6_OPTIONS & options)
{
    WDFKEY key = nullptr;

    PAGED_CODE();

    RETURN_NTSTATUS_IF_FAILED(WdfDeviceOpenRegistryKey(deviceContext->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key));
    NTSTATUS status = WdfRegistryAssignULong(key, &c_Ka6AsioSendName, options.AsioSend);
    if (NT_SUCCESS(status))
    {
        status = WdfRegistryAssignULong(key, &c_Ka6WindowsBufferingName, options.WindowsBuffering);
    }
    if (NT_SUCCESS(status))
    {
        status = WdfRegistryAssignULong(key, &c_Ka6EarlyInputName, options.EarlyInput);
    }
    if (NT_SUCCESS(status))
    {
        status = WdfRegistryAssignULong(key, &c_Ka6FastOutputName, options.FastOutput);
    }
    WdfRegistryClose(key);
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS Ka6PrepareHardware(PDEVICE_CONTEXT deviceContext)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    KA6_OPTIONS           options{};

    PAGED_CODE();

    deviceContext->Ka6FillBeforeSend = false;
    if (!Ka6IsDevice(deviceContext))
    {
        return STATUS_NOT_SUPPORTED;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = deviceContext->Device;
    if (deviceContext->Ka6ControlLock == nullptr)
    {
        RETURN_NTSTATUS_IF_FAILED(WdfWaitLockCreate(&attributes, &deviceContext->Ka6ControlLock));
    }
    if (deviceContext->Ka6FifoLock == nullptr)
    {
        RETURN_NTSTATUS_IF_FAILED(WdfSpinLockCreate(&attributes, &deviceContext->Ka6FifoLock));
    }
    if (deviceContext->Ka6Fifo == nullptr)
    {
        PVOID memory = nullptr;
        RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, 'f6aK', KA6_FIFO_BYTES + KA6_MIX_BYTES, &deviceContext->Ka6FifoMemory, &memory));
        deviceContext->Ka6Fifo = static_cast<PUCHAR>(memory);
    }

    Ka6LoadOptions(deviceContext, &options);
    deviceContext->Ka6FillBeforeSend = true;
    LARGE_INTEGER frequency{};
    KeQueryPerformanceCounter(&frequency);
    deviceContext->Ka6QpcPerMs = static_cast<ULONGLONG>(frequency.QuadPart) / 1000;
    deviceContext->Ka6AsioSend = options.AsioSend;
    deviceContext->Ka6EarlyOption = options.EarlyInput;
    deviceContext->Ka6FastOutputOption = options.FastOutput;
    deviceContext->Ka6WindowsBuffering = options.WindowsBuffering;
    deviceContext->Ka6ClockSource = KA6_CLOCK_INTERNAL; // start-up always selects the internal clock
    deviceContext->Ka6ClockFallbacks = 0;
    InterlockedExchange(&deviceContext->Ka6ClockCheck, 0);

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void Ka6SetHardwareReady(PDEVICE_CONTEXT deviceContext, bool isReady)
{
    PAGED_CODE();

    if (deviceContext->Ka6ControlLock != nullptr)
    {
        WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
        deviceContext->Ka6HardwareReady = isReady;
        WdfWaitLockRelease(deviceContext->Ka6ControlLock);
    }
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void Ka6SendStartRequest(PDEVICE_CONTEXT deviceContext)
{
    WDF_USB_CONTROL_SETUP_PACKET packet;
    WDF_REQUEST_SEND_OPTIONS     options;

    WDF_USB_CONTROL_SETUP_PACKET_INIT_VENDOR(&packet, BmRequestHostToDevice, BmRequestToDevice, 0xb2, 1, 1);
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_SEC(1));
    deviceContext->Ka6StartRequestStatus = WdfUsbTargetDeviceSendControlTransferSynchronously(deviceContext->UsbDevice, WDF_NO_HANDLE, &options, &packet, nullptr, nullptr);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! %!STATUS!", deviceContext->Ka6StartRequestStatus);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
bool Ka6IsClockMessage(UCHAR info, UCHAR attribute, USHORT value, USHORT index)
{
    const UCHAR control = static_cast<UCHAR>(value >> 8);
    const UCHAR entity = static_cast<UCHAR>(index >> 8);

    // The rate or the validity of either clock source.
    return (info == 0) && (attribute == NS_USBAudio0200::CUR) &&
           ((control == NS_USBAudio0200::CS_SAM_FREQ_CONTROL) || (control == NS_USBAudio0200::CS_CLOCK_VALID_CONTROL)) &&
           ((entity == Layout.ClockSourceInternal) || (entity == Layout.ClockSourceExternal));
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void Ka6RequestClockCheck(PDEVICE_CONTEXT deviceContext, LONG reason)
{
    InterlockedOr(&deviceContext->Ka6ClockCheck, reason);
    if (deviceContext->InterruptMessageWorkerThread != nullptr)
    {
        deviceContext->InterruptMessageWorkerThread->WakeUp();
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
void Ka6ProcessClockCheck(PDEVICE_CONTEXT deviceContext)
{
    constexpr ULONG attempts = 3;
    constexpr LONG  retryDelayMs = 250;

    PAGED_CODE();

    const LONG reason = InterlockedExchange(&deviceContext->Ka6ClockCheck, 0);
    if ((reason == 0) || (deviceContext->AudioEngine == nullptr))
    {
        return;
    }
    if ((reason & KA6_CLOCK_CHECK_STREAM_FAILED) != 0)
    {
        deviceContext->AudioEngine->Ka6RestartFailedStream();
        if (reason == KA6_CLOCK_CHECK_STREAM_FAILED)
        {
            return;
        }
    }

    // Requests can fail while the clock is settling. Giving up at once could leave the audio stopped.
    const bool isPowerUp = (reason & KA6_CLOCK_CHECK_POWER_UP) != 0;
    bool       fellBack = false;
    NTSTATUS   status = STATUS_SUCCESS;
    for (ULONG attempt = 0; attempt < attempts; ++attempt)
    {
        if (attempt != 0)
        {
            LARGE_INTEGER interval;
            interval.QuadPart = -10000LL * retryDelayMs;
            KeDelayExecutionThread(KernelMode, FALSE, &interval);
        }
        WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
        status = deviceContext->AudioEngine->Ka6FollowClock(isPowerUp ? KA6_CLOCK_LOCK_WAIT_MS : 0, isPowerUp, fellBack);
        WdfWaitLockRelease(deviceContext->Ka6ControlLock);
        if (NT_SUCCESS(status))
        {
            break;
        }
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! source %u, fell back %!bool!, %!STATUS!", deviceContext->Ka6ClockSource, fellBack, status);
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS Ka6GetSelectedClock(PDEVICE_CONTEXT deviceContext, ULONG & source)
{
    UCHAR selector = 0;

    PAGED_CODE();

    source = KA6_CLOCK_INTERNAL;
    RETURN_NTSTATUS_IF_FAILED(ControlRequestGetClockSelector(deviceContext, Layout.ControlInterface, Layout.ClockSelector, selector));
    source = (selector > 1) ? KA6_CLOCK_SPDIF : KA6_CLOCK_INTERNAL;
    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS Ka6SelectClock(PDEVICE_CONTEXT deviceContext, ULONG source)
{
    PAGED_CODE();

    return ControlRequestSetClockSelector(deviceContext, Layout.ControlInterface, Layout.ClockSelector, static_cast<UCHAR>(source + 1));
}

PAGED_CODE_SEG
_Use_decl_annotations_
bool Ka6WaitForExternalClock(PDEVICE_CONTEXT deviceContext, ULONG timeoutMs)
{
    constexpr ULONG intervalMs = 100;

    PAGED_CODE();

    for (ULONG waitedMs = 0;; waitedMs += intervalMs)
    {
        bool isValid = false;
        if (!NT_SUCCESS(ControlRequestGetClockValid(deviceContext, Layout.ControlInterface, Layout.ClockSourceExternal, isValid)))
        {
            isValid = false; // may work once the device has settled
        }
        if (isValid || (waitedMs >= timeoutMs))
        {
            return isValid;
        }
        LARGE_INTEGER interval;
        interval.QuadPart = -10000LL * intervalMs;
        KeDelayExecutionThread(KernelMode, FALSE, &interval);
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
bool Ka6IsSupportedRate(ULONG sampleRate)
{
    PAGED_CODE();

    return (sampleRate == 44100) || (sampleRate == 48000) || (sampleRate == 88200) || (sampleRate == 96000);
}

PAGED_CODE_SEG
_Use_decl_annotations_
ULONG Ka6GetConverterDelay(ULONG sampleRate, bool measured)
{
    PAGED_CODE();

    if (measured)
    {
        return (sampleRate == 88200) ? 54 : 57;
    }

    const ULONG delayUs = (sampleRate > 48000) ? 967 : 1367;
    return static_cast<ULONG>(static_cast<ULONGLONG>(sampleRate) * delayUs / 1000000);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
bool Ka6IsDevice(PDEVICE_CONTEXT deviceContext)
{
    return (deviceContext != nullptr) &&
           (deviceContext->UsbDeviceDescriptor.idVendor == Layout.VendorId) &&
           (deviceContext->UsbDeviceDescriptor.idProduct == Layout.ProductId);
}

// The order matters, and matches NI's software. Turning monitoring on, or changing the outputs, writes only the two
// output switches, never the master, so the device is expected to turn its master on by itself. The master is written
// only to turn monitoring off, or on when no output is wanted. An earlier version wrote the master first and the
// outputs then read back swapped. Not yet tested on the device in this order. While monitoring is off
// the wanted outputs are kept here and sent when it is next turned on. The button on the device changes them too.

PAGED_CODE_SEG
static NTSTATUS Ka6GetDirectMonitor(_In_ PDEVICE_CONTEXT deviceContext, _Out_ PKA6_DIRECT_MONITOR monitor)
{
    bool masterMute = true;

    PAGED_CODE();

    RtlZeroMemory(monitor, sizeof(*monitor));

    RETURN_NTSTATUS_IF_FAILED(ControlRequestGetMute(deviceContext, Layout.ControlInterface, Ka6MonitorFeatureUnit, Ka6MonitorChannelMaster, masterMute));

    if (!masterMute)
    {
        bool output12Mute = true;
        bool output34Mute = true;

        RETURN_NTSTATUS_IF_FAILED(ControlRequestGetMute(deviceContext, Layout.ControlInterface, Ka6MonitorFeatureUnit, Ka6MonitorChannelOutput12, output12Mute));
        RETURN_NTSTATUS_IF_FAILED(ControlRequestGetMute(deviceContext, Layout.ControlInterface, Ka6MonitorFeatureUnit, Ka6MonitorChannelOutput34, output34Mute));

        monitor->Enabled = 1;
        deviceContext->Ka6MonitorOutput12 = output12Mute ? 0 : 1;
        deviceContext->Ka6MonitorOutput34 = output34Mute ? 0 : 1;
    }
    monitor->Output12 = deviceContext->Ka6MonitorOutput12;
    monitor->Output34 = deviceContext->Ka6MonitorOutput34;

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
static NTSTATUS Ka6SetDirectMonitor(_In_ PDEVICE_CONTEXT deviceContext, _In_ const KA6_DIRECT_MONITOR & monitor)
{
    PAGED_CODE();

    RETURN_NTSTATUS_IF_TRUE((monitor.Enabled > 1) || (monitor.Output12 > 1) || (monitor.Output34 > 1), STATUS_INVALID_PARAMETER);

    // Any failure ends the sequence.
    if (!monitor.Enabled)
    {
        bool masterMute = false;
        RETURN_NTSTATUS_IF_FAILED(ControlRequestGetMute(deviceContext, Layout.ControlInterface, Ka6MonitorFeatureUnit, Ka6MonitorChannelMaster, masterMute));
        if (!masterMute)
        {
            RETURN_NTSTATUS_IF_FAILED(ControlRequestSetMute(deviceContext, Layout.ControlInterface, Ka6MonitorFeatureUnit, Ka6MonitorChannelMaster, true));
        }
    }
    else if (monitor.Output12 || monitor.Output34)
    {
        RETURN_NTSTATUS_IF_FAILED(ControlRequestSetMute(deviceContext, Layout.ControlInterface, Ka6MonitorFeatureUnit, Ka6MonitorChannelOutput12, !monitor.Output12));
        RETURN_NTSTATUS_IF_FAILED(ControlRequestSetMute(deviceContext, Layout.ControlInterface, Ka6MonitorFeatureUnit, Ka6MonitorChannelOutput34, !monitor.Output34));
    }
    else
    {
        RETURN_NTSTATUS_IF_FAILED(ControlRequestSetMute(deviceContext, Layout.ControlInterface, Ka6MonitorFeatureUnit, Ka6MonitorChannelMaster, false));
    }

    deviceContext->Ka6MonitorOutput12 = monitor.Output12;
    deviceContext->Ka6MonitorOutput34 = monitor.Output34;

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID Ka6EvtDirectMonitorProcessRequest(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    ACX_REQUEST_PARAMETERS_INIT(&params);
    AcxRequestGetParameters(request, &params);

    PDEVICE_CONTEXT deviceContext = GetDeviceContext(AcxCircuitGetWdfDevice((ACXCIRCUIT)object));

    if ((params.Type != AcxRequestTypeProperty) ||
        (params.Parameters.Property.Value == nullptr) ||
        (params.Parameters.Property.ValueCb < sizeof(KA6_DIRECT_MONITOR)))
    {
        status = STATUS_INVALID_PARAMETER;
    }
    else if (params.Parameters.Property.Verb == AcxPropertyVerbGet)
    {
        KA6_DIRECT_MONITOR monitor{};

        WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
        status = deviceContext->Ka6HardwareReady ? Ka6GetDirectMonitor(deviceContext, &monitor) : STATUS_DEVICE_NOT_READY;
        WdfWaitLockRelease(deviceContext->Ka6ControlLock);
        if (NT_SUCCESS(status))
        {
            RtlCopyMemory(params.Parameters.Property.Value, &monitor, sizeof(monitor));
            outDataCb = sizeof(monitor);
        }
    }
    else if (params.Parameters.Property.Verb == AcxPropertyVerbSet)
    {
        // Copy first, so the values that are checked are the values that are used.
        KA6_DIRECT_MONITOR monitor{};
        RtlCopyMemory(&monitor, params.Parameters.Property.Value, sizeof(monitor));

        WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
        status = deviceContext->Ka6HardwareReady ? Ka6SetDirectMonitor(deviceContext, monitor) : STATUS_DEVICE_NOT_READY;
        WdfWaitLockRelease(deviceContext->Ka6ControlLock);
    }

    WdfRequestCompleteWithInformation(request, status, outDataCb);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID Ka6EvtStreamStatsProcessRequest(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_INVALID_PARAMETER;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    ACX_REQUEST_PARAMETERS_INIT(&params);
    AcxRequestGetParameters(request, &params);

    PDEVICE_CONTEXT deviceContext = GetDeviceContext(AcxCircuitGetWdfDevice((ACXCIRCUIT)object));

    WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
    if (!deviceContext->Ka6HardwareReady || (deviceContext->ErrorStatistics == nullptr))
    {
        status = STATUS_DEVICE_NOT_READY;
    }
    else if ((params.Type == AcxRequestTypeProperty) &&
             (params.Parameters.Property.Verb == AcxPropertyVerbGet) &&
             (params.Parameters.Property.Value != nullptr) &&
             (params.Parameters.Property.ValueCb >= sizeof(KA6_STREAM_STATS)))
    {
        KA6_STREAM_STATS stats{};

        stats.FeedbackPackets = static_cast<ULONG>(deviceContext->Ka6FeedbackPackets);
        stats.FeedbackMissing = static_cast<ULONG>(deviceContext->Ka6FeedbackMissing);
        stats.UrbFailed = deviceContext->ErrorStatistics->GetErrorCount(ErrorStatus::UrbFailed);
        stats.DropoutInDpc = deviceContext->ErrorStatistics->GetErrorCount(ErrorStatus::DropoutDetectedInDPC);
        stats.DropoutElapsed = deviceContext->ErrorStatistics->GetErrorCount(ErrorStatus::DropoutDetectedElapsedTime);
        stats.DropoutSafety = deviceContext->ErrorStatistics->GetErrorCount(ErrorStatus::DropoutDetectedSafetyOffset);
        stats.DropoutClient = deviceContext->ErrorStatistics->GetErrorCount(ErrorStatus::DropoutDetectedLongClientProcessingTime);
        stats.IllegalBusTime = deviceContext->ErrorStatistics->GetErrorCount(ErrorStatus::IllegalBusTime);

        // 16.16 samples per microframe, 8000 microframes a second.
        auto toHz = [](ULONG feedback) { return static_cast<ULONG>((static_cast<ULONGLONG>(feedback) * 8000) >> 16); };
        stats.DriverRate = deviceContext->Ka6DriverRate;
        stats.DeviceRate = toHz(deviceContext->Ka6FeedbackLast);
        stats.DeviceRateMin = toHz(deviceContext->Ka6FeedbackMin);
        stats.DeviceRateMax = toHz(deviceContext->Ka6FeedbackMax);

        stats.FifoUnderrun = deviceContext->Ka6FifoUnderrun;
        stats.FifoOverrun = deviceContext->Ka6FifoOverrun;
        stats.FifoFill = deviceContext->Ka6FifoFill;
        stats.FifoMinUs = deviceContext->Ka6FifoMinUs;
        stats.FifoLastDryMs = deviceContext->Ka6FifoLastDryMs;
        stats.StreamMs = static_cast<ULONG>(deviceContext->Ka6FifoSentUs / 1000);
        stats.FeedbackBad = static_cast<ULONG>(deviceContext->Ka6FeedbackBad);
        stats.FeedbackBadLast = deviceContext->Ka6FeedbackBadLast;
        stats.SendDelayUs = deviceContext->Ka6FillBeforeSend ? deviceContext->Ka6SendDelayUs : (deviceContext->Ka6SendInUse.LeadEighths * 125);
        stats.WriteMarginUs = deviceContext->Ka6WriteMarginUs;
        stats.LateWrites = deviceContext->Ka6LateWrites;
        stats.LateByApp = deviceContext->Ka6LateByApp;
        stats.LateByWake = deviceContext->Ka6LateByWake;
        stats.LateLastMs = deviceContext->Ka6LateLastMs;
        stats.LateLastGapUs = deviceContext->Ka6LateLastGapUs;
        stats.EarlyPackets = static_cast<ULONG>(deviceContext->Ka6EarlyPackets);
        stats.EarlyWrong = static_cast<ULONG>(deviceContext->Ka6EarlyWrong);
        stats.InputBehind = deviceContext->Ka6InputBehind;
        stats.EarlyRestarts = static_cast<ULONG>(deviceContext->Ka6EarlyRestarts);
        RtlCopyMemory(stats.EarlyInput, deviceContext->Ka6EarlyInput, sizeof(stats.EarlyInput));
        stats.WindowsLate = static_cast<ULONG>(deviceContext->Ka6WindowsLate);
        stats.LateLastMarginUs = deviceContext->Ka6LateLastMarginUs;
        stats.LateLastAhead = deviceContext->Ka6LateLastAhead;
        stats.LateLastFrames = deviceContext->Ka6LateLastFrames;
        stats.LateConfirmed = deviceContext->Ka6LateConfirmed;
        stats.RepeatedBlocks = static_cast<ULONG>(deviceContext->Ka6RepeatedBlocks);
        stats.BlockFlags = static_cast<ULONG>(deviceContext->Ka6BlockFlags);
        stats.BlockEndLength = static_cast<ULONG>(deviceContext->Ka6BlockEndLength);
        stats.StreamRestarts = static_cast<ULONG>(deviceContext->Ka6StreamRestarts);
        stats.MixerStalls = static_cast<ULONG>(deviceContext->Ka6MixerStalls);
        stats.DriftNow = deviceContext->Ka6DriftNow;
        stats.DriftFixed = deviceContext->Ka6DriftFixed;
        stats.LostPackets = static_cast<ULONG>(deviceContext->Ka6LostPackets);

        RtlCopyMemory(params.Parameters.Property.Value, &stats, sizeof(stats));
        outDataCb = sizeof(stats);
        status = STATUS_SUCCESS;
    }
    WdfWaitLockRelease(deviceContext->Ka6ControlLock);

    WdfRequestCompleteWithInformation(request, status, outDataCb);
}

PAGED_CODE_SEG
_Use_decl_annotations_
bool Ka6GetSendSettings(PDEVICE_CONTEXT deviceContext, ULONG bufferPeriod, bool isAsio, PKA6_SEND_SETTINGS settings)
{
    PAGED_CODE();

    *settings = {};
    if (deviceContext->Ka6Tuning.TransferMs != 0)
    {
        settings->Tuning = deviceContext->Ka6Tuning;
    }
    else if (isAsio && (deviceContext->Ka6AsioSend >= KA6_ASIO_LEAD_MIN))
    {
        settings->Tuning = {1, 6, 0}; // writing stops one transfer short of the end, so 4 would leave no room at the longest lead
        settings->LeadEighths = deviceContext->Ka6AsioSend;
        settings->EarlyInput = deviceContext->Ka6EarlyOption;
        settings->FastOutput = deviceContext->Ka6FastOutputOption;
    }
    else if (isAsio && (deviceContext->Ka6AsioSend == KA6_ASIO_SEND_LOW))
    {
        settings->Tuning = {1, 3, 1500};
    }
    else if (isAsio)
    {
        settings->Tuning = {1, 4, (bufferPeriod >= 512) ? 4000UL : 3000UL};
    }
    else if (deviceContext->Ka6WindowsBuffering == KA6_WINDOWS_BUFFERING_LEAD)
    {
        settings->Tuning = {1, 6, 0};
        settings->LeadEighths = KA6_WINDOWS_LEAD;
        settings->EarlyInput = 2;
        settings->FastOutput = 1;
        settings->WindowsLead = 1;
    }
    else if (deviceContext->Ka6WindowsBuffering == KA6_WINDOWS_BUFFERING_LOW)
    {
        settings->Tuning = {1, 4, 3000};
    }
    else if (deviceContext->Ka6WindowsBuffering == KA6_WINDOWS_BUFFERING_MEDIUM)
    {
        settings->Tuning = {2, 4, 6000};
    }
    else
    {
        settings->Tuning = {4, 4, 12000};
    }
    return true;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void Ka6ResetSendBuffer(PDEVICE_CONTEXT deviceContext)
{
    deviceContext->Ka6FifoRead = 0;
    deviceContext->Ka6FifoFill = 0;
    deviceContext->Ka6FifoPrimed = false;
    deviceContext->Ka6FifoMinUs = MAXULONG;
    deviceContext->Ka6FifoSentUs = 0;
    deviceContext->Ka6FramePhaseUs = MAXLONGLONG;
    deviceContext->Ka6FramePhaseAge = 0;
    deviceContext->Ka6WriteMarginUs = MAXLONG;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void Ka6RecordWrite(PDEVICE_CONTEXT deviceContext, ULONG startFrame, ULONG packet, bool waitedForApp, ULONG wakeGapUs, LONG aheadPackets, LONG startsLaterMs)
{
    PAGED_CODE();

    if (deviceContext->Ka6FillBeforeSend)
    {
        return;
    }

    // The bus clock only counts whole milliseconds. The smallest difference to the performance counter seen
    // is where a frame starts, so the time inside a frame follows from that.
    // Reading the bus clock is slow, so once the start is known only some of the calls check it.
    const LONGLONG nowUs = static_cast<LONGLONG>(USBAudioAcxDriverStreamGetCurrentTimeUs(deviceContext, nullptr));
    const ULONG    age = ++deviceContext->Ka6FramePhaseAge;
    if (age == 1)
    {
        deviceContext->Ka6WriteStartUs = nowUs;
    }
    if ((age % 48 == 0) && (deviceContext->Ka6FramePhaseUs != MAXLONGLONG))
    {
        ++deviceContext->Ka6FramePhaseUs; // follow the drift between the two clocks
    }
    if ((age < 1024) || (age % 64 == 0))
    {
        const ULONG    frame = GetCurrentFrame(deviceContext);
        const LONGLONG readUs = static_cast<LONGLONG>(USBAudioAcxDriverStreamGetCurrentTimeUs(deviceContext, nullptr));
        if (frame != 0)
        {
            deviceContext->Ka6FramePhaseUs = min(deviceContext->Ka6FramePhaseUs, readUs - static_cast<LONGLONG>(frame) * 1000);
        }
    }
    if (deviceContext->Ka6FramePhaseUs == MAXLONGLONG)
    {
        return; // the bus clock was not readable
    }

    const LONGLONG marginUs = static_cast<LONGLONG>(startFrame) * 1000 + packet * 125 + deviceContext->Ka6FramePhaseUs - nowUs;
    if ((marginUs < -20000) || (marginUs > 20000))
    {
        return; // the bus clock was not readable
    }
    deviceContext->Ka6WriteMarginUs = min(deviceContext->Ka6WriteMarginUs, static_cast<LONG>(marginUs));
    if (marginUs < 0)
    {
        ++deviceContext->Ka6LateWrites;
        if (aheadPackets + startsLaterMs * 8 <= 0)
        {
            ++deviceContext->Ka6LateConfirmed;
        }
        deviceContext->Ka6LateLastMarginUs = static_cast<LONG>(marginUs);
        deviceContext->Ka6LateLastAhead = aheadPackets;
        deviceContext->Ka6LateLastFrames = startsLaterMs;
        if (waitedForApp)
        {
            ++deviceContext->Ka6LateByApp;
        }
        else if (wakeGapUs > 300)
        {
            ++deviceContext->Ka6LateByWake;
        }
        deviceContext->Ka6LateLastMs = static_cast<ULONG>((nowUs - deviceContext->Ka6WriteStartUs) / 1000);
        deviceContext->Ka6LateLastGapUs = wakeGapUs;
    }
}

PAGED_CODE_SEG
static void Ka6RefreshSendSettings(_In_ PDEVICE_CONTEXT deviceContext)
{
    PAGED_CODE();

    WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
    if (deviceContext->Ka6HardwareReady && (deviceContext->AudioEngine != nullptr))
    {
        deviceContext->AudioEngine->Ka6RefreshSendSettings();
    }
    WdfWaitLockRelease(deviceContext->Ka6ControlLock);
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID Ka6EvtDeviceInfoProcessRequest(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_INVALID_PARAMETER;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    ACX_REQUEST_PARAMETERS_INIT(&params);
    AcxRequestGetParameters(request, &params);

    PDEVICE_CONTEXT deviceContext = GetDeviceContext(AcxCircuitGetWdfDevice((ACXCIRCUIT)object));

    if ((params.Type == AcxRequestTypeProperty) && (params.Parameters.Property.Verb == AcxPropertyVerbGet) &&
        (params.Parameters.Property.Value != nullptr) && (params.Parameters.Property.ValueCb >= sizeof(KA6_DEVICE_INFO)))
    {
        KA6_DEVICE_INFO info{};

        info.FirmwareVersion = deviceContext->UsbDeviceDescriptor.bcdDevice;
        info.ClockSource = deviceContext->Ka6ClockSource;
        info.ClockFallbacks = deviceContext->Ka6ClockFallbacks;
        info.StartRequestStatus = deviceContext->Ka6StartRequestStatus;
        info.FillBeforeSend = deviceContext->Ka6FillBeforeSend ? 1 : 0;
        Ka6MidiGetInfo(deviceContext, &info);
        WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
        if (deviceContext->Ka6HardwareReady && (deviceContext->AudioEngine != nullptr) && deviceContext->AudioEngine->Ka6HasAsioOwner())
        {
            info.AsioInUse = 1;
        }
        WdfWaitLockRelease(deviceContext->Ka6ControlLock);

        RtlCopyMemory(params.Parameters.Property.Value, &info, sizeof(info));
        outDataCb = sizeof(info);
        status = STATUS_SUCCESS;
    }

    WdfRequestCompleteWithInformation(request, status, outDataCb);
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID Ka6EvtOptionsProcessRequest(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_INVALID_PARAMETER;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};
    KA6_OPTIONS            options{};

    PAGED_CODE();

    ACX_REQUEST_PARAMETERS_INIT(&params);
    AcxRequestGetParameters(request, &params);

    PDEVICE_CONTEXT deviceContext = GetDeviceContext(AcxCircuitGetWdfDevice((ACXCIRCUIT)object));

    if ((params.Type != AcxRequestTypeProperty) || (params.Parameters.Property.Value == nullptr) || (params.Parameters.Property.ValueCb < sizeof(options)))
    {
        status = STATUS_INVALID_PARAMETER;
    }
    else if (params.Parameters.Property.Verb == AcxPropertyVerbGet)
    {
        Ka6LoadOptions(deviceContext, &options);
        RtlCopyMemory(params.Parameters.Property.Value, &options, sizeof(options));
        outDataCb = sizeof(options);
        status = STATUS_SUCCESS;
    }
    else if (params.Parameters.Property.Verb == AcxPropertyVerbSet)
    {
        RtlCopyMemory(&options, params.Parameters.Property.Value, sizeof(options));
        if (Ka6IsAsioSend(options.AsioSend) && (options.WindowsBuffering <= KA6_WINDOWS_BUFFERING_LEAD) && (options.EarlyInput <= 2) && (options.FastOutput <= 1))
        {
            status = Ka6SaveOptions(deviceContext, options);
        }
        if (NT_SUCCESS(status))
        {
            deviceContext->Ka6WindowsBuffering = options.WindowsBuffering;
            deviceContext->Ka6AsioSend = options.AsioSend;
            deviceContext->Ka6EarlyOption = options.EarlyInput;
            deviceContext->Ka6FastOutputOption = options.FastOutput;
            Ka6RefreshSendSettings(deviceContext);
            if (deviceContext->AudioEngine != nullptr)
            {
                deviceContext->AudioEngine->Ka6AdvertiseBlocks();
            }
        }
    }

    WdfRequestCompleteWithInformation(request, status, outDataCb);
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID Ka6EvtSendTuningProcessRequest(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_INVALID_PARAMETER;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    ACX_REQUEST_PARAMETERS_INIT(&params);
    AcxRequestGetParameters(request, &params);

    PDEVICE_CONTEXT deviceContext = GetDeviceContext(AcxCircuitGetWdfDevice((ACXCIRCUIT)object));

    if ((params.Type == AcxRequestTypeProperty) && (params.Parameters.Property.Verb == AcxPropertyVerbSet) &&
        (params.Parameters.Property.Value != nullptr) && (params.Parameters.Property.ValueCb == sizeof(KA6_SEND_TUNING)))
    {
        const KA6_SEND_TUNING tuning = *static_cast<PKA6_SEND_TUNING>(params.Parameters.Property.Value);
        const bool            automatic = (tuning.TransferMs == 0) && (tuning.Transfers == 0) && (tuning.ReserveUs == 0);

        if (automatic || ((tuning.TransferMs >= 1) && (tuning.TransferMs <= 4) && (tuning.Transfers >= 3) && (tuning.Transfers <= UAC_MAX_IRP_NUMBER) && (tuning.ReserveUs <= 50000)))
        {
            deviceContext->Ka6Tuning = tuning;
            Ka6RefreshSendSettings(deviceContext);
            status = STATUS_SUCCESS;
        }
    }

    WdfRequestCompleteWithInformation(request, status, 0);
}

PAGED_CODE_SEG
_Use_decl_annotations_
PUCHAR Ka6GetMixBuffer(PDEVICE_CONTEXT deviceContext, PUCHAR transferBuffer, ULONG length)
{
    PAGED_CODE();

    return (deviceContext->Ka6FillBeforeSend && (length <= KA6_MIX_BYTES)) ? deviceContext->Ka6Fifo + KA6_FIFO_BYTES : transferBuffer;
}

NONPAGED_CODE_SEG
static void Ka6PushOutput(_In_ PDEVICE_CONTEXT deviceContext, _In_ const UCHAR * buffer, _In_ ULONG length)
{
    if (buffer != deviceContext->Ka6Fifo + KA6_FIFO_BYTES)
    {
        return;
    }
    WdfSpinLockAcquire(deviceContext->Ka6FifoLock);
    if (length > KA6_FIFO_BYTES - deviceContext->Ka6FifoFill)
    {
        // Sending has stalled. Start again from the normal reserve, or the backlog would stay as delay and keep overflowing.
        ++deviceContext->Ka6FifoOverrun;
        deviceContext->Ka6FifoRead = 0;
        deviceContext->Ka6FifoFill = 0;
        deviceContext->Ka6FifoPrimed = false;
    }
    else
    {
        const ULONG write = (deviceContext->Ka6FifoRead + deviceContext->Ka6FifoFill) % KA6_FIFO_BYTES;
        const ULONG first = min(length, KA6_FIFO_BYTES - write);
        RtlCopyMemory(deviceContext->Ka6Fifo + write, buffer, first);
        RtlCopyMemory(deviceContext->Ka6Fifo, buffer + first, length - first);
        deviceContext->Ka6FifoFill += length;
    }
    WdfSpinLockRelease(deviceContext->Ka6FifoLock);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void Ka6FinishOutput(PDEVICE_CONTEXT deviceContext, const UCHAR * buffer, ULONG length, ULONG bytesPerBlock, ULONG bytesPerSample)
{
    if (deviceContext->Ka6FillBeforeSend)
    {
        Ka6PushOutput(deviceContext, buffer, length);
    }
    else if (bytesPerBlock != 0)
    {
        Ka6CaptureOutput(deviceContext, buffer, length / bytesPerBlock, bytesPerBlock, bytesPerSample);
    }
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void Ka6FillTransfer(PDEVICE_CONTEXT deviceContext, PUCHAR buffer, ULONG length, ULONG bytesPerBlock, ULONG bytesPerSample, ULONG sampleRate)
{
    // Also when the mixing thread writes into queued transfers: whatever it does not get to, as when a stream stops, must be silent and not
    // the sound of the previous round.
    RtlZeroMemory(buffer, length);
    if (!deviceContext->Ka6FillBeforeSend || (length == 0) || (bytesPerBlock == 0))
    {
        return;
    }

    const ULONGLONG bytesPerSecond = static_cast<ULONGLONG>(sampleRate) * bytesPerBlock;
    if (bytesPerSecond == 0)
    {
        return;
    }
    auto toUs = [bytesPerSecond](ULONG bytes) { return static_cast<ULONG>(bytes * 1000000ULL / bytesPerSecond); };

    WdfSpinLockAcquire(deviceContext->Ka6FifoLock);
    if (!deviceContext->Ka6FifoPrimed)
    {
        const ULONG start = length + static_cast<ULONG>(static_cast<ULONGLONG>(sampleRate) * deviceContext->Ka6SendInUse.Tuning.ReserveUs / 1000000) * bytesPerBlock;
        if (deviceContext->Ka6FifoFill >= start)
        {
            // Mixing starts with a burst. Drop the oldest part, or it would stay as extra delay.
            deviceContext->Ka6FifoRead = (deviceContext->Ka6FifoRead + deviceContext->Ka6FifoFill - start) % KA6_FIFO_BYTES;
            deviceContext->Ka6FifoFill = start;
            deviceContext->Ka6FifoPrimed = true;
        }
    }
    if (deviceContext->Ka6FifoPrimed)
    {
        if (deviceContext->Ka6FifoFill < length)
        {
            ++deviceContext->Ka6FifoUnderrun;
            deviceContext->Ka6FifoLastDryMs = static_cast<ULONG>(deviceContext->Ka6FifoSentUs / 1000);
            deviceContext->Ka6FifoPrimed = false;
        }
        else
        {
            const ULONG first = min(length, KA6_FIFO_BYTES - deviceContext->Ka6FifoRead);
            RtlCopyMemory(buffer, deviceContext->Ka6Fifo + deviceContext->Ka6FifoRead, first);
            RtlCopyMemory(buffer + first, deviceContext->Ka6Fifo, length - first);
            deviceContext->Ka6FifoRead = (deviceContext->Ka6FifoRead + length) % KA6_FIFO_BYTES;
            deviceContext->Ka6FifoFill -= length;
            const ULONG reserveUs = toUs(deviceContext->Ka6FifoFill);
            deviceContext->Ka6FifoMinUs = min(deviceContext->Ka6FifoMinUs, reserveUs);
            deviceContext->Ka6SendDelayUs = reserveUs + deviceContext->Ka6SendInUse.Tuning.TransferMs * deviceContext->Ka6SendInUse.Tuning.Transfers * 1000;
        }
    }
    deviceContext->Ka6FifoSentUs += toUs(length);
    WdfSpinLockRelease(deviceContext->Ka6FifoLock);

    Ka6CaptureOutput(deviceContext, buffer, length / bytesPerBlock, bytesPerBlock, bytesPerSample);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void Ka6CaptureOutput(PDEVICE_CONTEXT deviceContext, const UCHAR * buffer, ULONG frames, ULONG bytesPerBlock, ULONG bytesPerSample)
{
    if ((InterlockedCompareExchange(&deviceContext->Ka6CaptureActive, 0, 0) == 0) || (bytesPerSample != sizeof(LONG)))
    {
        return;
    }

    LONG * samples = static_cast<LONG *>(WdfMemoryGetBuffer(deviceContext->Ka6CaptureMemory, nullptr));
    for (ULONG frame = 0; (frame < frames) && (deviceContext->Ka6CaptureCount < KA6_CAPTURE_SAMPLES); ++frame)
    {
        samples[deviceContext->Ka6CaptureCount++] = *reinterpret_cast<const LONG UNALIGNED *>(buffer + frame * bytesPerBlock);
    }
    if (deviceContext->Ka6CaptureCount >= KA6_CAPTURE_SAMPLES)
    {
        InterlockedExchange(&deviceContext->Ka6CaptureActive, 0);
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID Ka6EvtCaptureProcessRequest(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_INVALID_PARAMETER;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    ACX_REQUEST_PARAMETERS_INIT(&params);
    AcxRequestGetParameters(request, &params);

    PDEVICE_CONTEXT deviceContext = GetDeviceContext(AcxCircuitGetWdfDevice((ACXCIRCUIT)object));

    WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
    if (InterlockedCompareExchange(&deviceContext->Ka6CaptureActive, 0, 0) != 0)
    {
        status = STATUS_DEVICE_BUSY;
    }
    else if ((params.Type == AcxRequestTypeProperty) && (params.Parameters.Property.Verb == AcxPropertyVerbSet))
    {
        status = STATUS_SUCCESS;
        if (deviceContext->Ka6CaptureMemory == nullptr)
        {
            WDF_OBJECT_ATTRIBUTES attributes;
            WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
            attributes.ParentObject = deviceContext->Device;
            status = WdfMemoryCreate(&attributes, NonPagedPoolNx, '6aKC', KA6_CAPTURE_SAMPLES * sizeof(LONG), &deviceContext->Ka6CaptureMemory, nullptr);
        }
        if (NT_SUCCESS(status))
        {
            deviceContext->Ka6CaptureCount = 0;
            deviceContext->Ka6CaptureRead = 0;
            InterlockedExchange(&deviceContext->Ka6CaptureActive, 1);
        }
    }
    else if ((params.Type == AcxRequestTypeProperty) && (params.Parameters.Property.Verb == AcxPropertyVerbGet) &&
             (params.Parameters.Property.Value != nullptr) && (params.Parameters.Property.ValueCb >= sizeof(KA6_CAPTURE_BLOCK)) &&
             (deviceContext->Ka6CaptureMemory != nullptr))
    {
        PKA6_CAPTURE_BLOCK block = static_cast<PKA6_CAPTURE_BLOCK>(params.Parameters.Property.Value);
        const LONG *       samples = static_cast<const LONG *>(WdfMemoryGetBuffer(deviceContext->Ka6CaptureMemory, nullptr));
        const ULONG        count = min(static_cast<ULONG>(ARRAYSIZE(block->Samples)), deviceContext->Ka6CaptureCount - deviceContext->Ka6CaptureRead);

        RtlZeroMemory(block, sizeof(*block));
        RtlCopyMemory(block->Samples, samples + deviceContext->Ka6CaptureRead, count * sizeof(LONG));
        block->Recorded = deviceContext->Ka6CaptureCount;
        block->Count = count;
        deviceContext->Ka6CaptureRead += count;
        outDataCb = sizeof(*block);
        status = STATUS_SUCCESS;
    }
    WdfWaitLockRelease(deviceContext->Ka6ControlLock);

    WdfRequestCompleteWithInformation(request, status, outDataCb);
}
