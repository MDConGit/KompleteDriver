// Copyright (c) Yamaha Corporation.
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    AudioIsochronousEngine.cpp

Abstract:

    Implement a class to manage USB streaming.

Environment:

    Kernel-mode Driver Framework

--*/

#include "Driver.h"
#include "Device.h"
#include "Public.h"
#include "Common.h"
#include "AudioIsochronousEngine.h"
#include "USBAudio.h"
#include "USBAudioConfiguration.h"
#include "ContiguousMemory.h"
#include "TransferObject.h"
#include "StreamObject.h"
#include "RtPacketObject.h"
#include "AudioIsochronousEngine.h"
#include "AsioBufferObject.h"
#include "StreamEngine.h"
#include "CircuitHelper.h"
#include "ErrorStatistics.h"
#include "Ka6.h"

#ifndef __INTELLISENSE__
#include "AudioIsochronousEngine.tmh"
#endif

//
// Defines internal parameters corresponding to the specified ASIO Period Frames.
// These parameters affect not only ASIO but also USB isochronous transfer settings,
// and therefore influence the behavior of the ACX audio driver as well.
//
static const UAC_DRIVER_FLAGS g_DriverSettingsTable[] = {
    {8192, {4, 4, 0xb0000008, 0x90000000}},
    {4096, {4, 4, 0xb0000008, 0x90000000}},
    {2048, {4, 4, 0xb0000008, 0x90000000}},
    {1536, {4, 4, 0xb0000008, 0x90000000}},
    {1024, {4, 4, 0xb0000008, 0x90000000}},
    {768, {4, 4, 0xb0000008, 0x90000000}},
    {512, {4, 4, 0xb0000007, 0x90000000}},
    {384, {3, 3, 0xb0000006, 0x90000000}},
    {256, {3, 3, 0xb0000005, 0x90000000}},
    {192, {3, 3, 0xb0000004, 0x90000000}},
    {128, {3, 3, 0xb0000004, 0x90000000}},
    {96, {3, 2, 0xb0000003, 0x90000000}},
    {64, {3, 2, 0xb0000003, 0x90000000}},
    {48, {3, 1, 0xb0000002, 0x90000000}},
    {32, {3, 1, 0xb0000002, 0x90000000}},
    {24, {3, 1, 0xb0000002, 0x90000000}},
    {16, {3, 1, 0xb0000002, 0x90000000}},
    {12, {3, 1, 0xb0000002, 0x90000000}},
    {8, {3, 1, 0xb0000002, 0x90000000}},
    {4, {3, 1, 0xb0000002, 0x90000000}},
    {0, {4, 4, 0xb0000007, 0x90000000}},
};

static const int g_SettingsCount = sizeof(g_DriverSettingsTable) / sizeof(g_DriverSettingsTable[0]);

// INTERNAL_PARAMETERS Registry Value Name
static const WCHAR c_FirstPacketLatencyName[] = L"FirstPacketLatency";
static const WCHAR c_ClassicFramesPerIrpName[] = L"ClassicFramesPerIrp";
static const WCHAR c_MaxIrpNumberName[] = L"MaxIrpNumber";
static const WCHAR c_PreSendFramesName[] = L"PreSendFrames";
static const WCHAR c_OutputFrameDelayName[] = L"OutputFrameDelay";
static const WCHAR c_DelayedOutputBufferSwitchName[] = L"DelayedOutputBufferSwitch";
static const WCHAR c_InputBufferOperationOffsetName[] = L"InputBufferOperationOffset";
static const WCHAR c_InputHubOffsetName[] = L"InputHubOffset";
static const WCHAR c_OutputBufferOperationOffsetName[] = L"OutputBufferOperationOffset";
static const WCHAR c_OutputHubOffsetName[] = L"OutputHubOffset";
static const WCHAR c_BufferThreadPriorityName[] = L"BufferThreadPriority";
static const WCHAR c_ClassicFramesPerIrp2Name[] = L"ClassicFramesPerIrp2";
static const WCHAR c_SuggestedBufferPeriodName[] = L"SuggestedBufferPeriod";
static const WCHAR c_AsioDeviceName[] = L"AsioDevice";
static const WCHAR c_SampleRateName[] = L"SampleRate";

_Use_decl_annotations_
PAGED_CODE_SEG
AudioIsochronousEngine * AudioIsochronousEngine::Create(
    PDEVICE_CONTEXT                deviceContext,
    USBAudioStreamInterfaceGroup * usbAudioStreamInterfaceGroup
)
{
    PAGED_CODE();

    return new (POOL_FLAG_NON_PAGED, DRIVER_TAG) AudioIsochronousEngine(deviceContext, usbAudioStreamInterfaceGroup);
}

_Use_decl_annotations_
PAGED_CODE_SEG
AudioIsochronousEngine::AudioIsochronousEngine(
    PDEVICE_CONTEXT                deviceContext,
    USBAudioStreamInterfaceGroup * usbAudioStreamInterfaceGroup
)
    : m_deviceContext(deviceContext), m_usbAudioStreamInterfaceGroup(usbAudioStreamInterfaceGroup)
{
    PAGED_CODE();

    AddRef();
    KeInitializeSpinLock(&m_ka6StreamPointerLock);

    m_audioStreamPropertySet.AudioProperty.VendorId = m_deviceContext->VendorId;
    m_audioStreamPropertySet.AudioProperty.ProductId = m_deviceContext->ProductId;
    m_audioStreamPropertySet.AudioProperty.DeviceRelease = m_deviceContext->DeviceRelease;
    m_audioStreamPropertySet.AudioProperty.CurrentSampleFormat = UACSampleFormat::UAC_SAMPLE_FORMAT_PCM;
    m_audioStreamPropertySet.AudioProperty.ProductName[0] = NULL;
}

_Use_decl_annotations_
PAGED_CODE_SEG
AudioIsochronousEngine::~AudioIsochronousEngine()
{
    PAGED_CODE();

    {
        WaitLocker streamWaitLocker(m_streamWaitLock, nullptr);

        if (m_contiguousMemory != nullptr)
        {
            delete m_contiguousMemory;
            m_contiguousMemory = nullptr;
        }

        if (m_rtPacketObject != nullptr)
        {
            delete m_rtPacketObject;
            m_rtPacketObject = nullptr;
        }

        if (m_streamObject != nullptr)
        {
            m_streamObject->Release();
            m_streamObject = nullptr;
        }

        {
            WaitLocker waitLocker(m_asioWaitLock, nullptr);

            if (m_asioBufferObject != nullptr)
            {
                delete m_asioBufferObject;
                m_asioBufferObject = nullptr;
            }
        }

        {
            WaitLocker waitLocker(m_streamEngineWaitLock, nullptr);

            if (m_captureStreamEngineMemory != nullptr)
            {
                WdfObjectDelete(m_captureStreamEngineMemory);
                m_captureStreamEngineMemory = nullptr;
            }

            if (m_renderStreamEngineMemory != nullptr)
            {
                WdfObjectDelete(m_renderStreamEngineMemory);
                m_renderStreamEngineMemory = nullptr;
            }
        }
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::Initialize()
{
    NTSTATUS              status = STATUS_SUCCESS;
    WDF_OBJECT_ATTRIBUTES attributes;

    PAGED_CODE();

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = m_deviceContext->Device;

    status = WdfWaitLockCreate(&attributes, &m_streamWaitLock);
    if (!NT_SUCCESS(status))
    {
        m_streamWaitLock = nullptr;
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfWaitLockCreate failed %!STATUS!", status);
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = m_deviceContext->Device;

    status = WdfWaitLockCreate(&attributes, &m_streamEngineWaitLock);
    if (!NT_SUCCESS(status))
    {
        m_streamEngineWaitLock = nullptr;
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfWaitLockCreate failed %!STATUS!", status);
        return status;
    }

    //
    // AsioWaitLock protects the AsioBufferObject within a narrower scope compared to StreamWaitLock.
    // Locking order: StreamWaitLock is acquired first, then AsioWaitLock.
    // This design ensures proper synchronization and avoids deadlocks.
    //
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = m_deviceContext->Device;

    status = WdfWaitLockCreate(&attributes, &m_asioWaitLock);
    if (!NT_SUCCESS(status))
    {
        m_asioWaitLock = nullptr;
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfWaitLockCreate failed %!STATUS!", status);
        return status;
    }

    status = LoadInternalParametersFromDeviceRegistry();
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "LoadInternalParametersFromDeviceRegistry failed %!STATUS!", status);
        return status;
    }

    status = m_usbAudioStreamInterfaceGroup->QueryRangeAttributeAll(m_audioStreamPropertySet);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "QueryRangeAttributeAll failed %!STATUS!", status);
        return status;
    }

    // The KA6 queue length changes with its settings, so allocate for the longest.
    m_contiguousMemory = ContiguousMemory::Create(UAC_MAX_IRP_NUMBER);
    RETURN_NTSTATUS_IF_TRUE(m_contiguousMemory == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    m_rtPacketObject = RtPacketObject::Create(m_deviceContext, this);
    RETURN_NTSTATUS_IF_TRUE(m_rtPacketObject == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    m_audioStreamPropertySet.AudioProperty.ClockSources = KA6_CLOCK_SOURCES;
    m_audioStreamPropertySet.AudioProperty.IsEnableASIO = TRUE;

    ULONG desiredSampleRate = UAC_DEFAULT_SAMPLE_RATE;

    LoadSampleRateFromRegistry(m_deviceContext->Device, desiredSampleRate);
    RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->GetNearestSupportedSampleRate(m_audioStreamPropertySet, desiredSampleRate));

    RETURN_NTSTATUS_IF_FAILED(ActivateAudioInterface(desiredSampleRate, true));

    RETURN_NTSTATUS_IF_FAILED(SelectAlternateInterface(IsoDirection::Out, m_audioStreamPropertySet.OutputProperty.InterfaceNumber, 0));
    RETURN_NTSTATUS_IF_FAILED(SelectAlternateInterface(IsoDirection::In, m_audioStreamPropertySet.InputProperty.InterfaceNumber, 0));

    const ULONG numOfInputDevices = Layout.StereoPairs, numOfOutputDevices = Layout.StereoPairs;
    RETURN_NTSTATUS_IF_FAILED(m_rtPacketObject->AssignDevices(numOfInputDevices, numOfOutputDevices));

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = m_deviceContext->Device;

    RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, sizeof(CStreamEngine *) * numOfInputDevices, &m_captureStreamEngineMemory, (PVOID *)&m_captureStreamEngine));
    RtlZeroMemory(m_captureStreamEngine, sizeof(CStreamEngine *) * numOfInputDevices);
    m_numOfInputDevices = numOfInputDevices;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = m_deviceContext->Device;

    RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, sizeof(CStreamEngine *) * numOfOutputDevices, &m_renderStreamEngineMemory, (PVOID *)&m_renderStreamEngine));
    RtlZeroMemory(m_renderStreamEngine, sizeof(CStreamEngine *) * numOfOutputDevices);
    m_numOfOutputDevices = numOfOutputDevices;

    //
    // To prevent the DMA buffer from becoming a double buffer on a PC
    // with 4GB or more of memory, contiguous memory is allocated in
    // an area less than 4GB.
    //
    RETURN_NTSTATUS_IF_FAILED(m_contiguousMemory->Allocate(m_usbAudioStreamInterfaceGroup, UAC_MAX_CLASSIC_FRAMES_PER_IRP, m_deviceContext->FramesPerMs));

    if (m_audioStreamPropertySet.AudioProperty.ProductName[0] == NULL)
    {
        RtlStringCbCopyW(m_audioStreamPropertySet.AudioProperty.ProductName, UAC_MAX_PRODUCT_NAME_LENGTH * sizeof(WCHAR), m_deviceContext->ProductName);
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::ActivateAudioInterface(
    ULONG desiredSampleRate,
    bool  forceSetSampleRate /* = false */
)
{
    NTSTATUS                      status = STATUS_SUCCESS;
    PUSB_CONFIGURATION_DESCRIPTOR configDescriptor = m_deviceContext->UsbConfigurationDescriptor;
    ULONG                         previousSampleRate = m_audioStreamPropertySet.AudioProperty.SampleRate;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    auto activateAudioInterfaceScope = wil::scope_exit([&]() {
        m_lastActivationStatus = status;
    });

    m_lastActivationStatus = STATUS_UNSUCCESSFUL;
    if (configDescriptor == nullptr)
    {
        status = STATUS_DEVICE_NOT_READY;
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed %!STATUS!", status);
        return status;
    }

    {
        status = m_usbAudioStreamInterfaceGroup->ActivateAudioInterface(m_audioStreamPropertySet, desiredSampleRate, forceSetSampleRate);
        RETURN_NTSTATUS_IF_FAILED_MSG(status, "ActivateAudioInterface failed");

        RtlZeroMemory(&m_usbLatency, sizeof(UAC_USB_LATENCY));
        CalculateUsbLatency(&m_usbLatency);

        m_audioStreamPropertySet.AudioProperty.InputLatencyOffset = m_usbLatency.InputLatency;
        m_audioStreamPropertySet.AudioProperty.OutputLatencyOffset = m_usbLatency.OutputLatency;

        // For some USB devices, switching the sample rate before SetInterface
        // can cause a STATUS_UNSUCCESSFUL error and a Code 10 error when
        // selecting the alternate interface.
        status = SetPipeInformation();
    }
    RETURN_NTSTATUS_IF_FAILED_MSG(status, "SetPipeInformation failed");

    BuildChannelMap();

    bool notify = false;
    if (previousSampleRate != m_audioStreamPropertySet.AudioProperty.SampleRate)
    {
        WdfWaitLockAcquire(m_asioWaitLock, nullptr);
        if (m_asioBufferObject != nullptr)
        {
            m_asioBufferObject->UpdateCurrentSampleRate();
            notify |= m_asioBufferObject->SetRecDeviceStatus(DeviceStatuses::SampleRateChanged);
        }
        WdfWaitLockRelease(m_asioWaitLock);
    }

    //
    // If clock source changes are implemented, include a check for state changes here.
    // When a change occurs, set `notify` to true.
    //

    if (notify)
    {
        WdfWaitLockAcquire(m_asioWaitLock, nullptr);
        if (m_asioBufferObject != nullptr)
        {
            m_asioBufferObject->SetRecDeviceStatus(DeviceStatuses::ResetRequired);
            m_asioBufferObject->SendNotificationToAsio();
        }
        WdfWaitLockRelease(m_asioWaitLock);
    }
    status = STATUS_SUCCESS;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::CalculateUsbLatency(
    PUAC_USB_LATENCY usbLatency
)
{
    const ULONG classicFramesPerIrp1 = m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp;
    const ULONG classicFramesPerIrp2 = m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp2;
    const ULONG classicFramesPerIrp = m_deviceContext->FramesPerMs > 1 ? classicFramesPerIrp2 : classicFramesPerIrp1;
    const ULONG inBufferOperationOffset = m_audioStreamPropertySet.InternalParameters.InputBufferOperationOffset;
    const ULONG inHubOffset = m_audioStreamPropertySet.InternalParameters.InputHubOffset;
    const ULONG outBufferOperationOffset = m_audioStreamPropertySet.InternalParameters.OutputBufferOperationOffset;
    const ULONG outHubOffset = m_audioStreamPropertySet.InternalParameters.OutputHubOffset;
    const ULONG sampleRate = m_audioStreamPropertySet.AudioProperty.SampleRate;
    const bool  hub = m_deviceContext->HubCount > 1;
    const ULONG inRawOffset = (inBufferOperationOffset & 0x0fffffffUL);
    ULONG       inHardwareMs = 0;
    ULONG       inHubMs = 0;
    const ULONG outRawOffset = (outBufferOperationOffset & 0x0fffffffUL);
    ULONG       outHardwareMs = 0;
    ULONG       outHubMs = 0;

    PAGED_CODE();

    switch ((inBufferOperationOffset & 0x30000000UL) >> 28)
    {
    case 0x00:
        inHubMs = hub ? inHubOffset : 0;
        break;
    case 0x01:
        inHardwareMs = m_deviceContext->LatencyOffsetList->InputBufferOperationOffset;
        inHubMs = hub ? m_deviceContext->LatencyOffsetList->InputHubOffset : 0;
        break;
    case 0x02:
        break;
    case 0x03:
        inHubMs = hub ? m_deviceContext->LatencyOffsetList->InputHubOffset : 0;
        break;
    default:
        break;
    }

    if ((inBufferOperationOffset & 0x40000000UL) != 0)
    {
        usbLatency->InputOffsetFrame = (inHardwareMs + inHubMs) * m_deviceContext->FramesPerMs + (inRawOffset * m_deviceContext->FramesPerMs / 8);
        usbLatency->InputOffsetMs = usbLatency->InputOffsetFrame / m_deviceContext->FramesPerMs;
    }
    else
    {
        usbLatency->InputOffsetMs = inHardwareMs + inHubMs + inRawOffset;
        usbLatency->InputOffsetFrame = usbLatency->InputOffsetMs * m_deviceContext->FramesPerMs;
    }

    switch ((outBufferOperationOffset & 0x30000000UL) >> 28)
    {
    case 0x00:
        outHubMs = hub ? outHubOffset : 0;
        break;
    case 0x01:
        outHardwareMs = m_deviceContext->LatencyOffsetList->OutputBufferOperationOffset;
        outHubMs = hub ? m_deviceContext->LatencyOffsetList->OutputHubOffset : 0;
        break;
    case 0x02:
        break;
    case 0x03:
        outHubMs = hub ? m_deviceContext->LatencyOffsetList->OutputHubOffset : 0;
        break;
    default:
        break;
    }

    if ((outBufferOperationOffset & 0x40000000UL) != 0)
    {
        usbLatency->OutputOffsetFrame = (outHardwareMs + outHubMs) * m_deviceContext->FramesPerMs + (outRawOffset * m_deviceContext->FramesPerMs / 8);
        usbLatency->OutputOffsetMs = usbLatency->OutputOffsetFrame / m_deviceContext->FramesPerMs;
        if (outHardwareMs != 0)
        {
            usbLatency->OutputMinOffsetFrame = (outHubMs + 1) * m_deviceContext->FramesPerMs + (outRawOffset * 8 / m_deviceContext->FramesPerMs);
        }
        else
        {
            usbLatency->OutputMinOffsetFrame = 1;
        }
    }
    else
    {
        usbLatency->OutputOffsetMs = outHardwareMs + outHubMs + outRawOffset;
        usbLatency->OutputOffsetFrame = usbLatency->OutputOffsetMs * m_deviceContext->FramesPerMs;
        if (outHardwareMs != 0)
        {
            usbLatency->OutputMinOffsetFrame = (outHubMs + outRawOffset + 1) * m_deviceContext->FramesPerMs;
        }
        else
        {
            usbLatency->OutputMinOffsetFrame = 1;
        }
    }

    usbLatency->InputDriverBuffer = (ULONG)((double)(sampleRate * (classicFramesPerIrp * m_deviceContext->FramesPerMs + usbLatency->InputOffsetFrame)) / (double)(m_deviceContext->FramesPerMs * 1000));
    usbLatency->OutputDriverBuffer = (ULONG)((double)(sampleRate * usbLatency->OutputOffsetFrame /* - usbLatency->InputOffsetFrame */) / (double)(m_deviceContext->FramesPerMs * 1000));

    if ((inBufferOperationOffset & toULONG(OperationFlags::UseKernelLatency)) != 0)
    {
        usbLatency->InputLatency = usbLatency->InputDriverBuffer;
    }
    else
    {
        usbLatency->InputLatency = (inHardwareMs + inHubMs) * sampleRate / 1000;
    }
    if ((outBufferOperationOffset & toULONG(OperationFlags::UseKernelLatency)) != 0)
    {
        usbLatency->OutputLatency = usbLatency->OutputDriverBuffer;
    }
    else
    {
        usbLatency->OutputLatency = (outHardwareMs + outHubMs) * sampleRate / 1000;
    }

    if (m_deviceContext->Ka6SendInUse.LeadEighths != 0)
    {
        const ULONG lead = m_deviceContext->Ka6SendInUse.LeadEighths;

        usbLatency->OutputOffsetFrame = lead * m_deviceContext->FramesPerMs / 8;
        usbLatency->OutputOffsetMs = usbLatency->OutputOffsetFrame / m_deviceContext->FramesPerMs;
        usbLatency->OutputMinOffsetFrame = 1;
        usbLatency->OutputDriverBuffer = static_cast<ULONG>(static_cast<ULONGLONG>(sampleRate) * (lead + Ka6UnevenPackets(sampleRate, lead)) / 8000);
        usbLatency->OutputLatency = usbLatency->OutputDriverBuffer;
        if (m_deviceContext->Ka6SendInUse.EarlyInput != 0)
        {
            usbLatency->InputDriverBuffer = sampleRate * Ka6EarlyGap(m_deviceContext->Ka6SendInUse.EarlyInput) / 8000;
            usbLatency->InputLatency = usbLatency->InputDriverBuffer;
        }
    }
    else if (m_deviceContext->Ka6SendInUse.Tuning.TransferMs != 0)
    {
        const KA6_SEND_TUNING & send = m_deviceContext->Ka6SendInUse.Tuning;

        // Mixing no longer writes into queued transfers, so it needs no lead over the bus beyond the packet in progress.
        usbLatency->OutputOffsetMs = 1;
        usbLatency->OutputOffsetFrame = m_deviceContext->FramesPerMs;
        usbLatency->OutputMinOffsetFrame = 1;
        usbLatency->OutputDriverBuffer = static_cast<ULONG>(static_cast<ULONGLONG>(sampleRate) * (send.TransferMs * send.Transfers * 1000 + send.ReserveUs) / 1000000);
        usbLatency->OutputLatency = usbLatency->OutputDriverBuffer;
    }

    const ULONG converterDelay = Ka6GetConverterDelay(sampleRate, m_deviceContext->Ka6SendInUse.LeadEighths != 0);
    usbLatency->InputLatency += converterDelay;
    usbLatency->OutputLatency += converterDelay;
    if (Ka6IsFastStart(m_deviceContext->Ka6SendInUse.FastOutput, sampleRate))
    {
        usbLatency->OutputLatency -= Ka6FastStartGain(sampleRate);
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::BuildChannelMap()
{
    PAGED_CODE();

    //
    // bNrChannels comes from the device and can be up to 255, but the channel-name arrays hold UAC_MAX_ASIO_CHANNEL entries.
    //
    m_audioStreamPropertySet.AudioProperty.InputAsioChannels = min(m_audioStreamPropertySet.InputProperty.UsbChannels, (ULONG)UAC_MAX_ASIO_CHANNEL);
    m_audioStreamPropertySet.AudioProperty.OutputAsioChannels = min(m_audioStreamPropertySet.OutputProperty.UsbChannels, (ULONG)UAC_MAX_ASIO_CHANNEL);

    if ((m_audioStreamPropertySet.InputProperty.UsbChannels > UAC_MAX_ASIO_CHANNEL) || (m_audioStreamPropertySet.OutputProperty.UsbChannels > UAC_MAX_ASIO_CHANNEL))
    {
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "USB channels (in %u, out %u) exceed the ASIO channel limit %u; ASIO channels are limited to %u.", m_audioStreamPropertySet.InputProperty.UsbChannels, m_audioStreamPropertySet.OutputProperty.UsbChannels, UAC_MAX_ASIO_CHANNEL, UAC_MAX_ASIO_CHANNEL);
    }

    for (ULONG asioInChannel = 0; asioInChannel < m_audioStreamPropertySet.AudioProperty.InputAsioChannels; asioInChannel++)
    {
        WDFMEMORY memory = nullptr;
        PWSTR     channelName = nullptr;
        NTSTATUS  status = m_deviceContext->UsbAudioConfiguration->GetChannelName(m_audioStreamPropertySet.InputProperty.ChannelNames, asioInChannel, memory, channelName);

        if (NT_SUCCESS(status))
        {
            NTSTATUS copyStatus = RtlStringCchCopyW(m_inputAsioChannelName[asioInChannel], UAC_MAX_CHANNEL_NAME_LENGTH, channelName);
            if (!NT_SUCCESS(copyStatus))
            {
                TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "%!FUNC! channel name [%u] truncated %!STATUS!", asioInChannel, copyStatus);
            }
            WdfObjectDelete(memory);
            memory = nullptr;
            channelName = nullptr;
        }
        else
        {
            NTSTATUS copyStatus = RtlStringCchCopyW(m_inputAsioChannelName[asioInChannel], UAC_MAX_CHANNEL_NAME_LENGTH, m_audioStreamPropertySet.AudioProperty.ProductName);
            if (!NT_SUCCESS(copyStatus))
            {
                TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "%!FUNC! channel name [%u] truncated %!STATUS!", asioInChannel, copyStatus);
            }
        }
    }

    for (ULONG asioOutChannel = 0; asioOutChannel < m_audioStreamPropertySet.AudioProperty.OutputAsioChannels; asioOutChannel++)
    {
        WDFMEMORY memory = nullptr;
        PWSTR     channelName = nullptr;
        NTSTATUS  status = m_deviceContext->UsbAudioConfiguration->GetChannelName(m_audioStreamPropertySet.OutputProperty.ChannelNames, asioOutChannel, memory, channelName);

        if (NT_SUCCESS(status))
        {
            NTSTATUS copyStatus = RtlStringCchCopyW(m_outputAsioChannelName[asioOutChannel], UAC_MAX_CHANNEL_NAME_LENGTH, channelName);
            if (!NT_SUCCESS(copyStatus))
            {
                TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "%!FUNC! channel name [%u] truncated %!STATUS!", asioOutChannel, copyStatus);
            }
            WdfObjectDelete(memory);
            memory = nullptr;
            channelName = nullptr;
        }
        else
        {
            NTSTATUS copyStatus = RtlStringCchCopyW(m_outputAsioChannelName[asioOutChannel], UAC_MAX_CHANNEL_NAME_LENGTH, m_audioStreamPropertySet.AudioProperty.ProductName);
            if (!NT_SUCCESS(copyStatus))
            {
                TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "%!FUNC! channel name [%u] truncated %!STATUS!", asioOutChannel, copyStatus);
            }
        }
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::SelectAlternateInterface(
    IsoDirection direction,
    UCHAR        interfaceNumber,
    UCHAR        alternateSetting
)
{
    NTSTATUS                      status = STATUS_SUCCESS;
    SELECTED_INTERFACE_AND_PIPE & selectedInterfaceAndPipe = (direction == IsoDirection::In) ? m_inputInterfaceAndPipe : (direction == IsoDirection::Out) ? m_outputInterfaceAndPipe
                                                                                                                                                          : m_feedbackInterfaceAndPipe;
    ASSERT(direction != IsoDirection::Feedback);

    _IRQL_limited_to_(PASSIVE_LEVEL);

    PAGED_CODE();

    if (selectedInterfaceAndPipe.SelectedAlternateSetting == alternateSetting)
    {
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "Skipping (already selected) Interface %u, Alternate %u.", interfaceNumber, alternateSetting);
        return STATUS_SUCCESS;
    }

    //
    // Get the interface descriptor for the specified interface number
    // and alternate setting.
    //
    PUSB_CONFIGURATION_DESCRIPTOR configDesc = m_deviceContext->UsbConfigurationDescriptor;
    PUSB_INTERFACE_DESCRIPTOR     interfaceDesc = USBD_ParseConfigurationDescriptorEx(
        configDesc,
        configDesc,
        interfaceNumber,
        alternateSetting,
        -1,
        -1,
        -1
    );

    IF_TRUE_ACTION_JUMP(interfaceDesc == nullptr, status = STATUS_INVALID_PARAMETER, SelectAlternateInterface_Exit);

    WDF_USB_INTERFACE_SELECT_SETTING_PARAMS selectSettingParams;
    UCHAR                                   numberAlternateSettings = 0;
    UCHAR                                   numberConfiguredPipes = 0;
    WDF_OBJECT_ATTRIBUTES                   pipeAttributes;

    if (WdfUsbTargetDeviceGetNumInterfaces(m_deviceContext->UsbDevice) > 0)
    {
        status = RetrieveDeviceInformation(m_deviceContext->Device);
        RETURN_NTSTATUS_IF_FAILED_MSG(status, "RetrieveDeviceInformation failed");
    }
    WDFUSBINTERFACE usbInterface = nullptr;

    UCHAR numInterfaces = WdfUsbTargetDeviceGetNumInterfaces(m_deviceContext->UsbDevice);
    for (UCHAR interfaceIndex = 0; interfaceIndex < numInterfaces; interfaceIndex++)
    {
        if (WdfUsbInterfaceGetInterfaceNumber(m_deviceContext->Pairs[interfaceIndex].UsbInterface) == interfaceNumber)
        {
            usbInterface = m_deviceContext->Pairs[interfaceIndex].UsbInterface;
            break;
        }
    }

    IF_TRUE_ACTION_JUMP(usbInterface == nullptr, status = STATUS_INVALID_PARAMETER, SelectAlternateInterface_Exit);

    numberAlternateSettings = WdfUsbInterfaceGetNumSettings(usbInterface);

    ASSERT(numberAlternateSettings > 0);

    WDF_USB_INTERFACE_SELECT_SETTING_PARAMS_INIT_SETTING(&selectSettingParams, alternateSetting);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&pipeAttributes, PIPE_CONTEXT);

    pipeAttributes.EvtCleanupCallback = USBAudioAcxDriverEvtPipeContextCleanup;

    //
    // If an alternate setting has already been specified, this call
    // will invoke USBAudioAcxDriverEvtPipeContextCleanup() and
    // initialize SELECTED_INTERFACE_AND_PIPE.
    // Therefore, SELECTED_INTERFACE_AND_PIPE should not
    // be used until it has been updated.
    //
    status = WdfUsbInterfaceSelectSetting(usbInterface, &pipeAttributes, &selectSettingParams);

    if (NT_SUCCESS(status))
    {
        numberConfiguredPipes = WdfUsbInterfaceGetNumConfiguredPipes(usbInterface);

        selectedInterfaceAndPipe.UsbInterface = usbInterface;
        selectedInterfaceAndPipe.InterfaceDescriptor = interfaceDesc;
        selectedInterfaceAndPipe.SelectedAlternateSetting = alternateSetting;
        selectedInterfaceAndPipe.NumberConfiguredPipes = numberConfiguredPipes;
        if (numberConfiguredPipes > 0)
        {
            switch (direction)
            {
            case IsoDirection::In:
                selectedInterfaceAndPipe.MaximumTransferSize = m_audioStreamPropertySet.InputProperty.IsoPacketSize * UAC_MAX_CLASSIC_FRAMES_PER_IRP * m_deviceContext->FramesPerMs;
                break;
            case IsoDirection::Out:
                selectedInterfaceAndPipe.MaximumTransferSize = m_audioStreamPropertySet.OutputProperty.IsoPacketSize * UAC_MAX_CLASSIC_FRAMES_PER_IRP * m_deviceContext->FramesPerMs;
                break;
            case IsoDirection::Feedback:
                selectedInterfaceAndPipe.MaximumTransferSize = m_audioStreamPropertySet.OutputProperty.IsoPacketSize * UAC_MAX_CLASSIC_FRAMES_PER_IRP * m_deviceContext->FramesPerMs;
                ASSERT(false);
                break;
            default:
                ASSERT(false);
                break;
            }
        }
    }
SelectAlternateInterface_Exit:
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::SetPipeInformation()
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    bool failed = false;

    if (m_audioStreamPropertySet.OutputProperty.InterfaceNumber != 0)
    {
        status = SelectAlternateInterface(IsoDirection::Out, m_audioStreamPropertySet.OutputProperty.InterfaceNumber, m_audioStreamPropertySet.OutputProperty.AlternateSetting);

        if (NT_SUCCESS(status))
        {
            for (UCHAR pipeIndex = 0; pipeIndex < m_outputInterfaceAndPipe.NumberConfiguredPipes; pipeIndex++)
            {
                WDFUSBPIPE               pipe;
                WDF_USB_PIPE_INFORMATION pipeInfo;

                pipe = WdfUsbInterfaceGetConfiguredPipe(m_outputInterfaceAndPipe.UsbInterface, pipeIndex, nullptr);
                if (pipe != nullptr)
                {
                    WDF_USB_PIPE_INFORMATION_INIT(&pipeInfo);
                    WdfUsbTargetPipeGetInformation(pipe, &pipeInfo);
                    if (pipeInfo.EndpointAddress == m_audioStreamPropertySet.OutputProperty.EndpointNumber)
                    {
                        m_outputInterfaceAndPipe.Pipe = pipe;
                        m_outputInterfaceAndPipe.PipeInfo = pipeInfo;
                        PPIPE_CONTEXT pipeContext = GetPipeContext(pipe);
                        pipeContext->SelectedInterfaceAndPipe = &(m_outputInterfaceAndPipe);
                    }
                    else if (pipeInfo.EndpointAddress == m_audioStreamPropertySet.FeedbackProperty.FeedbackEndpointNumber)
                    {
                        m_feedbackInterfaceAndPipe.InterfaceDescriptor = m_outputInterfaceAndPipe.InterfaceDescriptor;
                        m_feedbackInterfaceAndPipe.UsbInterface = m_outputInterfaceAndPipe.UsbInterface;
                        m_feedbackInterfaceAndPipe.SelectedAlternateSetting = m_outputInterfaceAndPipe.SelectedAlternateSetting;
                        m_feedbackInterfaceAndPipe.NumberConfiguredPipes = m_outputInterfaceAndPipe.NumberConfiguredPipes;
                        // The feedback buffer is allocated from the feedback endpoint's packet size (see ContiguousMemory::Allocate),
                        // so its transfer size must not be taken over from the output pipe. With high-bandwidth output endpoints
                        // (wMaxPacketSize > 1024) the output size exceeds the feedback buffer and the MDL built over it would
                        // describe memory beyond the allocation.
                        m_feedbackInterfaceAndPipe.MaximumTransferSize = pipeInfo.MaximumPacketSize * UAC_MAX_CLASSIC_FRAMES_PER_IRP * m_deviceContext->FramesPerMs;
                        m_feedbackInterfaceAndPipe.Pipe = pipe;
                        m_feedbackInterfaceAndPipe.PipeInfo = pipeInfo;
                        PPIPE_CONTEXT pipeContext = GetPipeContext(pipe);
                        pipeContext->SelectedInterfaceAndPipe = &(m_feedbackInterfaceAndPipe);
                    }
                }
            }
        }
        else
        {
            failed = true;
        }
    }

    if (m_audioStreamPropertySet.InputProperty.InterfaceNumber != 0)
    {
        status = SelectAlternateInterface(IsoDirection::In, m_audioStreamPropertySet.InputProperty.InterfaceNumber, m_audioStreamPropertySet.InputProperty.AlternateSetting);

        if (NT_SUCCESS(status))
        {
            for (UCHAR pipeIndex = 0; pipeIndex < m_inputInterfaceAndPipe.NumberConfiguredPipes; pipeIndex++)
            {
                WDFUSBPIPE               pipe;
                WDF_USB_PIPE_INFORMATION pipeInfo;

                WDF_USB_PIPE_INFORMATION_INIT(&pipeInfo);
                pipe = WdfUsbInterfaceGetConfiguredPipe(m_inputInterfaceAndPipe.UsbInterface, pipeIndex, &pipeInfo);
                if (pipe != nullptr)
                {
                    if (pipeInfo.EndpointAddress == m_audioStreamPropertySet.InputProperty.EndpointNumber)
                    {
                        m_inputInterfaceAndPipe.Pipe = pipe;
                        m_inputInterfaceAndPipe.PipeInfo = pipeInfo;
                        PPIPE_CONTEXT pipeContext = GetPipeContext(pipe);
                        pipeContext->SelectedInterfaceAndPipe = &(m_inputInterfaceAndPipe);
                    }
                }
            }
        }
        else
        {
            failed = true;
        }
    }

    if (failed)
    {
        m_deviceContext->ErrorStatistics->SetBandWidthError();
        status = STATUS_UNSUCCESSFUL;
    }
    else
    {
        m_deviceContext->ErrorStatistics->ClearBandWidthError();
        status = STATUS_SUCCESS;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::StartIsoStream()
{
    NTSTATUS status = STATUS_SUCCESS;
    bool     alreadyStreaming = false;

    PAGED_CODE();

    auto startIsoStreamScope = wil::scope_exit([&]() {
        if (alreadyStreaming)
        {
            // Already streaming: leave the running stream untouched.
            return;
        }

        if (!NT_SUCCESS(status))
        {
            StopIsoStream();
        }
        else
        {
            InterlockedIncrement(&m_startCounterIsoStream);
            WdfWaitLockAcquire(m_asioWaitLock, nullptr);
            // Only a running ASIO client paces the stream. When Windows audio starts the stream
            // while ASIO is stopped, leave the ASIO buffers idle; StartAsioStream marks them ready.
            if ((m_asioBufferObject != nullptr) && (m_startCounterAsio != 0))
            {
                m_asioBufferObject->SetReady();
            }
            WdfWaitLockRelease(m_asioWaitLock);

            NTSTATUS statusTemp = WdfDeviceStopIdle(m_deviceContext->Device, FALSE);
            if (NT_SUCCESS(statusTemp))
            {
                InterlockedExchange(&m_deviceContext->IsIdleStopSucceeded, TRUE);
            }
        }
    });

    if (InterlockedCompareExchange(&m_startCounterIsoStream, 0, 0) != 0)
    {
        alreadyStreaming = true;
        status = STATUS_DEVICE_BUSY;
        return status;
    }

    ASSERT(m_streamObject == nullptr);
    RETURN_NTSTATUS_IF_TRUE_ACTION(m_streamObject != nullptr, status = STATUS_INVALID_DEVICE_STATE, status);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    status = SetPipeInformation();
    RETURN_NTSTATUS_IF_FAILED_MSG(status, "SetPipeInformation failed");

    // The transfer code divides by the block size of each direction it streams.
    RETURN_NTSTATUS_IF_TRUE_ACTION(((m_inputInterfaceAndPipe.Pipe != nullptr) && (m_audioStreamPropertySet.InputProperty.BytesPerBlock == 0)) ||
                                       ((m_outputInterfaceAndPipe.Pipe != nullptr) && (m_audioStreamPropertySet.OutputProperty.BytesPerBlock == 0)),
                                   status = STATUS_INVALID_DEVICE_STATE,
                                   status);

    SELECTED_INTERFACE_AND_PIPE * interfaceAndPipe[] = {
        &m_inputInterfaceAndPipe,
        &m_outputInterfaceAndPipe,
        &m_feedbackInterfaceAndPipe,
    };

    for (ULONG index = 0; index < ARRAYSIZE(interfaceAndPipe); index++)
    {
        if (interfaceAndPipe[index]->MaximumTransferSize != 0)
        {
            if (interfaceAndPipe[index]->Pipe == nullptr)
            {
                status = STATUS_INVALID_DEVICE_STATE;
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Pipe is not set");
                break;
            }
            status = InitializePipeContextForHighSpeedDevice(interfaceAndPipe[index]->Pipe);
            if (!NT_SUCCESS(status))
            {
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "InitializePipeContext failed ");
                break;
            }
            if ((WdfUsbPipeTypeIsochronous != interfaceAndPipe[index]->PipeInfo.PipeType))
            {
                status = STATUS_INVALID_DEVICE_REQUEST;
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Pipe type is not Isochronous");
                break;
            }

            if (interfaceAndPipe[index] == &m_inputInterfaceAndPipe)
            {
                if (WdfUsbTargetPipeIsInEndpoint(interfaceAndPipe[index]->Pipe) == FALSE)
                {
                    status = STATUS_INVALID_PARAMETER;
                    TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Invalid pipe - not an input pipe");
                    break;
                }
            }
            else if (interfaceAndPipe[index] == &m_outputInterfaceAndPipe)
            {
                if (WdfUsbTargetPipeIsOutEndpoint(interfaceAndPipe[index]->Pipe) == FALSE)
                {
                    status = STATUS_INVALID_PARAMETER;
                    TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Invalid pipe - not an output pipe");
                    break;
                }
            }
        }
    }
    RETURN_NTSTATUS_IF_FAILED(status);

    if ((m_outputInterfaceAndPipe.Pipe != nullptr) && (m_inputInterfaceAndPipe.Pipe == nullptr))
    { // output only
        m_streamObject = StreamObject::Create(m_deviceContext, this, StreamStatuses::OutputStable, StreamStatuses::OutputStreaming, (StreamStatuses)(toInt(StreamStatuses::OutputStable) | toInt(StreamStatuses::OutputStreaming)), m_audioStreamPropertySet.InternalParameters.MaxIrpNumber);
    }
    else if ((m_outputInterfaceAndPipe.Pipe == nullptr) && (m_inputInterfaceAndPipe.Pipe != nullptr))
    { // input only
        m_streamObject = StreamObject::Create(m_deviceContext, this, StreamStatuses::InputStable, StreamStatuses::InputStreaming, (StreamStatuses)(toInt(StreamStatuses::InputStable) | toInt(StreamStatuses::InputStreaming)), m_audioStreamPropertySet.InternalParameters.MaxIrpNumber);
    }
    else
    {
        m_streamObject = StreamObject::Create(m_deviceContext, this, StreamStatuses::IoStable, StreamStatuses::IoStreaming, StreamStatuses::IoSteady, m_audioStreamPropertySet.InternalParameters.MaxIrpNumber);
    }

    RETURN_NTSTATUS_IF_TRUE_ACTION(m_streamObject == nullptr, status = STATUS_INSUFFICIENT_RESOURCES, status);

    m_streamObject->ResetNextMeasureFrames(m_audioStreamPropertySet.InputProperty.PacketsPerSec, m_audioStreamPropertySet.OutputProperty.PacketsPerSec);

    // Before measurement, initialize with the nominal sample rate.
    m_audioStreamPropertySet.InputProperty.MeasuredSampleRate = m_audioStreamPropertySet.AudioProperty.SampleRate;
    m_audioStreamPropertySet.OutputProperty.MeasuredSampleRate = m_audioStreamPropertySet.AudioProperty.SampleRate;

    status = m_streamObject->CreateMixingEngineThread(HIGH_PRIORITY, 100);
    RETURN_NTSTATUS_IF_FAILED(status);

    if (m_rtPacketObject != nullptr)
    {
        m_rtPacketObject->ResetInternal(true);
        m_rtPacketObject->ResetInternal(false);
    }

    Ka6ResetSendBuffer(m_deviceContext);
    m_streamObject->SetStartIsoFrame(GetCurrentFrame(m_deviceContext), m_audioStreamPropertySet.InternalParameters.OutputFrameDelay);
    m_streamObject->SetIsoFrameDelay(m_audioStreamPropertySet.InternalParameters.FirstPacketLatency);
    m_streamObject->ResetIsoRequestCompletionTime();
    m_streamObject->SaveStartPCUs();

    for (ULONG i = 0; i < m_audioStreamPropertySet.InternalParameters.MaxIrpNumber; i++)
    {
        // The input shows the speed of the KA6 exactly, so its speed reports are only needed without input. Each would cost an interrupt.
        if ((m_feedbackInterfaceAndPipe.Pipe != nullptr) && (m_inputInterfaceAndPipe.Pipe == nullptr))
        {
            status = StartTransfer(m_streamObject, i, IsoDirection::Feedback);
            RETURN_NTSTATUS_IF_FAILED(status);
        }
        if (m_inputInterfaceAndPipe.Pipe != nullptr)
        {
            status = StartTransfer(m_streamObject, i, IsoDirection::In);
            RETURN_NTSTATUS_IF_FAILED(status);
        }
        if (m_outputInterfaceAndPipe.Pipe != nullptr)
        {
            status = StartTransfer(m_streamObject, i, IsoDirection::Out);
        }
        RETURN_NTSTATUS_IF_FAILED(status);
    }
    m_streamObject->SetMixingEngineThreadReady();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::StartTransfer(
    StreamObject * streamObject,
    ULONG          index,
    IsoDirection   direction
)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG    maxXferSize = 0;
    ULONG    isoPacketSize = 0;
    ULONG    numIsoPackets = 0;
    bool     sent = false;

    PAGED_CODE();

    IF_TRUE_ACTION_JUMP(streamObject == nullptr, status = STATUS_INVALID_PARAMETER, StartTransfer_Exit);
    IF_TRUE_ACTION_JUMP(m_contiguousMemory == nullptr, status = STATUS_INVALID_PARAMETER, StartTransfer_Exit);
    IF_TRUE_ACTION_JUMP(!m_contiguousMemory->IsValid(index, direction), status = STATUS_INVALID_PARAMETER, StartTransfer_Exit);

    switch (direction)
    {
    case IsoDirection::In:
        maxXferSize = m_inputInterfaceAndPipe.MaximumTransferSize;
        isoPacketSize = m_inputInterfaceAndPipe.PipeInfo.MaximumPacketSize;
        numIsoPackets = m_audioStreamPropertySet.ClassicFramesPerIrp * m_deviceContext->FramesPerMs;
        numIsoPackets >>= (m_inputInterfaceAndPipe.PipeInfo.Interval - 1);
        if (numIsoPackets > 128)
        { // Ensure the number of packets is within the WDK limit.
            numIsoPackets = 128;
            maxXferSize = isoPacketSize * numIsoPackets;
        }
        break;
    case IsoDirection::Out:
        maxXferSize = m_outputInterfaceAndPipe.MaximumTransferSize;
        // isoPacketSize is not used.
        isoPacketSize = m_outputInterfaceAndPipe.PipeInfo.MaximumPacketSize;
        numIsoPackets = m_audioStreamPropertySet.ClassicFramesPerIrp * m_deviceContext->FramesPerMs;
        numIsoPackets >>= (m_outputInterfaceAndPipe.PipeInfo.Interval - 1);
        break;
    case IsoDirection::Feedback:
        maxXferSize = m_feedbackInterfaceAndPipe.MaximumTransferSize;
        isoPacketSize = m_feedbackInterfaceAndPipe.PipeInfo.MaximumPacketSize;
        numIsoPackets = m_audioStreamPropertySet.ClassicFramesPerIrp * m_deviceContext->FramesPerMs;
        numIsoPackets >>= (m_audioStreamPropertySet.FeedbackProperty.FeedbackInterval - 1);
        break;
    default:
        ASSERT(false);
        break;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "num packets = %u, Classic frames per irp = %u, frames per ms = %u", numIsoPackets, m_audioStreamPropertySet.ClassicFramesPerIrp, m_deviceContext->FramesPerMs);

    // The data buffer MDL is built over maxXferSize bytes, so it must never exceed the memory allocated for this
    // direction. If the pipe and packet sizes are inconsistent, fail the stream start instead of describing memory
    // past the end of the buffer.
    if (maxXferSize > m_contiguousMemory->GetSize(direction))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "maxXferSize %u exceeds buffer size %u (direction %u), stream start rejected", maxXferSize, m_contiguousMemory->GetSize(direction), static_cast<ULONG>(direction));
        status = STATUS_INVALID_BUFFER_SIZE;
        goto StartTransfer_Exit;
    }

    TransferObject * transferObject = streamObject->GetTransferObject(index, direction);
    IF_TRUE_ACTION_JUMP(transferObject != nullptr, status = STATUS_INVALID_DEVICE_STATE, StartTransfer_Exit);

    transferObject = TransferObject::Create(m_deviceContext, this, streamObject, index, direction);
    IF_TRUE_ACTION_JUMP(transferObject == nullptr, status = STATUS_INSUFFICIENT_RESOURCES, StartTransfer_Exit);

    status = transferObject->AttachDataBuffer(m_contiguousMemory->GetDataBuffer(index, direction), numIsoPackets, isoPacketSize, maxXferSize);
    if (!NT_SUCCESS(status))
    {
        transferObject->Release();
        RETURN_NTSTATUS_IF_FAILED_MSG(status, "AttachDataBuffer failed");
    }

    streamObject->SetTransferObject(index, direction, transferObject);

    transferObject->Reset();

    status = InitializeIsoUrb(streamObject, transferObject, numIsoPackets);
    RETURN_NTSTATUS_IF_FAILED_MSG(status, "InitializeIsoUrb failed");
    if (direction == IsoDirection::Out)
    {
        //
        // Advance half a screen as the initial transfer position. If
        // playback starts late, reconsider this position.
        //
        m_rtPacketObject->FeedOutputWriteBytes(numIsoPackets * isoPacketSize / 2);
    }

    status = transferObject->SendIsochronousRequest(direction, USBAudioAcxDriverEvtIsoRequestCompletionRoutine, false, sent);
    RETURN_NTSTATUS_IF_FAILED_MSG(status, "SendIsochronousRequest failed");

StartTransfer_Exit:

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
    return status;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::InitializeIsoUrb(
    StreamObject *   streamObject,
    TransferObject * transferObject,
    ULONG            numPackets
)
{
    const IsoDirection                  direction = transferObject->GetDirection();
    const SELECTED_INTERFACE_AND_PIPE & interfaceAndPipe = (direction == IsoDirection::In) ? m_inputInterfaceAndPipe : (direction == IsoDirection::Out) ? m_outputInterfaceAndPipe : m_feedbackInterfaceAndPipe;

    const ULONG startFrame = streamObject->GetStartFrame(direction, numPackets);
    return transferObject->SetUrbIsochronousParameters(startFrame, interfaceAndPipe.Pipe, streamObject->IsIoSteady());
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::ProcessTransferIn(
    StreamObject *   streamObject,
    TransferObject * transferObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    USBD_STATUS usbdStatus = transferObject->GetUSBDStatus();
    if (!USBD_SUCCESS(usbdStatus))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "in frame %u : urb failed with status %08x", transferObject->GetStartFrame(), usbdStatus);
    }

    // While the stream starts, empty packets are normal.
    if (streamObject->Ka6IsSteady())
    {
        transferObject->Ka6FillLostPackets();
    }

    ULONG transferredBytesInThisIrp = 0;
    ULONG invalidPacket = 0;
    status = transferObject->UpdateTransferredBytesInThisIrp(transferredBytesInThisIrp, &invalidPacket);
    ULONG transferredSamplesInThisIrp = transferredBytesInThisIrp / m_audioStreamPropertySet.InputProperty.BytesPerBlock;

    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Input irp at index %d failed (%!STATUS!), but will be reused.", transferObject->GetIndex(), status);
        status = STATUS_SUCCESS;
    }

    if (NT_SUCCESS(status))
    {
        // The mixing thread reads the lengths as soon as the packets count as completed.
        transferObject->RecordIsoPacketLength();

        // Update the number of completed packets recorded in the streamObject
        streamObject->UpdateCompletedPacket(TRUE, transferObject->GetIndex(), transferObject->GetNumberOfPacketsInThisIrp());
    }

    // Determine if the input is stable
    if (streamObject->CheckInputStability(transferObject->GetIndex(), transferObject->GetNumberOfPacketsInThisIrp(), transferredBytesInThisIrp, invalidPacket))
    {
        streamObject->SetInputStreaming();
    }

    transferObject->UpdatePositionsIn(transferredSamplesInThisIrp);

    transferObject->CompensateNonFeedbackOutput(transferredSamplesInThisIrp);

    return status;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::ProcessTransferOut(
    StreamObject *   streamObject,
    TransferObject * transferObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    USBD_STATUS usbdStatus = transferObject->GetUSBDStatus();
    if (!USBD_SUCCESS(usbdStatus))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "out frame %u : urb failed with status %08x", transferObject->GetStartFrame(), usbdStatus);
    }

    ULONG transferredBytesInThisIrp = 0;

    status = transferObject->UpdateTransferredBytesInThisIrp(transferredBytesInThisIrp, nullptr);

    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Output irp at index %d failed (%!STATUS!), but will be reused.", transferObject->GetIndex(), status);
        status = STATUS_SUCCESS;
    }

    if (NT_SUCCESS(status))
    {
        // Determine whether the input is stable. Update the
        // number of completed packets recorded in the
        // streamObject.
        streamObject->UpdateCompletedPacket(FALSE, transferObject->GetIndex(), transferObject->GetNumberOfPacketsInThisIrp());
        streamObject->SetOutputStable();
    }

    return status;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::ProcessTransferFeedback(
    StreamObject *   streamObject,
    TransferObject * transferObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    USBD_STATUS usbdStatus = transferObject->GetUSBDStatus();
    if (!USBD_SUCCESS(usbdStatus))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "feedback frame %u : urb failed with status %08x", transferObject->GetStartFrame(), usbdStatus);
    }

    ULONG transferredBytesInThisIrp = 0;
    ULONG feedbackSum = 0;
    ULONG validFeedback = 0;

    status = transferObject->UpdateTransferredBytesInThisIrp(transferredBytesInThisIrp, nullptr);

    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "Feedback irp at index %d failed (%!STATUS!), but will be reused.", transferObject->GetIndex(), status);
        status = STATUS_SUCCESS;
    }

    if (NT_SUCCESS(status))
    {
        feedbackSum = transferObject->GetFeedbackSum(validFeedback);

        ULONG lastFeedbackSize = streamObject->UpdatePositionsFeedback(transferObject, feedbackSum, validFeedback);

        transferObject->CompensateNonFeedbackOutput(lastFeedbackSize);
    }

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StopIsoStream()
{
    NTSTATUS status = STATUS_SUCCESS;
    PAGED_CODE();

    InterlockedExchange(&m_startCounterIsoStream, 0);
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    // cancel irp
    if (m_streamObject != nullptr)
    {
        m_streamObject->TerminateMixingEngineThread();

        status = m_streamObject->CancelRequestAll();

        AbortPipes(IsoDirection::In);
        AbortPipes(IsoDirection::Feedback);
        AbortPipes(IsoDirection::Out);

        const bool     isIdle = (m_streamObject->WaitForPendingRequests() != STATUS_IO_TIMEOUT);
        StreamObject * streamObject = Ka6DetachStream();
        if (isIdle)
        {
            streamObject->Release();
        }

        if (m_audioStreamPropertySet.OutputProperty.InterfaceNumber != 0)
        {
            SelectAlternateInterface(IsoDirection::Out, m_audioStreamPropertySet.OutputProperty.InterfaceNumber, 0);
        }
        if (m_audioStreamPropertySet.InputProperty.InterfaceNumber != 0)
        {
            SelectAlternateInterface(IsoDirection::In, m_audioStreamPropertySet.InputProperty.InterfaceNumber, 0);
        }
        if (InterlockedCompareExchange(&m_deviceContext->IsIdleStopSucceeded, FALSE, TRUE) == TRUE)
        {
            WdfDeviceResumeIdle(m_deviceContext->Device);
        }
    }
    if (m_contiguousMemory != nullptr)
    {
        m_contiguousMemory->Clear();
    }

    if (m_deviceContext->ErrorStatistics != nullptr)
    {
        m_deviceContext->ErrorStatistics->Report();
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
    return status;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::SetTerminateStream()
{
    // Called without the stream wait lock, so StopIsoStream may be deleting the stream right now.
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_ka6StreamPointerLock, &oldIrql);
    if (m_streamObject != nullptr)
    {
        m_streamObject->SetTerminateStream();
    }
    KeReleaseSpinLock(&m_ka6StreamPointerLock, oldIrql);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
StreamObject * AudioIsochronousEngine::Ka6DetachStream()
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_ka6StreamPointerLock, &oldIrql);
    StreamObject * streamObject = m_streamObject;
    m_streamObject = nullptr;
    KeReleaseSpinLock(&m_ka6StreamPointerLock, oldIrql);
    return streamObject;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::SetAccessible(
    bool accessible
)
{
    m_audioStreamPropertySet.AudioProperty.IsAccessible = accessible ? TRUE : FALSE;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
bool AudioIsochronousEngine::IsoRequestCompletionRoutine(
    PWDF_REQUEST_COMPLETION_PARAMS completionParams,
    StreamObject *                 streamObject,
    TransferObject *               transferObject
)
{
    NTSTATUS    status = STATUS_SUCCESS;
    USBD_STATUS usbdStatus = STATUS_SUCCESS;
    ULONGLONG   currentTimeUs = 0ULL;
    ULONGLONG   qpcPosition = 0ULL;
    bool        resent = false;

    ASSERT(streamObject != nullptr);
    ASSERT(transferObject != nullptr);

    currentTimeUs = USBAudioAcxDriverStreamGetCurrentTimeUs(m_deviceContext, &qpcPosition);

    status = completionParams->IoStatus.Status;
    if (!NT_SUCCESS(status) && (status != STATUS_CANCELLED))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "frame %u : %s completion failed with status %!STATUS!", transferObject->GetStartFrame(), GetDirectionString(transferObject->GetDirection()), status);
    }

    usbdStatus = transferObject->GetUSBDStatus();
    if (!USBD_SUCCESS(usbdStatus) && (usbdStatus != USBD_STATUS_CANCELED))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "frame %u : %s urb failed with status %08x", transferObject->GetStartFrame(), GetDirectionString(transferObject->GetDirection()), usbdStatus);
        m_deviceContext->ErrorStatistics->LogErrorOccurrence(ErrorStatus::UrbFailed, usbdStatus);
        if (status != STATUS_NO_SUCH_DEVICE) // STATUS_NO_SUCH_DEVICE: surprise remove
        {
            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "irp at index %d failed (%!STATUS!), but will be reused.", transferObject->GetIndex(), status);
            // Transfers that all fail at once would be sent again without end. Give up on them and restart the stream instead.
            if (!streamObject->Ka6CountFailure())
            {
                usbdStatus = USBD_STATUS_SUCCESS;
                status = STATUS_SUCCESS;
            }
        }
    }
    else if (USBD_SUCCESS(usbdStatus))
    {
        streamObject->Ka6ClearFailures();
    }
    const bool isDeviceGone = (status == STATUS_NO_SUCH_DEVICE) || (status == STATUS_CANCELLED);

    if (transferObject != nullptr)
    {
        ULONGLONG periodUs = 0ULL;
        ULONGLONG periodQPC = 0ULL;

        streamObject->CompleteRequest(transferObject->GetDirection(), currentTimeUs, qpcPosition, periodUs, periodQPC);
        transferObject->CompleteRequest(qpcPosition, periodQPC);
    }

    const bool isCurrentStream = (streamObject == m_streamObject);

    if (NT_SUCCESS(status) && USBD_SUCCESS(usbdStatus) && (m_startCounterIsoStream != 0) && isCurrentStream)
    {
        if (!streamObject->IsTerminateStream())
        {
            switch (transferObject->GetDirection())
            {
            case IsoDirection::In:
                status = ProcessTransferIn(streamObject, transferObject);
                break;
            case IsoDirection::Out:
                status = ProcessTransferOut(streamObject, transferObject);
                break;
            case IsoDirection::Feedback:
                status = ProcessTransferFeedback(streamObject, transferObject);
                break;
            default:
                break;
            }
            if (!NT_SUCCESS(status))
            {
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%s transfer could not be processed, %!STATUS!", GetDirectionString(transferObject->GetDirection()), status);
                goto IsoRequestCompletionRoutine_Exit;
            }
            if (transferObject->GetDirection() == IsoDirection::Out)
            {
                streamObject->SetOutputStreaming(transferObject->GetIndex());
            }
            if (transferObject->GetDirection() != IsoDirection::Feedback)
            {
                streamObject->Ka6WakeWhenBothDone();
            }

            // The processing above reads the URB, so the request is made ready to be sent again only now.
            transferObject->Ka6ReuseRequest();
            status = InitializeIsoUrb(streamObject, transferObject, transferObject->GetNumPackets());
            if (!NT_SUCCESS(status))
            {
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%s transfer could not be prepared, %!STATUS!", GetDirectionString(transferObject->GetDirection()), status);
                goto IsoRequestCompletionRoutine_Exit;
            }

            status = transferObject->SendIsochronousRequest(transferObject->GetDirection(), USBAudioAcxDriverEvtIsoRequestCompletionRoutine, true, resent);
            if (!NT_SUCCESS(status))
            {
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "SendIsochronousRequest failed %!STATUS!", status);

                goto IsoRequestCompletionRoutine_Exit;
            }
        }
        else
        {
            status = transferObject->FreeRequest();
            if (!NT_SUCCESS(status))
            {
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "FreeRequest failed %!STATUS!", status);

                goto IsoRequestCompletionRoutine_Exit;
            }
        }
    }
    else
    {
        //
        // Canceled (StopIsoStream), failed, or not streaming, or stale stream (StopIsoStream timed out): do not re-send.
        // The completion path owns the request, so delete it here.
        //
        status = transferObject->FreeRequest();
        if (!NT_SUCCESS(status))
        {
            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "FreeRequest failed %!STATUS!", status);
        }
    }

IsoRequestCompletionRoutine_Exit:

    // Without this transfer the stream would go on with a hole in it. The worker thread starts it again.
    if (!resent && !isDeviceGone && isCurrentStream && (m_startCounterIsoStream != 0) && !streamObject->IsTerminateStream())
    {
        streamObject->Ka6SetFailed();
        Ka6RequestClockCheck(m_deviceContext, KA6_CLOCK_CHECK_STREAM_FAILED);
    }

    // After a resend the objects may be gone already, so only local variables may be used here.

    return resent;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::AbortPipes(
    IsoDirection direction
)
/*++

Routine Description

    sends an abort pipe request on all open pipes.

Arguments:

    device - Handle to a framework device

Return Value:

    NT status value

--*/
{
    ULONG    count;
    NTSTATUS status;

    PAGED_CODE();

    //
    // initialize variables
    //

    SELECTED_INTERFACE_AND_PIPE & selectedInterfaceAndPipe = (direction == IsoDirection::In) ? m_inputInterfaceAndPipe : (direction == IsoDirection::Out) ? m_outputInterfaceAndPipe
                                                                                                                                                          : m_feedbackInterfaceAndPipe;

    count = selectedInterfaceAndPipe.NumberConfiguredPipes;

    if (selectedInterfaceAndPipe.UsbInterface != nullptr)
    {
        for (UCHAR pipeIndex = 0; pipeIndex < count; pipeIndex++)
        {
            WDFUSBPIPE pipe;
            pipe = WdfUsbInterfaceGetConfiguredPipe(selectedInterfaceAndPipe.UsbInterface, pipeIndex, nullptr);

            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "Aborting open pipe %d", pipeIndex);

            status = WdfUsbTargetPipeAbortSynchronously(pipe,
                                                        WDF_NO_HANDLE, // WDFREQUEST
                                                        nullptr);      // PWDF_REQUEST_SEND_OPTIONS

            if (!NT_SUCCESS(status))
            {
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed WdfUsbTargetPipeAbortSynchronously failed %!STATUS!", status);
                break;
            }
        }
    }

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::InitializePipeContextForHighSpeedDevice(
    WDFUSBPIPE pipe
)
/*++

Routine Description

    This function validates all the isoch related fields in the endpoint descriptor
    to make sure it's in conformance with the spec and Microsoft core stack
    implementation and initializes the pipe context.

    The TransferSizePerMicroframe and TransferSizePerFrame values will be
    used in the I/O path to do read and write transfers.

Return Value:

    NT status value

--*/
{
    WDF_USB_PIPE_INFORMATION pipeInfo;
    PPIPE_CONTEXT            pipeContext;

    PAGED_CODE();

    WDF_USB_PIPE_INFORMATION_INIT(&pipeInfo);
    WdfUsbTargetPipeGetInformation(pipe, &pipeInfo);

    //
    // We use the pipe context only for isoch endpoints.
    //
    if ((WdfUsbPipeTypeIsochronous != pipeInfo.PipeType))
    {
        return STATUS_SUCCESS;
    }

    pipeContext = GetPipeContext(pipe);

    if (pipeInfo.MaximumPacketSize == 0)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed. MaximumPacketSize in the pipeInfo is invalid (zero)");
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Universal Serial Bus Specification Revision 2.0 5.6.3 Isochronous Transfer
    // Packet Size Constraints: High-speed endpoints are allowed up to 1024-byte data
    // payloads per microframe and allowed up to a maximum of 3 transactions per microframe.
    //
    // For highspeed isoch endpoints, bits 12-11 of wMaxPacketSize in the endpoint descriptor
    // specify the number of additional transactions oppurtunities per microframe.
    // 00 - None (1 transaction per microframe)
    // 01 - 1 additional (2 per microframe)
    // 10 - 2 additional (3 per microframe)
    // 11 - Reserved.
    //
    // Note: MaximumPacketSize of WDF_USB_PIPE_INFORMATION is already adjusted to include
    // additional transactions if it is a high bandwidth pipe.
    //

    if (pipeInfo.MaximumPacketSize > 1024 * 3)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed. MaximumPacketSize in the endpoint descriptor is invalid (>1024*3)");
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Microsoft USB stack only supports bInterval value of 1, 2, 3 and 4 (or polling period of 1, 2, 4 and 8).
    //
    if (pipeInfo.Interval == 0 || pipeInfo.Interval > 4)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed. bInterval value %u in pipeInfo is invalid (0 or > 4)", pipeInfo.Interval);
        return STATUS_INVALID_PARAMETER;
    }

    pipeContext->TransferSizePerMicroframe = pipeInfo.MaximumPacketSize;

    //
    // For high-speed isochronous endpoints, the bInterval value is used
    // as the exponent for a 2^(bInterval-1) value expressed in
    // microframes; e.g., a bInterval of 4 means a period of 8 (2^(4-1))
    // microframes. The bInterval value must be from 1 to 16.  NOTE: The
    // USBPORT.SYS driver only supports high-speed isochronous bInterval
    // values of {1, 2, 3, 4}.
    //
    switch (pipeInfo.Interval)
    {
    case 1:
        //
        // Transfer period is every microframe (8 times a frame).
        //
        pipeContext->TransferSizePerFrame = pipeContext->TransferSizePerMicroframe * 8;
        break;

    case 2:
        //
        // Transfer period is every 2 microframes (4 times a frame).
        //
        pipeContext->TransferSizePerFrame = pipeContext->TransferSizePerMicroframe * 4;
        break;

    case 3:
        //
        // Transfer period is every 4 microframes (2 times a frame).
        //
        pipeContext->TransferSizePerFrame = pipeContext->TransferSizePerMicroframe * 2;
        break;

    case 4:
        //
        // Transfer period is every 8 microframes (1 times a frame).
        //
        pipeContext->TransferSizePerFrame = pipeContext->TransferSizePerMicroframe;
        break;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "MaxPacketSize = %d, bInterval = %d", pipeInfo.MaximumPacketSize, pipeInfo.Interval);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "TransferSizePerFrame = %d, TransferSizePerMicroframe = %d", pipeContext->TransferSizePerFrame, pipeContext->TransferSizePerMicroframe);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::SetMeasuredSampleRate(
    bool  isInput,
    ULONG measuredSampleRate
)
{
    if (isInput)
    {
        m_audioStreamPropertySet.InputProperty.MeasuredSampleRate = measuredSampleRate;
    }
    else
    {
        m_audioStreamPropertySet.OutputProperty.MeasuredSampleRate = measuredSampleRate;
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::SetAsioBufferPeriod(
    ULONG bufferPeriod
)
{
    PAGED_CODE();

    m_audioStreamPropertySet.AudioProperty.AsioBufferPeriod = bufferPeriod;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::SetAsioDriverVersion(
    ULONG asioDriverVersion
)
{
    PAGED_CODE();

    m_audioStreamPropertySet.AudioProperty.AsioDriverVersion = asioDriverVersion;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::GetChannelName(
    bool        isInput,
    ULONG       channel,
    WDFMEMORY & memory,
    PWSTR &     channelName
)
{
    NTSTATUS status = STATUS_NOT_SUPPORTED;

    PAGED_CODE();

    if (isInput)
    {
        if (m_audioStreamPropertySet.InputProperty.ChannelNames != USBAudioConfiguration::InvalidString)
        {
            status = m_deviceContext->UsbAudioConfiguration->GetChannelName(m_audioStreamPropertySet.InputProperty.ChannelNames, channel, memory, channelName);
        }
    }
    else
    {
        if (m_audioStreamPropertySet.OutputProperty.ChannelNames != USBAudioConfiguration::InvalidString)
        {
            status = m_deviceContext->UsbAudioConfiguration->GetChannelName(m_audioStreamPropertySet.OutputProperty.ChannelNames, channel, memory, channelName);
        }
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::GetStereoChannelName(
    bool        isInput,
    ULONG       channel,
    WDFMEMORY & memory,
    PWSTR &     channelName
)
{
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    UCHAR    channelNames = USBAudioConfiguration::InvalidString;

    PAGED_CODE();

    if (isInput)
    {
        channelNames = m_audioStreamPropertySet.InputProperty.ChannelNames;
    }
    else
    {
        channelNames = m_audioStreamPropertySet.OutputProperty.ChannelNames;
    }

    if (channelNames != USBAudioConfiguration::InvalidString)
    {
        status = m_deviceContext->UsbAudioConfiguration->GetStereoChannelName(channelNames, channel, memory, channelName);
    }

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::GetCurrentDataFormat(
    bool            isInput,
    ACXDATAFORMAT & dataFormat
)
{
    KSDATAFORMAT_WAVEFORMATEXTENSIBLE waveFormat;

    PAGED_CODE();

    ASSERT(m_deviceContext->Device != nullptr);

    dataFormat = nullptr;

    ACXCIRCUIT circuit = isInput ? m_captureCircuit : m_renderCircuit;
    ASSERT(circuit != nullptr);

    Ka6BuildWaveFormat(m_audioStreamPropertySet.AudioProperty.SampleRate, Layout.Channels, waveFormat);

    return AllocateFormat(&waveFormat, circuit, m_deviceContext->Device, &dataFormat);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::AddStaticRender(
    WDFDEVICE    device,
    const GUID * componentGuid,
    ULONG        index
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    DECLARE_UNICODE_STRING_SIZE(circuitName, CIRCUITNAMELENGTH);

    //
    // For devices whose sample rate cannot be changed from the PC side,
    // include the current sample rate in the ACXCIRCUIT friendly name so
    // that the default format follows sample-rate changes made on the
    // device side.
    //
    if (m_usbAudioStreamInterfaceGroup->CanSetSampleFrequency())
    {
        RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringPrintf(&circuitName, RENDERCIRCUITNAME, index));
    }
    else
    {
        ULONG sampleRate = 0;

        RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->GetCurrentSampleFrequency(sampleRate));

        RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringPrintf(&circuitName, RENDERCIRCUITNAME_SAMPLERATE, index, sampleRate));
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "render device name = %wZ", &circuitName);
    status = CodecR_AddStaticRender(device, componentGuid, &circuitName, this);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::AddRenderCircuit(
    WDFDEVICE device
)
{
    NTSTATUS status = STATUS_SUCCESS;
    PAGED_CODE();

    if (m_renderCircuit != nullptr)
    {
        status = AcxDeviceAddCircuit(device, m_renderCircuit);
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::RemoveRenderCircuit(
    WDFDEVICE device
)
{
    NTSTATUS status = STATUS_SUCCESS;
    PAGED_CODE();

    if (m_renderCircuit != nullptr)
    {
        status = AcxDeviceRemoveCircuit(device, m_renderCircuit);
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::SetRenderCircuit(
    ACXCIRCUIT renderCircuit
)
{
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    PAGED_CODE();

    if (m_renderCircuit == nullptr)
    {
        m_renderCircuit = renderCircuit;
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::AddStaticCapture(
    WDFDEVICE    device,
    const GUID * componentGuid,
    const GUID * micCustomName,
    ULONG        index
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    DECLARE_UNICODE_STRING_SIZE(circuitName, CIRCUITNAMELENGTH);

    //
    // For devices whose sample rate cannot be changed from the PC side,
    // include the current sample rate in the ACXCIRCUIT friendly name so
    // that the default format follows sample-rate changes made on the
    // device side.
    //
    if (m_usbAudioStreamInterfaceGroup->CanSetSampleFrequency())
    {
        RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringPrintf(&circuitName, CAPTURECIRCUITNAME, index));
    }
    else
    {
        ULONG sampleRate = 0;

        RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->GetCurrentSampleFrequency(sampleRate));

        RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringPrintf(&circuitName, CAPTURECIRCUITNAME_SAMPLERATE, index, sampleRate));
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "capture device name = %wZ", &circuitName);
    status = CodecC_AddStaticCapture(device, componentGuid, micCustomName, &circuitName, this);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::AddCaptureCircuit(
    WDFDEVICE device
)
{
    NTSTATUS status = STATUS_SUCCESS;
    PAGED_CODE();

    if (m_captureCircuit != nullptr)
    {
        status = AcxDeviceAddCircuit(device, m_captureCircuit);
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::RemoveCaptureCircuit(
    WDFDEVICE device
)
{
    NTSTATUS status = STATUS_SUCCESS;
    PAGED_CODE();

    if (m_captureCircuit != nullptr)
    {
        status = AcxDeviceRemoveCircuit(device, m_captureCircuit);
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::SetCaptureCircuit(
    ACXCIRCUIT captureCircuit
)
{
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    PAGED_CODE();

    if (m_captureCircuit == nullptr)
    {
        m_captureCircuit = captureCircuit;
    }

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::D0Entry()
{
    SetAccessible(true);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::D0Exit()
{
    SetAccessible(false);
    SetTerminateStream();

    AcquireStreamWaitLock();
    if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
    {
        AcquireAsioWaitLock();
        if (m_asioBufferObject != nullptr)
        {
            m_asioBufferObject->Clear();
        }
        ReleaseAsioWaitLock();

        if (m_contiguousMemory != nullptr)
        {
            m_contiguousMemory->Clear();
        }
        TraceEvents(TRACE_LEVEL_INFORMATION, FLAG_POWER, "Stop USB isochronous transfer.");

        StopIsoStream();

        InterlockedExchange(&m_startCounterAsio, 0);
        InterlockedExchange(&m_startCounterWdmAudio, 0);
    }
    ReleaseStreamWaitLock();
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamPrepareHardware(
    bool            isInput,
    ULONG           deviceIndex,
    CStreamEngine * streamEngine
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    auto prepareHardwareScope = wil::scope_exit([&]() {
        ReleaseStreamEngineWaitLock();
    });

    AcquireStreamEngineWaitLock();
    if (isInput)
    {
        RETURN_NTSTATUS_IF_TRUE(m_captureStreamEngine == nullptr, STATUS_UNSUCCESSFUL);
        RETURN_NTSTATUS_IF_TRUE(deviceIndex >= m_numOfInputDevices, STATUS_INVALID_PARAMETER);
        RETURN_NTSTATUS_IF_TRUE(m_captureStreamEngine[deviceIndex] != nullptr, STATUS_UNSUCCESSFUL);
        m_captureStreamEngine[deviceIndex] = streamEngine;
    }
    else
    {
        RETURN_NTSTATUS_IF_TRUE(m_renderStreamEngine == nullptr, STATUS_UNSUCCESSFUL);
        RETURN_NTSTATUS_IF_TRUE(deviceIndex >= m_numOfOutputDevices, STATUS_INVALID_PARAMETER);
        RETURN_NTSTATUS_IF_TRUE(m_renderStreamEngine[deviceIndex] != nullptr, STATUS_UNSUCCESSFUL);
        m_renderStreamEngine[deviceIndex] = streamEngine;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamReleaseHardware(
    bool            isInput,
    ULONG           deviceIndex,
    CStreamEngine * streamEngine
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    auto releaseHardwareScope = wil::scope_exit([&]() {
        ReleaseStreamEngineWaitLock();
    });

    //
    // Clear the slot only if it holds the caller's stream engine. A second stream on the same endpoint
    // fails before it takes the slot, and its cleanup must not detach the stream that is running.
    //
    AcquireStreamEngineWaitLock();
    if (isInput)
    {
        RETURN_NTSTATUS_IF_TRUE(m_captureStreamEngine == nullptr, STATUS_UNSUCCESSFUL);
        RETURN_NTSTATUS_IF_TRUE(deviceIndex >= m_numOfInputDevices, STATUS_INVALID_PARAMETER);
        if (m_captureStreamEngine[deviceIndex] == streamEngine)
        {
            m_captureStreamEngine[deviceIndex] = nullptr;
        }
    }
    else
    {
        RETURN_NTSTATUS_IF_TRUE(m_renderStreamEngine == nullptr, STATUS_UNSUCCESSFUL);
        RETURN_NTSTATUS_IF_TRUE(deviceIndex >= m_numOfOutputDevices, STATUS_INVALID_PARAMETER);
        if (m_renderStreamEngine[deviceIndex] == streamEngine)
        {
            m_renderStreamEngine[deviceIndex] = nullptr;
        }
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::IsCurrentDataFormatLocked(
    ACXDATAFORMAT dataFormat,
    bool &        isMatched
)
{
    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    isMatched = false;

    // Refused here, before the caller stops anything.
    const GUID subFormat = AcxDataFormatGetSubFormat(dataFormat);
    RETURN_NTSTATUS_IF_TRUE(!IsEqualGUIDAligned(subFormat, KSDATAFORMAT_SUBTYPE_PCM), STATUS_NOT_SUPPORTED);
    RETURN_NTSTATUS_IF_TRUE((AcxDataFormatGetBitsPerSample(dataFormat) != (Layout.BytesPerSample * 8)) || (AcxDataFormatGetValidBitsPerSample(dataFormat) != Layout.ValidBitsPerSample), STATUS_NOT_SUPPORTED);

    isMatched = (m_audioStreamPropertySet.AudioProperty.SampleRate == AcxDataFormatGetSampleRate(dataFormat));

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamSetDataFormat(
    bool          isInput,
    ULONG         deviceIndex,
    ACXDATAFORMAT dataFormat
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    AcquireStreamWaitLock();

    if (m_rtPacketObject != nullptr)
    {
        ACXDATAFORMAT inputDataFormatBeforeChange = nullptr;
        ACXDATAFORMAT outputDataFormatBeforeChange = nullptr;
        ACXDATAFORMAT inputDataFormatAfterChange = nullptr;
        ACXDATAFORMAT outputDataFormatAfterChange = nullptr;

        auto deleteDataFormatsScope = wil::scope_exit([&]() {
            ACXDATAFORMAT * dataFormats[] = {
                &inputDataFormatBeforeChange,
                &outputDataFormatBeforeChange,
                &inputDataFormatAfterChange,
                &outputDataFormatAfterChange,
            };

            for (ACXDATAFORMAT * dataFormat : dataFormats)
            {
                if (*dataFormat != nullptr)
                {
                    WdfObjectDelete(*dataFormat);
                    *dataFormat = nullptr;
                }
            }
        });

        status = GetCurrentDataFormat(true, inputDataFormatBeforeChange);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        status = GetCurrentDataFormat(false, outputDataFormatBeforeChange);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        bool isMatched = false;

        status = IsCurrentDataFormatLocked(dataFormat, isMatched);

        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        const ULONG requestedRate = AcxDataFormatGetSampleRate(dataFormat);
        const bool  isStaleRate = (m_ka6PreviousRate != 0) && (requestedRate == m_ka6PreviousRate) &&
                                 (requestedRate != m_audioStreamPropertySet.AudioProperty.SampleRate) &&
                                 ((KeQueryInterruptTime() - m_ka6RateChangedAt) < KA6_STALE_RATE_TIME);

        if (!isMatched && ((m_asioOwner != nullptr) || isStaleRate))
        {
            status = STATUS_NOT_SUPPORTED;
        }
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
        IF_TRUE_JUMP(isMatched, Exit_BeforeWaitLockRelease);

        if (m_streamObject != nullptr)
        {
            if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
            {
                StopIsoStream();
            }
        }

        status = ActivateAudioInterface(AcxDataFormatGetSampleRate(dataFormat));

        // Compare the formats the device has now with the previous ones. A change that failed before it
        // committed anything leaves both as they were. One that failed after committing, for example when
        // an alternate setting can't be selected, can leave a direction changed.
        NTSTATUS formatStatus = GetCurrentDataFormat(true, inputDataFormatAfterChange);
        if (NT_SUCCESS(formatStatus))
        {
            formatStatus = GetCurrentDataFormat(false, outputDataFormatAfterChange);
        }
        auto isChanged = [](ACXDATAFORMAT before, ACXDATAFORMAT after) -> bool {
            return (before != nullptr) && (after != nullptr) && !AcxDataFormatIsEqual(before, after);
        };
        const bool inputChanged = !NT_SUCCESS(formatStatus) || isChanged(inputDataFormatBeforeChange, inputDataFormatAfterChange);
        const bool outputChanged = !NT_SUCCESS(formatStatus) || isChanged(outputDataFormatBeforeChange, outputDataFormatAfterChange);

        // The clients of a direction whose format changed stay silent until they run again with the new
        // format. If the change succeeded, they're told about it below. The clients of the other direction
        // keep running. The mixing threads that copy their packets stopped with the isochronous stream, so
        // nothing copies until it restarts.
        m_rtPacketObject->Pause(inputChanged, outputChanged);

        if (NT_SUCCESS(status))
        {
            status = formatStatus;
        }

        // Restart the streams that were running, with the new settings, or with the previous
        // ones if the change failed, so a refused format doesn't stop the other clients.
        if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
        {
            StartIsoStream();
        }
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        if ((m_renderCircuit != nullptr) && outputChanged)
        {
            for (ULONG renderDeviceIndex = 0; renderDeviceIndex < m_numOfOutputDevices; renderDeviceIndex++)
            {
                if (isInput || (!isInput && (renderDeviceIndex != deviceIndex)))
                {
                    ACXPIN pin = AcxCircuitGetPinById(m_renderCircuit, renderDeviceIndex * CodecRenderPinCount + CodecRenderHostPin);
                    if (pin != nullptr)
                    {
                        status = NotifyDataFormatChange(m_deviceContext->Device, m_renderCircuit, pin, outputDataFormatAfterChange);
                        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
                    }
                }
            }
        }
        if ((m_captureCircuit != nullptr) && inputChanged)
        {
            for (ULONG captureDeviceIndex = 0; captureDeviceIndex < m_numOfInputDevices; captureDeviceIndex++)
            {
                if (!isInput || (isInput && (captureDeviceIndex != deviceIndex)))
                {
                    ACXPIN pin = AcxCircuitGetPinById(m_captureCircuit, captureDeviceIndex * CodecCapturePinCount + CodecCaptureHostPin);
                    if (pin != nullptr)
                    {
                        status = NotifyDataFormatChange(m_deviceContext->Device, m_captureCircuit, pin, inputDataFormatAfterChange);
                        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
                    }
                }
            }
        }
    }
Exit_BeforeWaitLockRelease:
    ReleaseStreamWaitLock();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamSetRtPackets(
    bool    isInput,
    ULONG   deviceIndex,
    PVOID * packets,
    ULONG   packetsCount,
    ULONG   packetSize,
    ULONG   channel,
    ULONG   numOfChannelsPerDevice
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();

    if (m_rtPacketObject != nullptr)
    {
        status = m_rtPacketObject->SetRtPackets(isInput, deviceIndex, packets, packetsCount, packetSize, channel, numOfChannelsPerDevice);
    }

    ReleaseStreamWaitLock();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::StreamUnsetRtPackets(
    bool    isInput,
    ULONG   deviceIndex,
    PVOID * packets
)
{
    PAGED_CODE();

    AcquireStreamWaitLock();

    if (m_rtPacketObject != nullptr)
    {
        m_rtPacketObject->UnsetRtPackets(isInput, deviceIndex, packets);
    }

    ReleaseStreamWaitLock();
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamRun(
    bool          isInput,
    ULONG         deviceIndex,
    ACXDATAFORMAT dataFormat
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();

    bool isMatched = false;

    status = IsCurrentDataFormatLocked(dataFormat, isMatched);
    IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
    IF_TRUE_ACTION_JUMP(!isMatched, status = STATUS_INVALID_DEVICE_STATE, Exit_BeforeWaitLockRelease);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    if ((m_startCounterAsio == 0) && (m_startCounterWdmAudio == 0))
    {
        status = StartIsoStream();
    }
    else
    {
        if (m_rtPacketObject != nullptr)
        {
            m_rtPacketObject->ResetInternal(isInput, deviceIndex);
        }
        status = STATUS_SUCCESS;
    }
    if (NT_SUCCESS(status))
    {
        if (m_rtPacketObject != nullptr)
        {
            m_rtPacketObject->Resume(isInput, deviceIndex);
        }
        InterlockedIncrement(&m_startCounterWdmAudio);
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    }

Exit_BeforeWaitLockRelease:
    ReleaseStreamWaitLock();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamPause(
    bool /* isInput */,
    ULONG /* deviceIndex */
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    AcquireStreamWaitLock();
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    if (m_startCounterWdmAudio)
    {
        InterlockedDecrement(&m_startCounterWdmAudio);
        if ((m_startCounterAsio == 0) && (m_startCounterWdmAudio == 0))
        {
            status = StopIsoStream();
        }
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    }

    ReleaseStreamWaitLock();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamGetCurrentPacket(
    bool   isInput,
    ULONG  deviceIndex,
    PULONG currentPacket
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    IF_TRUE_ACTION_JUMP(m_rtPacketObject == nullptr, status = STATUS_INVALID_PARAMETER, StreamGetCurrentPacket_Exit);
    IF_TRUE_ACTION_JUMP(currentPacket == nullptr, status = STATUS_INVALID_PARAMETER, StreamGetCurrentPacket_Exit);

    status = m_rtPacketObject->GetCurrentPacket(isInput, deviceIndex, currentPacket);

StreamGetCurrentPacket_Exit:

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::Ka6AdvertiseBlocks()
{
    PAGED_CODE();

    // Failing here only leaves the previous block size on offer.
    if (m_renderCircuit != nullptr)
    {
        (void)::Ka6AdvertiseBlocks(m_renderCircuit, m_deviceContext->Ka6WindowsBuffering);
    }
    if (m_captureCircuit != nullptr)
    {
        (void)::Ka6AdvertiseBlocks(m_captureCircuit, m_deviceContext->Ka6WindowsBuffering);
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::Ka6StreamFade(ULONG deviceIndex, bool out)
{
    PAGED_CODE();

    if (m_rtPacketObject == nullptr)
    {
        return;
    }
    m_rtPacketObject->Ka6SetStopping(deviceIndex, out);
    if (out && (m_deviceContext->Ka6SendInUse.LeadEighths != 0))
    {
        // Long enough for the fade itself, a late wake-up and the lead to reach the device. The other modes queue far more than this.
        LARGE_INTEGER interval;
        interval.QuadPart = -6LL * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &interval);
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::Ka6StreamSetWrittenPacket(ULONG deviceIndex, ULONG packet, ULONG flags, ULONG endLength)
{
    PAGED_CODE();

    if (m_rtPacketObject != nullptr)
    {
        m_rtPacketObject->Ka6SetWrittenPacket(deviceIndex, packet, flags, endLength);
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamResetCurrentPacket(
    bool  isInput,
    ULONG deviceIndex
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    IF_TRUE_ACTION_JUMP(m_rtPacketObject == nullptr, status = STATUS_INVALID_PARAMETER, StreamResetCurrentPacket_Exit);

    status = m_rtPacketObject->ResetCurrentPacket(isInput, deviceIndex);

StreamResetCurrentPacket_Exit:

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamGetCapturePacket(
    ULONG      deviceIndex,
    PULONG     lastCapturePacket,
    PULONGLONG qpcPacketStart
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    IF_TRUE_ACTION_JUMP(m_rtPacketObject == nullptr, status = STATUS_INVALID_PARAMETER, StreamGetCapturePacket_Exit);
    IF_TRUE_ACTION_JUMP(lastCapturePacket == nullptr, status = STATUS_INVALID_PARAMETER, StreamGetCapturePacket_Exit);
    IF_TRUE_ACTION_JUMP(qpcPacketStart == nullptr, status = STATUS_INVALID_PARAMETER, StreamGetCapturePacket_Exit);

    status = m_rtPacketObject->GetCapturePacket(deviceIndex, lastCapturePacket, qpcPacketStart);

StreamGetCapturePacket_Exit:

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StreamGetPresentationPosition(
    bool       isInput,
    ULONG      deviceIndex,
    PULONGLONG positionInBlocks,
    PULONGLONG qpcPosition
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    _IRQL_limited_to_(PASSIVE_LEVEL);

    IF_TRUE_ACTION_JUMP(m_rtPacketObject == nullptr, status = STATUS_INVALID_PARAMETER, StreamGetCapturePacket_Exit);
    IF_TRUE_ACTION_JUMP(positionInBlocks == nullptr, status = STATUS_INVALID_PARAMETER, StreamGetCapturePacket_Exit);
    IF_TRUE_ACTION_JUMP(qpcPosition == nullptr, status = STATUS_INVALID_PARAMETER, StreamGetCapturePacket_Exit);

    status = m_rtPacketObject->GetPresentationPosition(isInput, deviceIndex, positionInBlocks, qpcPosition);

StreamGetCapturePacket_Exit:

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
bool AudioIsochronousEngine::HasAsioOwnership()
{
    bool hasAsioOwnership = false;

    PAGED_CODE();

    AcquireStreamWaitLock();

    hasAsioOwnership = (m_asioOwner != nullptr);

    ReleaseStreamWaitLock();

    return hasAsioOwnership;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::GetAudioProperty(
    UAC_AUDIO_PROPERTY & audioProperty
)
{
    PAGED_CODE();

    m_audioStreamPropertySet.AudioProperty.InputDriverBuffer = m_usbLatency.InputDriverBuffer;
    m_audioStreamPropertySet.AudioProperty.OutputDriverBuffer = m_usbLatency.OutputDriverBuffer;

    audioProperty = m_audioStreamPropertySet.AudioProperty;

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::GetChannelInfo(
    PUAC_GET_CHANNEL_INFO_CONTEXT channelInfo,
    ULONG                         contextSize,
    ULONG &                       minValueSize
)
{
    NTSTATUS status = STATUS_SUCCESS;

    static_assert((static_cast<ULONGLONG>(offsetof(UAC_GET_CHANNEL_INFO_CONTEXT, Channel)) + (static_cast<ULONGLONG>(sizeof(UAC_CHANNEL_INFO)) * (UAC_MAX_ASIO_CHANNEL * 2))) <= MAXULONG, "UAC_GET_CHANNEL_INFO_CONTEXT size overflows ULONG");

    static_assert(RTL_NUMBER_OF_FIELD(UAC_CHANNEL_INFO, Name) == UAC_MAX_CHANNEL_NAME_LENGTH, "UAC_CHANNEL_INFO::Name length mismatch");

    PAGED_CODE();

    const ULONG inputAsioChannels = m_audioStreamPropertySet.AudioProperty.InputAsioChannels;
    const ULONG outputAsioChannels = m_audioStreamPropertySet.AudioProperty.OutputAsioChannels;

    minValueSize = 0;

    if ((inputAsioChannels > UAC_MAX_ASIO_CHANNEL) || (outputAsioChannels > UAC_MAX_ASIO_CHANNEL))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! invalid channel count. input %u, output %u, max %u", inputAsioChannels, outputAsioChannels, UAC_MAX_ASIO_CHANNEL);
        return STATUS_INVALID_DEVICE_STATE;
    }

    const ULONG numChannels = inputAsioChannels + outputAsioChannels;

    ASSERT(numChannels <= (UAC_MAX_ASIO_CHANNEL * 2));

    minValueSize = static_cast<ULONG>(offsetof(UAC_GET_CHANNEL_INFO_CONTEXT, Channel) + (sizeof(UAC_CHANNEL_INFO) * numChannels));

    if (contextSize == 0)
    {
        status = STATUS_BUFFER_OVERFLOW;
    }
    else if (contextSize < minValueSize)
    {
        status = STATUS_BUFFER_TOO_SMALL;
    }
    else
    {
        RtlZeroMemory(channelInfo, minValueSize);
        channelInfo->NumChannels = numChannels;
        for (ULONG i = 0; i < numChannels; ++i)
        {
            const BOOL  input = (i < inputAsioChannels) ? TRUE : FALSE;
            const ULONG asioCh = input ? i : (i - inputAsioChannels);

            NTSTATUS copyStatus = RtlStringCchCopyW(channelInfo->Channel[i].Name, UAC_MAX_CHANNEL_NAME_LENGTH, input ? m_inputAsioChannelName[asioCh] : m_outputAsioChannelName[asioCh]);
            if (!NT_SUCCESS(copyStatus))
            {
                TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "%!FUNC! channel name [%u] truncated %!STATUS!", i, copyStatus);
            }
            channelInfo->Channel[i].Index = asioCh;
            channelInfo->Channel[i].IsInput = input;
            channelInfo->Channel[i].IsActive = 0;     // not used
            channelInfo->Channel[i].ChannelGroup = 0; // not used
        }
        status = STATUS_SUCCESS;
    }
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::GetClockInfo(
    PUAC_GET_CLOCK_INFO_CONTEXT clockInfo,
    ULONG                       contextSize,
    ULONG &                     minValueSize
)
{
    NTSTATUS status = STATUS_SUCCESS;

    static_assert(RTL_NUMBER_OF_FIELD(UAC_CLOCK_INFO, Name) == UAC_MAX_CLOCK_SOURCE_NAME_LENGTH, "UAC_CLOCK_INFO::Name length mismatch");

    PAGED_CODE();

    const ULONG numClockSources = KA6_CLOCK_SOURCES;
    minValueSize = static_cast<ULONG>(offsetof(UAC_GET_CLOCK_INFO_CONTEXT, ClockSource) + (sizeof(UAC_CLOCK_INFO) * numClockSources));

    if (contextSize == 0)
    {
        status = STATUS_BUFFER_OVERFLOW;
    }
    else if (contextSize < minValueSize)
    {
        status = STATUS_BUFFER_TOO_SMALL;
    }
    else
    {
        RtlZeroMemory(clockInfo, minValueSize);
        clockInfo->NumClockSource = numClockSources;
        for (ULONG i = 0; i < numClockSources; ++i)
        {
            clockInfo->ClockSource[i].Index = i;
            clockInfo->ClockSource[i].AssociatedChannel = 0; // not used
            clockInfo->ClockSource[i].AssociatedGroup = 0;   // not used
            clockInfo->ClockSource[i].IsCurrentSource = (i == m_deviceContext->Ka6ClockSource);
            clockInfo->ClockSource[i].IsLocked = 0;          // not used
            NTSTATUS copyStatus = RtlStringCchCopyW(clockInfo->ClockSource[i].Name, UAC_MAX_CLOCK_SOURCE_NAME_LENGTH, (i == KA6_CLOCK_INTERNAL) ? L"Internal" : L"S/PDIF");
            if (!NT_SUCCESS(copyStatus))
            {
                TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "%!FUNC! clock source name [%u] truncated %!STATUS!", i, copyStatus);
            }
        }
        status = STATUS_SUCCESS;
    }
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::SetClockSource(
    PUAC_SET_CLOCK_SOURCE_CONTEXT clockSource,
    ULONG                         contextSize,
    ULONG &                       minValueSize
)
{
    PAGED_CODE();

    minValueSize = 0;

    RETURN_NTSTATUS_IF_TRUE((clockSource == nullptr) || (contextSize < sizeof(*clockSource)), STATUS_INVALID_PARAMETER);

    const ULONG index = clockSource->Index;
    RETURN_NTSTATUS_IF_TRUE(index >= KA6_CLOCK_SOURCES, STATUS_INVALID_PARAMETER);

    bool fellBack = false;
    WdfWaitLockAcquire(m_deviceContext->Ka6ControlLock, nullptr);
    auto     releaseControlLock = wil::scope_exit([&]() { WdfWaitLockRelease(m_deviceContext->Ka6ControlLock); });
    RETURN_NTSTATUS_IF_TRUE(!m_deviceContext->Ka6HardwareReady, STATUS_DEVICE_NOT_READY);

    // Ask the device what is selected: after a failed change it can differ from what we remember.
    ULONG    selected = KA6_CLOCK_INTERNAL;
    NTSTATUS status = Ka6GetSelectedClock(m_deviceContext, selected);
    if (NT_SUCCESS(status) && ((index != selected) || (index != m_deviceContext->Ka6ClockSource)))
    {
        status = Ka6SelectClock(m_deviceContext, index);
        if (NT_SUCCESS(status))
        {
            status = Ka6FollowClock(KA6_CLOCK_LOCK_WAIT_MS, false, fellBack);
        }
        if (!NT_SUCCESS(status) && NT_SUCCESS(Ka6SelectClock(m_deviceContext, KA6_CLOCK_INTERNAL)))
        {
            bool unused = false;
            (void)Ka6FollowClock(0, false, unused);
        }
    }

    // Tell the caller when there was no usable signal, rather than quietly staying on the internal clock.
    return (NT_SUCCESS(status) && fellBack) ? STATUS_DEVICE_NOT_READY : status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::Ka6FollowClock(
    ULONG  lockWaitMs,
    bool   isPowerUp,
    bool & fellBack
)
{
    ULONG source = KA6_CLOCK_INTERNAL;
    ULONG sampleRate = 0;

    PAGED_CODE();

    // The caller holds Ka6ControlLock.
    fellBack = false;
    RETURN_NTSTATUS_IF_FAILED(Ka6GetSelectedClock(m_deviceContext, source));
    if (isPowerUp && (source != m_deviceContext->Ka6ClockSource))
    {
        RETURN_NTSTATUS_IF_FAILED(Ka6SelectClock(m_deviceContext, m_deviceContext->Ka6ClockSource));
        source = m_deviceContext->Ka6ClockSource;
    }

    bool usable = (source == KA6_CLOCK_INTERNAL) || Ka6WaitForExternalClock(m_deviceContext, lockWaitMs);
    if (usable)
    {
        RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->UpdateTargetClockSource());
        RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->GetCurrentSampleFrequency(sampleRate));
        usable = (source == KA6_CLOCK_INTERNAL) || Ka6IsSupportedRate(sampleRate);
    }
    if (!usable)
    {
        RETURN_NTSTATUS_IF_FAILED(Ka6SelectClock(m_deviceContext, KA6_CLOCK_INTERNAL));
        RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->UpdateTargetClockSource());
        RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->GetCurrentSampleFrequency(sampleRate));
        source = KA6_CLOCK_INTERNAL;
        fellBack = true;
        ++m_deviceContext->Ka6ClockFallbacks;
    }

    const bool sourceChanged = (source != m_deviceContext->Ka6ClockSource);
    m_deviceContext->Ka6ClockSource = source;

    if (sourceChanged || fellBack)
    {
        AcquireAsioWaitLock();
        if (m_asioBufferObject != nullptr)
        {
            m_asioBufferObject->UpdateCurrentClockSource(source);
            m_asioBufferObject->SetRecDeviceStatus(DeviceStatuses::ClockSourceChanged);
        }
        ReleaseAsioWaitLock();
    }

    NTSTATUS    status = STATUS_SUCCESS;
    const ULONG wantedRate = m_audioStreamPropertySet.AudioProperty.SampleRate;
    if (isPowerUp && (source == KA6_CLOCK_INTERNAL) && (sampleRate != wantedRate) && Ka6IsSupportedRate(wantedRate))
    {
        // The device came back with its own rate. Give it the one that was in use.
        AcquireStreamWaitLock();
        status = ActivateAudioInterfaceWithStreamStopped(wantedRate);
        ReleaseStreamWaitLock();
    }
    else if (Ka6IsSupportedRate(sampleRate) && ((sampleRate != wantedRate) || !NT_SUCCESS(m_lastActivationStatus)))
    {
        status = ChangeSampleRate(sampleRate);
    }
    if (NT_SUCCESS(status))
    {
        AcquireStreamWaitLock();
        Ka6RestartIfStopped();
        ReleaseStreamWaitLock();
    }
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::Ka6RestartFailedStream()
{
    constexpr ULONGLONG quietTime = 10ULL * 10000000ULL;
    constexpr ULONG     maximumInRow = 3;

    PAGED_CODE();

    AcquireStreamWaitLock();
    if ((m_streamObject != nullptr) && m_streamObject->Ka6IsFailed() && !m_ka6IsClosed && m_audioStreamPropertySet.AudioProperty.IsAccessible)
    {
        const ULONGLONG now = KeQueryInterruptTime();
        if (now - m_ka6RestartedAt > quietTime)
        {
            m_ka6RestartsInRow = 0;
        }
        m_ka6RestartedAt = now;
        if (++m_ka6RestartsInRow <= maximumInRow)
        {
            InterlockedIncrement(&m_deviceContext->Ka6StreamRestarts);
            StopIsoStream();
            AcquireAsioWaitLock();
            if ((m_asioBufferObject != nullptr) && m_asioBufferObject->IsRecHeaderRegistered())
            {
                m_asioBufferObject->SetRecDeviceStatus(DeviceStatuses::ResetRequired);
            }
            ReleaseAsioWaitLock();
            Ka6RestartIfStopped();
        }
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! a transfer was lost, restart %u", m_ka6RestartsInRow);
    }
    ReleaseStreamWaitLock();
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::Ka6Close()
{
    PAGED_CODE();

    // The device is going away. The ASIO application may keep its handle open, but its memory must not stay locked.
    AcquireStreamWaitLock();
    m_ka6IsClosed = true;
    if (m_asioOwner != nullptr)
    {
        ReleaseAsioResources();
        m_asioOwner = nullptr;
    }
    ReleaseStreamWaitLock();
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::Ka6RestartIfStopped()
{
    PAGED_CODE();

    // The caller holds the stream wait lock. Clients that are counted as running don't start the stream again themselves.
    for (ULONG attempt = 0; (attempt < 2) && (m_startCounterIsoStream == 0) && ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0)); ++attempt)
    {
        StartIsoStream();
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::Ka6ApplySendSettings(
    bool isAsio
)
{
    KA6_SEND_SETTINGS settings{};

    PAGED_CODE();

    const KA6_SEND_SETTINGS inUse = m_deviceContext->Ka6SendInUse;
    const ULONG             bufferPeriod = m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod;

    if (!Ka6GetSendSettings(m_deviceContext, bufferPeriod, isAsio, &settings) ||
        (RtlCompareMemory(&settings, &inUse, sizeof(settings)) == sizeof(settings)))
    {
        Ka6RestartIfStopped();
        return;
    }

    if (m_startCounterIsoStream != 0)
    {
        StopIsoStream();
    }
    UpdateFramesPerIrp(bufferPeriod, isAsio);
    CalculateUsbLatency(&m_usbLatency);
    m_audioStreamPropertySet.AudioProperty.InputLatencyOffset = m_usbLatency.InputLatency;
    m_audioStreamPropertySet.AudioProperty.OutputLatencyOffset = m_usbLatency.OutputLatency;
    if (isAsio)
    {
        AcquireAsioWaitLock();
        if ((m_asioBufferObject != nullptr) && m_asioBufferObject->IsRecHeaderRegistered())
        {
            // The new stream counts ASIO blocks from zero while the app is mid-buffer. Without a reset the two stay out of step.
            m_asioBufferObject->SetRecDeviceStatus(DeviceStatuses::ResetRequired);
        }
        ReleaseAsioWaitLock();
    }
    Ka6RestartIfStopped();
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::Ka6RefreshSendSettings()
{
    PAGED_CODE();

    AcquireStreamWaitLock();
    Ka6ApplySendSettings(m_asioOwner != nullptr);
    ReleaseStreamWaitLock();
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::ChangeSampleRate(
    ULONG desiredSampleRate
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();

    // Refuse before anything is stopped: an external clock decides the rate.
    if (!m_usbAudioStreamInterfaceGroup->CanSetSampleFrequency())
    {
        ULONG clockRate = 0;
        status = m_usbAudioStreamInterfaceGroup->GetCurrentSampleFrequency(clockRate);
        if (NT_SUCCESS(status) && (clockRate != desiredSampleRate))
        {
            status = STATUS_NOT_SUPPORTED;
        }
        if (!NT_SUCCESS(status))
        {
            ReleaseStreamWaitLock();
            return status;
        }
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    ACXDATAFORMAT inputDataFormatBeforeChange = nullptr;
    ACXDATAFORMAT outputDataFormatBeforeChange = nullptr;
    ACXDATAFORMAT inputDataFormatAfterChange = nullptr;
    ACXDATAFORMAT outputDataFormatAfterChange = nullptr;

    auto deleteDataFormatsScope = wil::scope_exit([&]() {
        ACXDATAFORMAT * dataFormats[] = {
            &inputDataFormatBeforeChange,
            &outputDataFormatBeforeChange,
            &inputDataFormatAfterChange,
            &outputDataFormatAfterChange,
        };

        for (ACXDATAFORMAT * dataFormat : dataFormats)
        {
            if (*dataFormat != nullptr)
            {
                WdfObjectDelete(*dataFormat);
                *dataFormat = nullptr;
            }
        }
    });

    status = GetCurrentDataFormat(true, inputDataFormatBeforeChange);
    IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
    status = GetCurrentDataFormat(false, outputDataFormatBeforeChange);
    IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
    if (NT_SUCCESS(status))
    {
        const ULONG rateBeforeChange = m_audioStreamPropertySet.AudioProperty.SampleRate;

        // Goes back to the previous format and restarts the stream if this fails.
        status = ActivateAudioInterfaceWithStreamStopped(desiredSampleRate);
        if (NT_SUCCESS(status))
        {
            if (rateBeforeChange != desiredSampleRate)
            {
                m_ka6PreviousRate = rateBeforeChange;
                m_ka6RateChangedAt = KeQueryInterruptTime();
            }
            if ((m_asioOwner != nullptr) && (m_asioBufferObject != nullptr))
            {
                m_asioBufferObject->SetRecDeviceStatus(DeviceStatuses::SampleRateChanged);
            }
        }
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    }

    IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

    if (outputDataFormatBeforeChange != nullptr)
    {
        status = GetCurrentDataFormat(false, outputDataFormatAfterChange);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        status = NotifyAllPinsDataFormatChange(false, outputDataFormatBeforeChange, outputDataFormatAfterChange);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
    }
    if (inputDataFormatBeforeChange != nullptr)
    {
        status = GetCurrentDataFormat(true, inputDataFormatAfterChange);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        status = NotifyAllPinsDataFormatChange(true, inputDataFormatBeforeChange, inputDataFormatAfterChange);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
    }

Exit_BeforeWaitLockRelease:
    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::GetAsioOwnership(
    WDFFILEOBJECT fileObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();
    if ((m_asioOwner != nullptr) || m_ka6IsClosed)
    {
        status = STATUS_ACCESS_DENIED;
    }
    else
    {
        ACXDATAFORMAT inputDataFormatBeforeChange = nullptr;
        ACXDATAFORMAT outputDataFormatBeforeChange = nullptr;
        ACXDATAFORMAT inputDataFormatAfterChange = nullptr;
        ACXDATAFORMAT outputDataFormatAfterChange = nullptr;

        auto deleteDataFormatsScope = wil::scope_exit([&]() {
            ACXDATAFORMAT * dataFormats[] = {
                &inputDataFormatBeforeChange,
                &outputDataFormatBeforeChange,
                &inputDataFormatAfterChange,
                &outputDataFormatAfterChange,
            };

            for (ACXDATAFORMAT * dataFormat : dataFormats)
            {
                if (*dataFormat != nullptr)
                {
                    WdfObjectDelete(*dataFormat);
                    *dataFormat = nullptr;
                }
            }
        });

        status = GetCurrentDataFormat(true, inputDataFormatBeforeChange);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
        status = GetCurrentDataFormat(false, outputDataFormatBeforeChange);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
        Ka6ApplySendSettings(true);

        status = ActivateAudioInterfaceWithStreamStopped(m_audioStreamPropertySet.AudioProperty.SampleRate);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        if (fileObject != nullptr)
        {
            m_asioOwner = fileObject;

            PFILE_CONTEXT fileContext = GetFileContext(fileObject);
            if (fileContext != nullptr)
            {
                fileContext->DeviceContext = m_deviceContext;
            }
            status = STATUS_SUCCESS;
        }
        else
        {
            status = STATUS_INVALID_DEVICE_REQUEST;
        }
        if (outputDataFormatBeforeChange != nullptr)
        {
            status = GetCurrentDataFormat(false, outputDataFormatAfterChange);
            IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

            status = NotifyAllPinsDataFormatChange(false, outputDataFormatBeforeChange, outputDataFormatAfterChange);
            IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
        }
        if (inputDataFormatBeforeChange != nullptr)
        {
            status = GetCurrentDataFormat(true, inputDataFormatAfterChange);
            IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

            status = NotifyAllPinsDataFormatChange(true, inputDataFormatBeforeChange, inputDataFormatAfterChange);
            IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);
        }
    }
Exit_BeforeWaitLockRelease:
    Ka6ApplySendSettings(m_asioOwner != nullptr);
    ReleaseStreamWaitLock();
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::StartAsioStream(
    WDFFILEOBJECT fileObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();

    IF_TRUE_ACTION_JUMP(m_asioOwner == nullptr, status = STATUS_INVALID_DEVICE_STATE;, Exit_BeforeWaitLockRelease);
    IF_TRUE_ACTION_JUMP(m_asioOwner != fileObject, status = STATUS_ACCESS_DENIED;, Exit_BeforeWaitLockRelease);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    if (m_startCounterAsio == 0)
    {
        // The user-mode driver starts every session from position zero, including a start after
        // a stop that kept its buffers. Reset this side to match before marking it ready.
        AcquireAsioWaitLock();
        if (m_asioBufferObject != nullptr)
        {
            m_asioBufferObject->ResetPositions();
        }
        ReleaseAsioWaitLock();

        if (m_startCounterWdmAudio == 0)
        {
            status = StartIsoStream();
            if (NT_SUCCESS(status))
            {
                AcquireAsioWaitLock();
                if (m_asioBufferObject != nullptr)
                {
                    m_asioBufferObject->SetReady();
                }
                ReleaseAsioWaitLock();
            }
        }
        else
        {
            AcquireAsioWaitLock();
            if (m_asioBufferObject != nullptr)
            {
                // Windows audio kept the stream running, so its ASIO counters belong to the
                // previous session.
                if (m_streamObject != nullptr)
                {
                    m_streamObject->ResetAsioPositions();
                }
                m_asioBufferObject->SetReady();
                status = STATUS_SUCCESS;
            }
            else
            {
                status = STATUS_UNSUCCESSFUL;
            }
            ReleaseAsioWaitLock();
        }
        if (NT_SUCCESS(status))
        {
            InterlockedIncrement(&m_startCounterAsio);
            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
        }
    }
    else
    {
        status = STATUS_SUCCESS;
    }

Exit_BeforeWaitLockRelease:

    ReleaseStreamWaitLock();
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::StopAsioStream(
    WDFFILEOBJECT fileObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();
    AcquireStreamWaitLock();

    IF_TRUE_ACTION_JUMP(m_asioOwner == nullptr, status = STATUS_INVALID_DEVICE_STATE;, Exit_BeforeWaitLockRelease);
    IF_TRUE_ACTION_JUMP(m_asioOwner != fileObject, status = STATUS_ACCESS_DENIED;, Exit_BeforeWaitLockRelease);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    if (m_startCounterAsio)
    {
        InterlockedDecrement(&m_startCounterAsio);
        if ((m_startCounterAsio == 0) && (m_startCounterWdmAudio == 0))
        {
            status = StopIsoStream();
        }
        else
        {
            status = STATUS_SUCCESS;
        }
        if (m_startCounterAsio == 0)
        {
            // Stop pacing the stream to the ASIO buffers. Otherwise, while Windows audio keeps
            // the stream running, both directions wait for an ASIO client that no longer runs.
            AcquireAsioWaitLock();
            if (m_asioBufferObject != nullptr)
            {
                m_asioBufferObject->ClearReady();
            }
            ReleaseAsioWaitLock();
        }
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    }
    else
    {
        status = STATUS_SUCCESS;
    }
Exit_BeforeWaitLockRelease:

    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::SetAsioBuffer(
    WDFFILEOBJECT fileObject,
    bool          is32bitProcess,
    ULONG         recBufferLength,
    PBYTE         recBuffer,
    ULONG         recBufferOffset,
    ULONG         playBufferLength,
    PBYTE         playBuffer,
    ULONG         playBufferOffset
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();
    AcquireAsioWaitLock();

    IF_TRUE_ACTION_JUMP(m_asioOwner == nullptr, status = STATUS_INVALID_DEVICE_STATE;, Exit_BeforeWaitLockRelease);
    IF_TRUE_ACTION_JUMP(m_asioOwner != fileObject, status = STATUS_ACCESS_DENIED;, Exit_BeforeWaitLockRelease);
    IF_TRUE_ACTION_JUMP(m_asioBufferObject != nullptr, status = STATUS_DEVICE_BUSY;, Exit_BeforeWaitLockRelease);

    m_asioBufferObject = AsioBufferObject::Create(m_deviceContext, this);
    IF_TRUE_ACTION_JUMP(m_asioBufferObject == nullptr, status = STATUS_INSUFFICIENT_RESOURCES, Exit_BeforeWaitLockRelease);

    status = m_asioBufferObject->SetBuffer(is32bitProcess, recBufferLength, recBuffer, recBufferOffset, playBufferLength, playBuffer, playBufferOffset);

Exit_BeforeWaitLockRelease:
    if (!NT_SUCCESS(status) && (m_asioBufferObject != nullptr))
    {
        delete m_asioBufferObject;
        m_asioBufferObject = nullptr;
    }

    ReleaseAsioWaitLock();
    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::UnsetAsioBuffer(
    WDFFILEOBJECT fileObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();
    AcquireAsioWaitLock();
    IF_TRUE_ACTION_JUMP(m_asioOwner == nullptr, status = STATUS_INVALID_DEVICE_STATE;, Exit_BeforeWaitLockRelease);
    IF_TRUE_ACTION_JUMP(m_asioOwner != fileObject, status = STATUS_ACCESS_DENIED;, Exit_BeforeWaitLockRelease);

    if (m_asioBufferObject != nullptr)
    {
        status = m_asioBufferObject->UnsetBuffer();
        delete m_asioBufferObject;
        m_asioBufferObject = nullptr;
    }
    else
    {
        status = STATUS_SUCCESS;
    }

Exit_BeforeWaitLockRelease:
    ReleaseAsioWaitLock();
    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::ReleaseAsioOwnership(
    WDFFILEOBJECT fileObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();

    //
    // If ownership has already been released, return STATUS_SUCCESS without taking any action.
    //
    if (m_asioOwner != nullptr)
    {
        if (m_asioOwner == fileObject)
        {
            m_asioOwner = nullptr;
            status = STATUS_SUCCESS;
        }
        else
        {
            status = STATUS_ACCESS_DENIED;
        }
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        //
        // FileCleanup only cleans up for the current owner, so the ASIO stream and buffers must be released here.
        // Otherwise the user buffers stay locked after the process exits.
        //
        ReleaseAsioResources();
        Ka6ApplySendSettings(false);

        //
        // Ownership is released before restoring the audio interface state. Subsequent restoration failures do not transfer ownership back to the previous file object.
        //
    }

Exit_BeforeWaitLockRelease:
    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::GetBufferPeriod(
    ULONG & bufferPeriod
)
{
    PAGED_CODE();

    AcquireStreamWaitLock();

    bufferPeriod = m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "BufferPeriod = %u", bufferPeriod);

    ReleaseStreamWaitLock();

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::SetBufferPeriod(
    ULONG bufferPeriod
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();

    if (bufferPeriod != m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod)
    {
        // Reject a period that isn't in the settings table before stopping anything, so a bad request leaves running streams alone.
        bool isSupportedPeriod = false;
        for (ULONG bufferSizeIndex = 0; bufferSizeIndex < (ARRAYSIZE(g_DriverSettingsTable) - 1); ++bufferSizeIndex)
        {
            if (g_DriverSettingsTable[bufferSizeIndex].PeriodFrames == bufferPeriod)
            {
                isSupportedPeriod = true;
                break;
            }
        }
        IF_TRUE_ACTION_JUMP(!isSupportedPeriod, status = STATUS_INVALID_PARAMETER;, Exit_BeforeWaitLockRelease);

        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
        if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
        {
            StopIsoStream();
        }

        status = UpdateFramesPerIrp(bufferPeriod, m_asioOwner != nullptr);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        status = UpdateBufferOperationOffset(bufferPeriod);
        IF_FAILED_JUMP(status, Exit_BeforeWaitLockRelease);

        m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod = bufferPeriod;
        SaveInternalParametersToDeviceRegistry(); // keep it over a restart

        CalculateUsbLatency(&m_usbLatency);

        m_audioStreamPropertySet.AudioProperty.InputLatencyOffset = m_usbLatency.InputLatency;
        m_audioStreamPropertySet.AudioProperty.OutputLatencyOffset = m_usbLatency.OutputLatency;

        if ((m_asioOwner != nullptr) && (m_asioBufferObject != nullptr))
        {
            m_asioBufferObject->SetRecDeviceStatus(DeviceStatuses::ResetRequired);
        }

        if (NT_SUCCESS(status))
        {
            if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
            {
                StartIsoStream();
            }
        }
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);

        status = STATUS_SUCCESS;
    }
    else
    {
        // Nothing is done because there is no change in flag.
        status = STATUS_SUCCESS;
    }

Exit_BeforeWaitLockRelease:

    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::GetInputLatency(
    LONG & inputLatency
)
{
    PAGED_CODE();

    AcquireStreamWaitLock();

    //
    // m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod represents the value before applying sample rate-dependent coefficients, so it is not used here.
    // Instead, use m_blockFrames, which has already been adjusted on the ASIO driver side, and treat it as the latency.
    //
    inputLatency = m_audioStreamPropertySet.AudioProperty.InputLatencyOffset;

    ReleaseStreamWaitLock();

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::GetOutputLatency(
    LONG & outputLatency
)
{
    PAGED_CODE();

    AcquireStreamWaitLock();

    //
    // m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod represents the value before applying sample rate-dependent coefficients, so it is not used here.
    // Instead, use m_blockFrames, which has already been adjusted on the ASIO driver side, and treat it as the latency.
    //
    outputLatency = m_audioStreamPropertySet.AudioProperty.OutputLatencyOffset;

    ReleaseStreamWaitLock();

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::SetAsioDevice(
    const WDFSTRING asioDeviceString
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();

    status = SaveAsioDeviceToRegistry(asioDeviceString);

    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::GetAsioDevice(
    WDFSTRING & asioDeviceString
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();

    status = LoadAsioDeviceFromRegistry(asioDeviceString);

    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::NotifyAllPinsDataFormatChange(
    bool          isInput,
    ACXDATAFORMAT dataFormatBeforeChange,
    ACXDATAFORMAT dataFormatAfterChange
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    if (isInput)
    {
        if ((m_captureCircuit != nullptr) && (dataFormatBeforeChange != nullptr) && (dataFormatAfterChange != nullptr) && !AcxDataFormatIsEqual(dataFormatBeforeChange, dataFormatAfterChange))
        {
            for (ULONG captureDeviceIndex = 0; captureDeviceIndex < m_numOfInputDevices; captureDeviceIndex++)
            {
                ACXPIN pin = AcxCircuitGetPinById(m_captureCircuit, captureDeviceIndex * CodecCapturePinCount + CodecCaptureHostPin);
                if (pin != nullptr)
                {
                    status = NotifyDataFormatChange(m_deviceContext->Device, m_captureCircuit, pin, dataFormatAfterChange);
                    IF_FAILED_JUMP(status, Exit);
                }
            }
        }
    }
    else
    {
        if ((m_renderCircuit != nullptr) && (dataFormatBeforeChange != nullptr) && (dataFormatAfterChange != nullptr) && !AcxDataFormatIsEqual(dataFormatBeforeChange, dataFormatAfterChange))
        {
            for (ULONG renderDeviceIndex = 0; renderDeviceIndex < m_numOfOutputDevices; renderDeviceIndex++)
            {
                ACXPIN pin = AcxCircuitGetPinById(m_renderCircuit, renderDeviceIndex * CodecRenderPinCount + CodecRenderHostPin);
                if (pin != nullptr)
                {
                    status = NotifyDataFormatChange(m_deviceContext->Device, m_renderCircuit, pin, dataFormatAfterChange);
                    IF_FAILED_JUMP(status, Exit);
                }
            }
        }
    }
Exit:

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::FileCleanup(
    WDFFILEOBJECT fileObject
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    AcquireStreamWaitLock();
    if (fileObject == m_asioOwner)
    {
        status = ReleaseAsioResources();

        m_asioOwner = nullptr;
        Ka6ApplySendSettings(false);
    }
    ReleaseStreamWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::ReleaseAsioResources()
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    //
    // The caller holds StreamWaitLock. The ASIO start count is cleared because the owner is going away
    // and will not send StopAsioStream. The stream keeps running if WDM audio is still using it.
    //
    InterlockedExchange(&m_startCounterAsio, 0);
    if (m_startCounterWdmAudio == 0)
    {
        StopIsoStream();
    }

    AcquireAsioWaitLock();
    if (m_asioBufferObject != nullptr)
    {
        status = m_asioBufferObject->UnsetBuffer();
        delete m_asioBufferObject;
        m_asioBufferObject = nullptr;
    }
    ReleaseAsioWaitLock();

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::ActivateAudioInterfaceWithStreamStopped(
    ULONG desiredSampleRate
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    //
    // The caller holds StreamWaitLock. ActivateAudioInterface changes the stream format, pipe
    // information and channel map, which the running stream uses, so stop the stream first
    // and restart it afterwards, the same way ChangeSampleRate does.
    //
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);
    if (m_streamObject != nullptr)
    {
        if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
        {
            StopIsoStream();
        }
    }

    //
    // Save the current rate, so that it can be restored and the stream restarted if the new one can't be activated.
    // Otherwise a WDM stream that is still counted as running would stay stopped.
    //
    const ULONG previousSampleRate = m_audioStreamPropertySet.AudioProperty.SampleRate;

    status = ActivateAudioInterface(desiredSampleRate);
    bool restartStream = NT_SUCCESS(status);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! ActivateAudioInterface failed %!STATUS!, restoring the previous rate", status);
        restartStream = NT_SUCCESS(ActivateAudioInterface(previousSampleRate));
    }
    if (restartStream)
    {
        if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
        {
            StartIsoStream();
        }
    }
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_MULTICLIENT, " - start counter asio %ld, start counter acx audio %ld, start counter iso stream %ld", m_startCounterAsio, m_startCounterWdmAudio, m_startCounterIsoStream);

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::AcquireAsioWaitLock()
{
    WdfWaitLockAcquire(m_asioWaitLock, nullptr);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::ReleaseAsioWaitLock()
{
    WdfWaitLockRelease(m_asioWaitLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::AcquireStreamWaitLock()
{
    WdfWaitLockAcquire(m_streamWaitLock, nullptr);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::ReleaseStreamWaitLock()
{
    WdfWaitLockRelease(m_streamWaitLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::AcquireStreamEngineWaitLock()
{
    WdfWaitLockAcquire(m_streamEngineWaitLock, nullptr);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void AudioIsochronousEngine::ReleaseStreamEngineWaitLock()
{
    WdfWaitLockRelease(m_streamEngineWaitLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
const AUDIO_STREAM_PROPERTY_SET &
AudioIsochronousEngine::GetAudioStreamPropertySet()
{
    return m_audioStreamPropertySet;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
const SELECTED_INTERFACE_AND_PIPE &
AudioIsochronousEngine::GetInputInterfaceAndPipe()
{
    return m_inputInterfaceAndPipe;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
const SELECTED_INTERFACE_AND_PIPE &
AudioIsochronousEngine::GetOutputInterfaceAndPipe()
{
    return m_outputInterfaceAndPipe;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
const SELECTED_INTERFACE_AND_PIPE &
AudioIsochronousEngine::GetFeedbackInterfaceAndPipe()
{
    return m_feedbackInterfaceAndPipe;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
const UAC_USB_LATENCY &
AudioIsochronousEngine::GetUsbLatency()
{
    return m_usbLatency;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ContiguousMemory *
AudioIsochronousEngine::GetContiguousMemory() const noexcept
{
    return m_contiguousMemory;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
AsioBufferObject *
AudioIsochronousEngine::GetAsioBufferObject() const noexcept
{
    return m_asioBufferObject;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
RtPacketObject * AudioIsochronousEngine::GetRtPacketObject() const noexcept
{
    return m_rtPacketObject;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
CStreamEngine *
AudioIsochronousEngine::GetCaptureStreamEngine(
    ULONG deviceIndex
) const noexcept
{
    if (deviceIndex < m_numOfInputDevices)
    {
        return m_captureStreamEngine[deviceIndex];
    }
    return nullptr;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
CStreamEngine *
AudioIsochronousEngine::GetRenderStreamEngine(
    ULONG deviceIndex
) const noexcept
{
    if (deviceIndex < m_numOfOutputDevices)
    {
        return m_renderStreamEngine[deviceIndex];
    }
    return nullptr;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
const ULONG AudioIsochronousEngine::GetNumOfInputDevices()
{
    return m_numOfInputDevices;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
const ULONG AudioIsochronousEngine::GetNumOfOutputDevices()
{
    return m_numOfOutputDevices;
}

PAGED_CODE_SEG
_Use_decl_annotations_
bool AudioIsochronousEngine::IsValidInternalParameters(
    const INTERNAL_PARAMETERS & internalParameters
)
{
    bool isValid = false;

    PAGED_CODE();

    if ((internalParameters.FirstPacketLatency > USBD_ISO_START_FRAME_RANGE) ||
        /* (internalParameters.ClassicFramesPerIrp < UAC_MIN_CLASSIC_FRAMES_PER_IRP) || */
        (internalParameters.ClassicFramesPerIrp > UAC_MAX_CLASSIC_FRAMES_PER_IRP) ||
        (internalParameters.MaxIrpNumber < UAC_MIN_MAX_IRP_NUMBER) ||
        (internalParameters.MaxIrpNumber > UAC_MAX_IRP_NUMBER) ||
        (internalParameters.PreSendFrames > UAC_MAX_PRE_SEND_FRAMES) ||
        (internalParameters.OutputFrameDelay < UAC_MIN_OUTPUT_FRAME_DELAY) ||
        (internalParameters.OutputFrameDelay > UAC_MAX_OUTPUT_FRAME_DELAY) ||
        //(internalParameters.BufferOperationThread > UAC_MAX_BUFFER_OPERATION_THREAD) ||
        ((internalParameters.InputBufferOperationOffset & 0xfffffff) > UAC_MAX_CLASSIC_FRAMES_PER_IRP * UAC_MAX_IRP_NUMBER * 8) ||
        (internalParameters.InputHubOffset > UAC_MAX_CLASSIC_FRAMES_PER_IRP * UAC_MAX_IRP_NUMBER * 8) ||
        ((internalParameters.OutputBufferOperationOffset & 0xfffffff) > UAC_MAX_CLASSIC_FRAMES_PER_IRP * UAC_MAX_IRP_NUMBER * 8) ||
        (internalParameters.OutputHubOffset > UAC_MAX_CLASSIC_FRAMES_PER_IRP * UAC_MAX_IRP_NUMBER * 8) ||
        (internalParameters.BufferThreadPriority > HIGH_PRIORITY))
    {
        isValid = false;
    }
    else
    {
        isValid = true;
    }

    return isValid;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::UpdateFramesPerIrp(
    ULONG bufferPeriod,
    bool  isAsio
)
{
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC!");

    for (ULONG bufferSizeIndex = 0; bufferSizeIndex < (ARRAYSIZE(g_DriverSettingsTable) - 1); ++bufferSizeIndex)
    {
        if (g_DriverSettingsTable[bufferSizeIndex].PeriodFrames == bufferPeriod)
        {
            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "ClassicFramesPerIrp  %u -> %u", m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp, g_DriverSettingsTable[bufferSizeIndex].Parameter.ClassicFramesPerIrp);
            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "ClassicFramesPerIrp2 %u -> %u", m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp2, g_DriverSettingsTable[bufferSizeIndex].Parameter.ClassicFramesPerIrp2);

            m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp = g_DriverSettingsTable[bufferSizeIndex].Parameter.ClassicFramesPerIrp;
            m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp2 = g_DriverSettingsTable[bufferSizeIndex].Parameter.ClassicFramesPerIrp2;
            status = STATUS_SUCCESS;
            break;
        }
    }

    KA6_SEND_SETTINGS ka6Settings{};
    if (NT_SUCCESS(status) && Ka6GetSendSettings(m_deviceContext, bufferPeriod, isAsio, &ka6Settings))
    {
        // Every caller has stopped the stream, so nothing is between the two ways of sending.
        m_deviceContext->Ka6SendInUse = ka6Settings;
        m_deviceContext->Ka6FillBeforeSend = (ka6Settings.LeadEighths == 0);
        m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp = ka6Settings.Tuning.TransferMs;
        m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp2 = ka6Settings.Tuning.TransferMs;
        m_audioStreamPropertySet.InternalParameters.MaxIrpNumber = ka6Settings.Tuning.Transfers;
    }

    m_audioStreamPropertySet.ClassicFramesPerIrp = m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp2;
    if (m_audioStreamPropertySet.ClassicFramesPerIrp == 0)
    {
        m_audioStreamPropertySet.ClassicFramesPerIrp = 1;
    }

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::UpdateBufferOperationOffset(
    ULONG bufferPeriod
)
{
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC!");

    for (ULONG bufferSizeIndex = 0; bufferSizeIndex < (ARRAYSIZE(g_DriverSettingsTable) - 1); ++bufferSizeIndex)
    {
        if (g_DriverSettingsTable[bufferSizeIndex].PeriodFrames == bufferPeriod)
        {
            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "OutputBufferOperationOffset  0x%08x -> 0x%08x", m_audioStreamPropertySet.InternalParameters.OutputBufferOperationOffset, g_DriverSettingsTable[bufferSizeIndex].Parameter.OutputBufferOperationOffset);
            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "InputBufferOperationOffset   0x%08x -> 0x%08x", m_audioStreamPropertySet.InternalParameters.InputBufferOperationOffset, g_DriverSettingsTable[bufferSizeIndex].Parameter.InputBufferOperationOffset);

            m_audioStreamPropertySet.InternalParameters.OutputBufferOperationOffset = g_DriverSettingsTable[bufferSizeIndex].Parameter.OutputBufferOperationOffset;
            m_audioStreamPropertySet.InternalParameters.InputBufferOperationOffset = g_DriverSettingsTable[bufferSizeIndex].Parameter.InputBufferOperationOffset;
            status = STATUS_SUCCESS;
            break;
        }
    }

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::LoadInternalParametersFromDeviceRegistry()
{
    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC!");

    {
        WDFKEY registryKey = nullptr;
        WDFKEY registrySubKey = nullptr;

        auto exitProcess = wil::scope_exit(
            [&]() {
                if (registrySubKey != nullptr)
                {
                    WdfRegistryClose(registrySubKey);
                    registrySubKey = nullptr;
                }

                if (registryKey != nullptr)
                {
                    WdfRegistryClose(registryKey);
                    registryKey = nullptr;
                }
            }
        );

        RETURN_NTSTATUS_IF_FAILED(WdfDeviceOpenRegistryKey(m_deviceContext->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &registryKey));

        RETURN_NTSTATUS_IF_FAILED(OpenSubRegistryKey(registryKey, registrySubKey));

        struct NameAndDataAddress
        {
            const WCHAR * name;
            DWORD *       dataAddless;
        } internalParametersNameAndDataAddressTable[] = {
            {c_FirstPacketLatencyName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.FirstPacketLatency)},
            {c_ClassicFramesPerIrpName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp)},
            {c_MaxIrpNumberName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.MaxIrpNumber)},
            {c_PreSendFramesName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.PreSendFrames)},
            {c_OutputFrameDelayName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.OutputFrameDelay)},
            {c_DelayedOutputBufferSwitchName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.DelayedOutputBufferSwitch)},
            {c_InputBufferOperationOffsetName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.InputBufferOperationOffset)},
            {c_InputHubOffsetName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.InputHubOffset)},
            {c_OutputBufferOperationOffsetName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.OutputBufferOperationOffset)},
            {c_OutputHubOffsetName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.OutputHubOffset)},
            {c_BufferThreadPriorityName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.BufferThreadPriority)},
            {c_ClassicFramesPerIrp2Name, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp2)},
            {c_SuggestedBufferPeriodName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod)},
        };

        const ULONG internalParametersNameAndDataAddressTableSize = SIZEOF_ARRAY(internalParametersNameAndDataAddressTable);

        for (ULONG index = 0; index < internalParametersNameAndDataAddressTableSize; ++index)
        {
            UNICODE_STRING valueName{};
            ULONG          resultLength = 0;
            DWORD          value;

            RtlInitUnicodeString(&valueName, internalParametersNameAndDataAddressTable[index].name);

            NTSTATUS status = WdfRegistryQueryValue(
                registrySubKey, // Key
                &valueName,     // ValueName
                sizeof(value),  // ValueLength
                &value,         // Value
                &resultLength,  // ValueLengthQueried
                nullptr         // ValueType
            );

            if (!NT_SUCCESS(status))
            {
                TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "index = %u, name = %ls, status = %!STATUS!", index, internalParametersNameAndDataAddressTable[index].name, status);
                break;
            }

            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "index = %u, name = %ls, status = %!STATUS!, value(ULONG) = %u, value(LONG) = %d", index, internalParametersNameAndDataAddressTable[index].name, status, value, value);

            *internalParametersNameAndDataAddressTable[index].dataAddless = value;
        }
    }

    // Check InternalParameters
    bool isValid = IsValidInternalParameters(m_audioStreamPropertySet.InternalParameters);

    if (!isValid)
    {
        m_audioStreamPropertySet.InternalParameters.FirstPacketLatency = UAC_DEFAULT_FIRST_PACKET_LATENCY;
        m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp = UAC_DEFAULT_CLASSIC_FRAMES_PER_IRP;
        m_audioStreamPropertySet.InternalParameters.MaxIrpNumber = UAC_DEFAULT_MAX_IRP_NUMBER;
        m_audioStreamPropertySet.InternalParameters.PreSendFrames = UAC_DEFAULT_PRE_SEND_FRAMES;
        m_audioStreamPropertySet.InternalParameters.OutputFrameDelay = UAC_DEFAULT_OUTPUT_FRAME_DELAY;
        m_audioStreamPropertySet.InternalParameters.DelayedOutputBufferSwitch = UAC_DEFAULT_DELAYED_OUTPUT_BUFFER_SWITCH;
        m_audioStreamPropertySet.InternalParameters.InputBufferOperationOffset = UAC_DEFAULT_IN_BUFFER_OPERATION_OFFSET;
        m_audioStreamPropertySet.InternalParameters.InputHubOffset = UAC_DEFAULT_IN_HUB_OFFSET;
        m_audioStreamPropertySet.InternalParameters.OutputBufferOperationOffset = UAC_DEFAULT_OUT_BUFFER_OPERATION_OFFSET;
        m_audioStreamPropertySet.InternalParameters.OutputHubOffset = UAC_DEFAULT_OUT_HUB_OFFSET;
        m_audioStreamPropertySet.InternalParameters.BufferThreadPriority = UAC_DEFAULT_BUFFER_THREAD_PRIORITY;
        m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp2 = UAC_DEFAULT_CLASSIC_FRAMES_PER_IRP;
        m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod = UAC_DEFAULT_SUGGESTED_BUFFER_PERIOD;

        RETURN_NTSTATUS_IF_FAILED(SaveInternalParametersToDeviceRegistry());
    }

    RETURN_NTSTATUS_IF_FAILED(UpdateFramesPerIrp(m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod, false));

    RETURN_NTSTATUS_IF_FAILED(UpdateBufferOperationOffset(m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod));

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::SaveInternalParametersToDeviceRegistry()
{
    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC!");

    WDFKEY registryKey = nullptr;
    WDFKEY registrySubKey = nullptr;

    auto exitProcess = wil::scope_exit(
        [&]() {
            if (registrySubKey != nullptr)
            {
                WdfRegistryClose(registrySubKey);
                registrySubKey = nullptr;
            }

            if (registryKey != nullptr)
            {
                WdfRegistryClose(registryKey);
                registryKey = nullptr;
            }
        }
    );

    RETURN_NTSTATUS_IF_FAILED(WdfDeviceOpenRegistryKey(m_deviceContext->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &registryKey));

    RETURN_NTSTATUS_IF_FAILED(OpenSubRegistryKey(registryKey, registrySubKey));

    const struct NameAndDataAddress
    {
        const WCHAR * name;
        DWORD *       dataAddless;
    } internalParametersNameAndDataAddressTable[] = {
        {c_FirstPacketLatencyName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.FirstPacketLatency)},
        {c_ClassicFramesPerIrpName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp)},
        {c_MaxIrpNumberName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.MaxIrpNumber)},
        {c_PreSendFramesName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.PreSendFrames)},
        {c_OutputFrameDelayName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.OutputFrameDelay)},
        {c_DelayedOutputBufferSwitchName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.DelayedOutputBufferSwitch)},
        {c_InputBufferOperationOffsetName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.InputBufferOperationOffset)},
        {c_InputHubOffsetName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.InputHubOffset)},
        {c_OutputBufferOperationOffsetName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.OutputBufferOperationOffset)},
        {c_OutputHubOffsetName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.OutputHubOffset)},
        {c_BufferThreadPriorityName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.BufferThreadPriority)},
        {c_ClassicFramesPerIrp2Name, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.ClassicFramesPerIrp2)},
        {c_SuggestedBufferPeriodName, reinterpret_cast<DWORD *>(&m_audioStreamPropertySet.InternalParameters.SuggestedBufferPeriod)},
    };

    const ULONG internalParametersNameAndDataAddressTableSize = SIZEOF_ARRAY(internalParametersNameAndDataAddressTable);

    for (ULONG index = 0; index < internalParametersNameAndDataAddressTableSize; ++index)
    {
        UNICODE_STRING valueName{};

        RtlInitUnicodeString(&valueName, internalParametersNameAndDataAddressTable[index].name);

        DWORD value = *internalParametersNameAndDataAddressTable[index].dataAddless;

        RETURN_NTSTATUS_IF_FAILED(WdfRegistryAssignValue(registrySubKey, &valueName, REG_DWORD, sizeof(value), &value));

        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "index = %u, name = %ls, value(ULONG) = %u, value(LONG) = %d", index, internalParametersNameAndDataAddressTable[index].name, value, value);
    }

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::SaveAsioDeviceToRegistry(
    const WDFSTRING asioDeviceString
)
{
    PAGED_CODE();

    NTSTATUS status = STATUS_SUCCESS;
    WDFKEY   registryKey = nullptr;

    auto exitProcess = wil::scope_exit(
        [&]() {
            if (registryKey != nullptr)
            {
                WdfRegistryClose(registryKey);
                registryKey = nullptr;
            }

            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
        }
    );

    RETURN_NTSTATUS_IF_FAILED(WdfRegistryOpenKey(nullptr, &g_RegistryPath, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &registryKey));

    UNICODE_STRING valueName{};
    RtlInitUnicodeString(&valueName, c_AsioDeviceName);

    RETURN_NTSTATUS_IF_FAILED(WdfRegistryAssignString(registryKey, &valueName, asioDeviceString));

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::LoadAsioDeviceFromRegistry(
    WDFSTRING & asioDeviceString
)
{
    PAGED_CODE();

    NTSTATUS status = STATUS_SUCCESS;
    WDFKEY   registryKey = nullptr;

    auto exitProcess = wil::scope_exit(
        [&]() {
            if (registryKey != nullptr)
            {
                WdfRegistryClose(registryKey);
                registryKey = nullptr;
            }

            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
        }
    );

    RETURN_NTSTATUS_IF_FAILED(WdfRegistryOpenKey(nullptr, &g_RegistryPath, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &registryKey));

    UNICODE_STRING valueName{};
    RtlInitUnicodeString(&valueName, c_AsioDeviceName);

    return WdfRegistryQueryString(registryKey, &valueName, asioDeviceString);
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::SaveSampleRateToRegistry(
    WDFDEVICE device,
    ULONG     sampleRate
)
{
    PAGED_CODE();

    WDFKEY registryKey = nullptr;
    WDFKEY registrySubKey = nullptr;

    auto exitProcess = wil::scope_exit(
        [&]() {
            if (registrySubKey != nullptr)
            {
                WdfRegistryClose(registrySubKey);
                registrySubKey = nullptr;
            }

            if (registryKey != nullptr)
            {
                WdfRegistryClose(registryKey);
                registryKey = nullptr;
            }
        }
    );

    RETURN_NTSTATUS_IF_TRUE(device == nullptr, STATUS_INVALID_PARAMETER);

    RETURN_NTSTATUS_IF_FAILED(WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &registryKey));

    RETURN_NTSTATUS_IF_FAILED(OpenSubRegistryKey(registryKey, registrySubKey));

    UNICODE_STRING valueName{};
    RtlInitUnicodeString(&valueName, c_SampleRateName);

    return WdfRegistryAssignValue(registrySubKey, &valueName, REG_DWORD, sizeof(sampleRate), &sampleRate);
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::LoadSampleRateFromRegistry(
    WDFDEVICE device,
    ULONG &   sampleRate
)
{
    PAGED_CODE();

    WDFKEY registryKey = nullptr;
    WDFKEY registrySubKey = nullptr;

    sampleRate = UAC_DEFAULT_SAMPLE_RATE;

    auto exitProcess = wil::scope_exit(
        [&]() {
            if (registrySubKey != nullptr)
            {
                WdfRegistryClose(registrySubKey);
                registrySubKey = nullptr;
            }

            if (registryKey != nullptr)
            {
                WdfRegistryClose(registryKey);
                registryKey = nullptr;
            }
        }
    );

    RETURN_NTSTATUS_IF_TRUE(device == nullptr, STATUS_INVALID_PARAMETER);

    RETURN_NTSTATUS_IF_FAILED(WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &registryKey));

    RETURN_NTSTATUS_IF_FAILED(OpenSubRegistryKey(registryKey, registrySubKey));

    UNICODE_STRING valueName{};
    RtlInitUnicodeString(&valueName, c_SampleRateName);

    ULONG value = 0;
    ULONG resultLength = 0;

    NTSTATUS status = WdfRegistryQueryValue(registrySubKey, &valueName, sizeof(ULONG), &value, &resultLength, nullptr);
    if (NT_SUCCESS(status))
    {
        sampleRate = value;
    }
    else if (status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        status = STATUS_SUCCESS;
        sampleRate = UAC_DEFAULT_SAMPLE_RATE;
    }

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS AudioIsochronousEngine::MakeRegistoryIndexKey(
    ULONG            index,
    UNICODE_STRING * keyName,
    WCHAR *          stringBuffer
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    RtlInitEmptyUnicodeString(keyName, stringBuffer, sizeof(WCHAR) * 4);
    if (index < 0x1000)
    {
        status = RtlUnicodeStringPrintf(keyName, L"%03x", index);
    }
    else
    {
        status = STATUS_INVALID_PARAMETER;
    }
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::OpenSubRegistryKey(
    WDFKEY   registryKey,
    WDFKEY & subRegistryKey
)
{
    UNICODE_STRING subKeyName{};
    WCHAR          buffer[4]; // 000 ~ 999 + NULL

    PAGED_CODE();

    RETURN_NTSTATUS_IF_FAILED(MakeRegistoryIndexKey(0, &subKeyName, buffer));

    RETURN_NTSTATUS_IF_FAILED(WdfRegistryCreateKey(registryKey, &subKeyName, KEY_READ | KEY_WRITE, REG_OPTION_NON_VOLATILE, nullptr, WDF_NO_OBJECT_ATTRIBUTES, &subRegistryKey));

    return STATUS_SUCCESS;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
LONG AudioIsochronousEngine::AddRef(
)
{
    return InterlockedIncrement(&m_referenceCounter);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
LONG AudioIsochronousEngine::Release(
)
{
    LONG counter = InterlockedDecrement(&m_referenceCounter);
    if (counter == 0)
    {
        delete this;
    }
    return counter;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::CleanupBeforeDestroy()
{
    PAGED_CODE();

    if (m_deviceContext->IsPrepareHardwareSucceeded)
    {
        SaveInternalParametersToDeviceRegistry();

        SaveSampleRateToRegistry(m_deviceContext->Device, m_audioStreamPropertySet.AudioProperty.SampleRate);
    }
}
