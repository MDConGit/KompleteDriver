// Copyright (c) Yamaha Corporation.
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// Implement a class to manage USB streaming.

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

// The buffer sizes an ASIO program can ask for, at 44.1 and 48 kHz.
static const ULONG c_BufferPeriods[] = {8192, 4096, 2048, 1536, 1024, 768, 512, 384, 256, 192, 128, 96, 64, 48, 32, 24, 16, 12, 8, 4};


DECLARE_CONST_UNICODE_STRING(c_SuggestedBufferPeriodName, L"SuggestedBufferPeriod");
DECLARE_CONST_UNICODE_STRING(c_SampleRateName, L"SampleRate");

PAGED_CODE_SEG
static bool IsBufferPeriod(_In_ ULONG bufferPeriod)
{
    PAGED_CODE();

    for (ULONG period : c_BufferPeriods)
    {
        if (period == bufferPeriod)
        {
            return true;
        }
    }
    return false;
}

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

    ULONG desiredSampleRate = UAC_DEFAULT_SAMPLE_RATE;
    LoadSettings(desiredSampleRate);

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

    RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->GetNearestSupportedSampleRate(m_audioStreamPropertySet, desiredSampleRate));

    RETURN_NTSTATUS_IF_FAILED(ActivateAudioInterface(desiredSampleRate, true));

    RETURN_NTSTATUS_IF_FAILED(SelectAlternateInterface(IsoDirection::Out, m_audioStreamPropertySet.OutputProperty.InterfaceNumber, 0));
    RETURN_NTSTATUS_IF_FAILED(SelectAlternateInterface(IsoDirection::In, m_audioStreamPropertySet.InputProperty.InterfaceNumber, 0));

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

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::CalculateUsbLatency(
    PUAC_USB_LATENCY usbLatency
)
{
    const KA6_SEND_SETTINGS & send = m_deviceContext->Ka6SendInUse;
    const ULONG               sampleRate = m_audioStreamPropertySet.AudioProperty.SampleRate;

    PAGED_CODE();

    usbLatency->InputDriverBuffer = sampleRate * m_audioStreamPropertySet.ClassicFramesPerIrp / 1000;
    if (send.LeadEighths != 0)
    {
        usbLatency->OutputOffsetFrame = send.LeadEighths * m_deviceContext->FramesPerMs / 8;
        usbLatency->OutputDriverBuffer = static_cast<ULONG>(static_cast<ULONGLONG>(sampleRate) * (send.LeadEighths + Ka6UnevenPackets(sampleRate, send.LeadEighths)) / 8000);
        if (send.EarlyInput != 0)
        {
            usbLatency->InputDriverBuffer = sampleRate * Ka6EarlyGap(send.EarlyInput) / 8000;
        }
    }
    else
    {
        // Mixing doesn't write into queued transfers, so it needs no lead over the bus beyond the packet in progress.
        usbLatency->OutputOffsetFrame = m_deviceContext->FramesPerMs;
        usbLatency->OutputDriverBuffer = static_cast<ULONG>(static_cast<ULONGLONG>(sampleRate) * (send.Tuning.TransferMs * send.Tuning.Transfers * 1000 + send.Tuning.ReserveUs) / 1000000);
    }

    const ULONG converterDelay = Ka6GetConverterDelay(sampleRate, send.LeadEighths != 0);
    usbLatency->InputLatency = usbLatency->InputDriverBuffer + converterDelay;
    usbLatency->OutputLatency = usbLatency->OutputDriverBuffer + converterDelay;
    if (Ka6IsFastStart(send.FastOutput, sampleRate))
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

    m_audioStreamPropertySet.AudioProperty.InputAsioChannels = Layout.Channels;
    m_audioStreamPropertySet.AudioProperty.OutputAsioChannels = Layout.Channels;

    for (ULONG channel = 0; channel < Layout.Channels; channel++)
    {
        ReadChannelName(Layout.Input.ChannelNames, channel, m_inputAsioChannelName[channel]);
        ReadChannelName(Layout.Output.ChannelNames, channel, m_outputAsioChannelName[channel]);
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::ReadChannelName(
    UCHAR firstName,
    ULONG channel,
    WCHAR (&name)[UAC_MAX_CHANNEL_NAME_LENGTH]
)
{
    WDFMEMORY memory = nullptr;
    PWSTR     channelName = nullptr;

    PAGED_CODE();

    const bool     found = NT_SUCCESS(m_deviceContext->UsbAudioConfiguration->GetStringDescriptor(static_cast<UCHAR>(firstName + channel), memory, channelName));
    const NTSTATUS status = RtlStringCchCopyW(name, UAC_MAX_CHANNEL_NAME_LENGTH, found ? channelName : m_audioStreamPropertySet.AudioProperty.ProductName);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "%!FUNC! channel name [%u] truncated %!STATUS!", channel, status);
    }
    if (found)
    {
        WdfObjectDelete(memory);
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
    SELECTED_INTERFACE_AND_PIPE & selectedInterfaceAndPipe = (direction == IsoDirection::In) ? m_inputInterfaceAndPipe : m_outputInterfaceAndPipe;

    _IRQL_limited_to_(PASSIVE_LEVEL);

    PAGED_CODE();

    if (selectedInterfaceAndPipe.SelectedAlternateSetting == alternateSetting)
    {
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

    RETURN_NTSTATUS_IF_TRUE(interfaceDesc == nullptr, STATUS_INVALID_PARAMETER);

    RETURN_NTSTATUS_IF_FAILED_MSG(RetrieveDeviceInformation(m_deviceContext->Device), "RetrieveDeviceInformation failed");

    WDFUSBINTERFACE usbInterface = nullptr;
    const UCHAR     numInterfaces = WdfUsbTargetDeviceGetNumInterfaces(m_deviceContext->UsbDevice);
    for (UCHAR interfaceIndex = 0; interfaceIndex < numInterfaces; interfaceIndex++)
    {
        if (WdfUsbInterfaceGetInterfaceNumber(m_deviceContext->Pairs[interfaceIndex].UsbInterface) == interfaceNumber)
        {
            usbInterface = m_deviceContext->Pairs[interfaceIndex].UsbInterface;
            break;
        }
    }
    RETURN_NTSTATUS_IF_TRUE(usbInterface == nullptr, STATUS_INVALID_PARAMETER);

    WDF_USB_INTERFACE_SELECT_SETTING_PARAMS selectSettingParams;
    WDF_OBJECT_ATTRIBUTES                   pipeAttributes;
    WDF_USB_INTERFACE_SELECT_SETTING_PARAMS_INIT_SETTING(&selectSettingParams, alternateSetting);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&pipeAttributes, PIPE_CONTEXT);
    pipeAttributes.EvtCleanupCallback = USBAudioAcxDriverEvtPipeContextCleanup;

    // This deletes the pipes of the previous setting. USBAudioAcxDriverEvtPipeContextCleanup then clears
    // selectedInterfaceAndPipe, so fill it in afterwards.
    RETURN_NTSTATUS_IF_FAILED(WdfUsbInterfaceSelectSetting(usbInterface, &pipeAttributes, &selectSettingParams));

    selectedInterfaceAndPipe.UsbInterface = usbInterface;
    selectedInterfaceAndPipe.SelectedAlternateSetting = alternateSetting;
    selectedInterfaceAndPipe.NumberConfiguredPipes = WdfUsbInterfaceGetNumConfiguredPipes(usbInterface);
    if (selectedInterfaceAndPipe.NumberConfiguredPipes > 0)
    {
        const auto & property = (direction == IsoDirection::In) ? m_audioStreamPropertySet.InputProperty : m_audioStreamPropertySet.OutputProperty;
        selectedInterfaceAndPipe.MaximumTransferSize = property.IsoPacketSize * UAC_MAX_CLASSIC_FRAMES_PER_IRP * m_deviceContext->FramesPerMs;
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::SelectPipe(
    IsoDirection direction
)
{
    const auto &                  property = (direction == IsoDirection::In) ? m_audioStreamPropertySet.InputProperty : m_audioStreamPropertySet.OutputProperty;
    SELECTED_INTERFACE_AND_PIPE & selected = (direction == IsoDirection::In) ? m_inputInterfaceAndPipe : m_outputInterfaceAndPipe;

    PAGED_CODE();

    RETURN_NTSTATUS_IF_FAILED(SelectAlternateInterface(direction, property.InterfaceNumber, property.AlternateSetting));

    for (UCHAR pipeIndex = 0; pipeIndex < selected.NumberConfiguredPipes; pipeIndex++)
    {
        WDF_USB_PIPE_INFORMATION pipeInfo;
        WDF_USB_PIPE_INFORMATION_INIT(&pipeInfo);
        WDFUSBPIPE pipe = WdfUsbInterfaceGetConfiguredPipe(selected.UsbInterface, pipeIndex, &pipeInfo);
        if ((pipe != nullptr) && (pipeInfo.EndpointAddress == property.EndpointNumber))
        {
            selected.Pipe = pipe;
            selected.PipeInfo = pipeInfo;
            GetPipeContext(pipe)->SelectedInterfaceAndPipe = &selected;
        }
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::SetPipeInformation()
{
    PAGED_CODE();

    // Try both, even if the first one fails.
    const NTSTATUS outputStatus = SelectPipe(IsoDirection::Out);
    const NTSTATUS inputStatus = SelectPipe(IsoDirection::In);

    if (!NT_SUCCESS(outputStatus) || !NT_SUCCESS(inputStatus))
    {
        m_deviceContext->ErrorStatistics->SetBandWidthError();
        return STATUS_UNSUCCESSFUL;
    }
    m_deviceContext->ErrorStatistics->ClearBandWidthError();
    return STATUS_SUCCESS;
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

    status = SetPipeInformation();
    RETURN_NTSTATUS_IF_FAILED_MSG(status, "SetPipeInformation failed");

    RETURN_NTSTATUS_IF_TRUE_ACTION((m_inputInterfaceAndPipe.Pipe == nullptr) || (m_outputInterfaceAndPipe.Pipe == nullptr), status = STATUS_INVALID_DEVICE_STATE, status);

    // The transfer code divides by these.
    RETURN_NTSTATUS_IF_TRUE_ACTION((m_audioStreamPropertySet.InputProperty.BytesPerBlock == 0) || (m_audioStreamPropertySet.OutputProperty.BytesPerBlock == 0), status = STATUS_INVALID_DEVICE_STATE, status);

    m_streamObject = StreamObject::Create(m_deviceContext, this, m_audioStreamPropertySet.MaxIrpNumber);
    RETURN_NTSTATUS_IF_TRUE_ACTION(m_streamObject == nullptr, status = STATUS_INSUFFICIENT_RESOURCES, status);

    status = m_streamObject->CreateMixingEngineThread(HIGH_PRIORITY, 100);
    RETURN_NTSTATUS_IF_FAILED(status);

    m_rtPacketObject->ResetInternal();

    Ka6ResetSendBuffer(m_deviceContext);
    m_streamObject->SetStartIsoFrame(GetCurrentFrame(m_deviceContext));
    m_streamObject->SetIsoFrameDelay(c_FirstPacketLatency);
    m_streamObject->ResetIsoRequestCompletionTime();
    m_streamObject->ResetWakeUpTime();

    for (ULONG i = 0; i < m_audioStreamPropertySet.MaxIrpNumber; i++)
    {
        status = StartTransfer(m_streamObject, i, IsoDirection::In);
        RETURN_NTSTATUS_IF_FAILED(status);
        status = StartTransfer(m_streamObject, i, IsoDirection::Out);
        RETURN_NTSTATUS_IF_FAILED(status);
    }
    m_streamObject->SetMixingEngineThreadReady();

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS AudioIsochronousEngine::StartTransfer(
    StreamObject * streamObject,
    ULONG          index,
    IsoDirection   direction
)
{
    const SELECTED_INTERFACE_AND_PIPE & selected = (direction == IsoDirection::In) ? m_inputInterfaceAndPipe : m_outputInterfaceAndPipe;
    const ULONG                         numIsoPackets = m_audioStreamPropertySet.ClassicFramesPerIrp * m_deviceContext->FramesPerMs;
    bool                                sent = false;

    PAGED_CODE();

    RETURN_NTSTATUS_IF_TRUE(!m_contiguousMemory->IsValid(index, direction), STATUS_INVALID_PARAMETER);

    // The data buffer MDL is built over the maximum transfer size, so that must never exceed the memory allocated for this
    // direction. If the pipe and packet sizes are inconsistent, fail the stream start instead of describing memory
    // past the end of the buffer.
    RETURN_NTSTATUS_IF_TRUE(selected.MaximumTransferSize > m_contiguousMemory->GetSize(direction), STATUS_INVALID_BUFFER_SIZE);

    RETURN_NTSTATUS_IF_TRUE(streamObject->GetTransferObject(index, direction) != nullptr, STATUS_INVALID_DEVICE_STATE);

    TransferObject * transferObject = TransferObject::Create(m_deviceContext, this, streamObject, index, direction);
    RETURN_NTSTATUS_IF_TRUE(transferObject == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    const NTSTATUS status = transferObject->AttachDataBuffer(m_contiguousMemory->GetDataBuffer(index, direction), numIsoPackets, selected.PipeInfo.MaximumPacketSize, selected.MaximumTransferSize);
    if (!NT_SUCCESS(status))
    {
        transferObject->Release();
        RETURN_NTSTATUS_IF_FAILED_MSG(status, "AttachDataBuffer failed");
    }

    streamObject->SetTransferObject(index, direction, transferObject);
    transferObject->Reset();

    RETURN_NTSTATUS_IF_FAILED_MSG(InitializeIsoUrb(streamObject, transferObject, numIsoPackets), "InitializeIsoUrb failed");
    RETURN_NTSTATUS_IF_FAILED_MSG(transferObject->SendIsochronousRequest(direction, USBAudioAcxDriverEvtIsoRequestCompletionRoutine, false, sent), "SendIsochronousRequest failed");

    return STATUS_SUCCESS;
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
    const SELECTED_INTERFACE_AND_PIPE & interfaceAndPipe = (direction == IsoDirection::In) ? m_inputInterfaceAndPipe : m_outputInterfaceAndPipe;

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

    transferObject->SetReceivedSamples(transferredSamplesInThisIrp);

    transferObject->CompensatePresentOutput(transferredSamplesInThisIrp);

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

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
AudioIsochronousEngine::StopIsoStream()
{
    NTSTATUS status = STATUS_SUCCESS;
    PAGED_CODE();

    InterlockedExchange(&m_startCounterIsoStream, 0);
    // cancel irp
    if (m_streamObject != nullptr)
    {
        m_streamObject->TerminateMixingEngineThread();

        status = m_streamObject->CancelRequestAll();

        AbortPipes(IsoDirection::In);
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
        ULONGLONG periodQPC = 0ULL;

        streamObject->CompleteRequest(transferObject->GetDirection(), currentTimeUs, qpcPosition, periodQPC);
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
            streamObject->Ka6WakeWhenBothDone();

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
{
    ULONG    count;
    NTSTATUS status;

    PAGED_CODE();

    //
    // initialize variables
    //

    SELECTED_INTERFACE_AND_PIPE & selectedInterfaceAndPipe = (direction == IsoDirection::In) ? m_inputInterfaceAndPipe : m_outputInterfaceAndPipe;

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

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::AddCircuit(
    WDFDEVICE device,
    bool      isInput
)
{
    ACXCIRCUIT & circuit = isInput ? m_captureCircuit : m_renderCircuit;
    ACXCIRCUIT   newCircuit = nullptr;

    PAGED_CODE();

    DECLARE_UNICODE_STRING_SIZE(circuitName, CIRCUITNAMELENGTH);

    if (m_usbAudioStreamInterfaceGroup->CanSetSampleFrequency())
    {
        RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringPrintf(&circuitName, isInput ? CAPTURECIRCUITNAME : RENDERCIRCUITNAME, 0));
    }
    else
    {
        // An external clock decides the sample rate. With the rate in the name, the default format follows changes to it.
        ULONG sampleRate = 0;
        RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->GetCurrentSampleFrequency(sampleRate));
        RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringPrintf(&circuitName, isInput ? CAPTURECIRCUITNAME_SAMPLERATE : RENDERCIRCUITNAME_SAMPLERATE, 0, sampleRate));
    }

    RETURN_NTSTATUS_IF_FAILED(Codec_CreateCircuit(isInput, device, &circuitName, this, newCircuit));
    circuit = newCircuit;

    // Windows sees the circuit once the device is powered up.
    return AcxDeviceAddCircuit(device, circuit);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::RemoveCircuits(
    WDFDEVICE device
)
{
    PAGED_CODE();

    if (m_renderCircuit != nullptr)
    {
        (void)AcxDeviceRemoveCircuit(device, m_renderCircuit);
    }
    if (m_captureCircuit != nullptr)
    {
        (void)AcxDeviceRemoveCircuit(device, m_captureCircuit);
    }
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

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::StreamPrepareHardware(
    bool            isInput,
    ULONG           deviceIndex,
    CStreamEngine * streamEngine
)
{
    PAGED_CODE();

    RETURN_NTSTATUS_IF_TRUE(deviceIndex >= Layout.StereoPairs, STATUS_INVALID_PARAMETER);

    AcquireStreamEngineWaitLock();
    CStreamEngine *& slot = m_streamEngines[isInput][deviceIndex];
    const bool       isFree = (slot == nullptr);
    if (isFree)
    {
        slot = streamEngine;
    }
    ReleaseStreamEngineWaitLock();

    return isFree ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::StreamReleaseHardware(
    bool            isInput,
    ULONG           deviceIndex,
    CStreamEngine * streamEngine
)
{
    PAGED_CODE();

    // Clear the slot only if it holds the caller's stream engine. A second stream on the same endpoint
    // fails before it takes the slot, and its cleanup must not detach the stream that is running.
    AcquireStreamEngineWaitLock();
    if ((deviceIndex < Layout.StereoPairs) && (m_streamEngines[isInput][deviceIndex] == streamEngine))
    {
        m_streamEngines[isInput][deviceIndex] = nullptr;
    }
    ReleaseStreamEngineWaitLock();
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

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::StreamSetDataFormat(
    bool          isInput,
    ULONG         deviceIndex,
    ACXDATAFORMAT dataFormat
)
{
    bool isMatched = false;

    PAGED_CODE();

    AcquireStreamWaitLock();
    auto releaseLock = wil::scope_exit([&]() { ReleaseStreamWaitLock(); });

    RETURN_NTSTATUS_IF_FAILED(IsCurrentDataFormatLocked(dataFormat, isMatched));
    if (isMatched)
    {
        return STATUS_SUCCESS;
    }

    const ULONG requestedRate = AcxDataFormatGetSampleRate(dataFormat);
    const ULONG previousRate = m_audioStreamPropertySet.AudioProperty.SampleRate;
    const bool  isStaleRate = (m_ka6PreviousRate != 0) && (requestedRate == m_ka6PreviousRate) && ((KeQueryInterruptTime() - m_ka6RateChangedAt) < KA6_STALE_RATE_TIME);
    if ((m_asioOwner != nullptr) || isStaleRate)
    {
        return STATUS_NOT_SUPPORTED;
    }

    if ((m_streamObject != nullptr) && ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0)))
    {
        StopIsoStream();
    }

    const NTSTATUS status = ActivateAudioInterface(requestedRate);

    // The other streams stay silent until they run again with the new rate. If the change succeeded, they're told
    // about it below. It can also fail after the rate has changed, for example when an alternate setting can't be
    // selected. The mixing thread stopped with the isochronous stream, so nothing copies until it restarts.
    if (m_audioStreamPropertySet.AudioProperty.SampleRate != previousRate)
    {
        m_rtPacketObject->Pause();
    }

    // Restart the streams that were running, with the new settings, or with the previous
    // ones if the change failed, so a refused format doesn't stop the other clients.
    if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
    {
        StartIsoStream();
    }
    RETURN_NTSTATUS_IF_FAILED(status);

    ACXCIRCUIT circuit = isInput ? m_captureCircuit : m_renderCircuit;
    return NotifySampleRate(previousRate, (circuit != nullptr) ? AcxCircuitGetPinById(circuit, deviceIndex * CodecPinCount + CodecHostPin) : nullptr);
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
    }

Exit_BeforeWaitLockRelease:
    ReleaseStreamWaitLock();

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
    if (m_startCounterWdmAudio)
    {
        InterlockedDecrement(&m_startCounterWdmAudio);
        if ((m_startCounterAsio == 0) && (m_startCounterWdmAudio == 0))
        {
            status = StopIsoStream();
        }
    }

    ReleaseStreamWaitLock();

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::StreamGetCurrentPacket(
    bool   isInput,
    ULONG  deviceIndex,
    PULONG currentPacket
)
{
    PAGED_CODE();

    return m_rtPacketObject->GetCurrentPacket(isInput, deviceIndex, currentPacket);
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

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::StreamResetCurrentPacket(
    bool  isInput,
    ULONG deviceIndex
)
{
    PAGED_CODE();

    m_rtPacketObject->ResetCurrentPacket(isInput, deviceIndex);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::StreamGetCapturePacket(
    ULONG      deviceIndex,
    PULONG     lastCapturePacket,
    PULONGLONG qpcPacketStart
)
{
    PAGED_CODE();

    return m_rtPacketObject->GetCapturePacket(deviceIndex, lastCapturePacket, qpcPacketStart);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::StreamGetPresentationPosition(
    bool       isInput,
    ULONG      deviceIndex,
    PULONGLONG positionInBlocks,
    PULONGLONG qpcPosition
)
{
    PAGED_CODE();

    return m_rtPacketObject->GetPresentationPosition(isInput, deviceIndex, positionInBlocks, qpcPosition);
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
    const ULONG             bufferPeriod = m_audioStreamPropertySet.SuggestedBufferPeriod;

    Ka6GetSendSettings(m_deviceContext, bufferPeriod, isAsio, &settings);
    if (RtlCompareMemory(&settings, &inUse, sizeof(settings)) == sizeof(settings))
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

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS AudioIsochronousEngine::ChangeSampleRate(
    ULONG desiredSampleRate
)
{
    PAGED_CODE();

    AcquireStreamWaitLock();
    auto releaseLock = wil::scope_exit([&]() { ReleaseStreamWaitLock(); });

    // Refuse before anything is stopped: an external clock decides the rate.
    if (!m_usbAudioStreamInterfaceGroup->CanSetSampleFrequency())
    {
        ULONG clockRate = 0;
        RETURN_NTSTATUS_IF_FAILED(m_usbAudioStreamInterfaceGroup->GetCurrentSampleFrequency(clockRate));
        if (clockRate != desiredSampleRate)
        {
            return STATUS_NOT_SUPPORTED;
        }
    }

    // Goes back to the previous rate and restarts the stream if this fails.
    const ULONG previousRate = m_audioStreamPropertySet.AudioProperty.SampleRate;
    RETURN_NTSTATUS_IF_FAILED(ActivateAudioInterfaceWithStreamStopped(desiredSampleRate));

    if (previousRate != desiredSampleRate)
    {
        m_ka6PreviousRate = previousRate;
        m_ka6RateChangedAt = KeQueryInterruptTime();
    }
    if ((m_asioOwner != nullptr) && (m_asioBufferObject != nullptr))
    {
        m_asioBufferObject->SetRecDeviceStatus(DeviceStatuses::SampleRateChanged);
    }

    return NotifySampleRate(previousRate);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS AudioIsochronousEngine::GetAsioOwnership(
    WDFFILEOBJECT fileObject
)
{
    PAGED_CODE();

    RETURN_NTSTATUS_IF_TRUE(fileObject == nullptr, STATUS_INVALID_DEVICE_REQUEST);

    AcquireStreamWaitLock();
    auto releaseLock = wil::scope_exit([&]() {
        Ka6ApplySendSettings(m_asioOwner != nullptr);
        ReleaseStreamWaitLock();
    });

    if ((m_asioOwner != nullptr) || m_ka6IsClosed)
    {
        return STATUS_ACCESS_DENIED;
    }

    Ka6ApplySendSettings(true);

    const ULONG previousRate = m_audioStreamPropertySet.AudioProperty.SampleRate;
    RETURN_NTSTATUS_IF_FAILED(ActivateAudioInterfaceWithStreamStopped(previousRate));

    m_asioOwner = fileObject;
    GetFileContext(fileObject)->DeviceContext = m_deviceContext;

    return NotifySampleRate(previousRate);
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

    bufferPeriod = m_audioStreamPropertySet.SuggestedBufferPeriod;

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

    if (bufferPeriod != m_audioStreamPropertySet.SuggestedBufferPeriod)
    {
        // Reject an unknown period before stopping anything, so a bad request leaves running streams alone.
        IF_TRUE_ACTION_JUMP(!IsBufferPeriod(bufferPeriod), status = STATUS_INVALID_PARAMETER;, Exit_BeforeWaitLockRelease);

        if ((m_startCounterAsio != 0) || (m_startCounterWdmAudio != 0))
        {
            StopIsoStream();
        }

        UpdateFramesPerIrp(bufferPeriod, m_asioOwner != nullptr);

        m_audioStreamPropertySet.SuggestedBufferPeriod = bufferPeriod;
        SaveSettings(); // keep it over a restart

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
    // m_audioStreamPropertySet.SuggestedBufferPeriod represents the value before applying sample rate-dependent coefficients, so it is not used here.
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
    // m_audioStreamPropertySet.SuggestedBufferPeriod represents the value before applying sample rate-dependent coefficients, so it is not used here.
    // Instead, use m_blockFrames, which has already been adjusted on the ASIO driver side, and treat it as the latency.
    //
    outputLatency = m_audioStreamPropertySet.AudioProperty.OutputLatencyOffset;

    ReleaseStreamWaitLock();

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::NotifySampleRate(
    ULONG  previousRate,
    ACXPIN requestingPin
)
{
    const ULONG sampleRate = m_audioStreamPropertySet.AudioProperty.SampleRate;

    PAGED_CODE();

    if (sampleRate == previousRate)
    {
        return STATUS_SUCCESS;
    }

    const ACXCIRCUIT circuits[] = {m_renderCircuit, m_captureCircuit};
    for (ACXCIRCUIT circuit : circuits)
    {
        for (ULONG pair = 0; (circuit != nullptr) && (pair < Layout.StereoPairs); ++pair)
        {
            ACXPIN pin = AcxCircuitGetPinById(circuit, pair * CodecPinCount + CodecHostPin);
            if ((pin != nullptr) && (pin != requestingPin))
            {
                RETURN_NTSTATUS_IF_FAILED(Ka6NotifySampleRate(pin, sampleRate));
            }
        }
    }
    return STATUS_SUCCESS;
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
AudioIsochronousEngine::GetStreamEngine(
    bool  isInput,
    ULONG deviceIndex
) const noexcept
{
    return (deviceIndex < Layout.StereoPairs) ? m_streamEngines[isInput][deviceIndex] : nullptr;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void AudioIsochronousEngine::UpdateFramesPerIrp(
    ULONG bufferPeriod,
    bool  isAsio
)
{
    KA6_SEND_SETTINGS settings{};

    PAGED_CODE();

    // Every caller has stopped the stream, so nothing is between the two ways of sending.
    Ka6GetSendSettings(m_deviceContext, bufferPeriod, isAsio, &settings);
    m_deviceContext->Ka6SendInUse = settings;
    m_deviceContext->Ka6FillBeforeSend = (settings.LeadEighths == 0);
    m_audioStreamPropertySet.ClassicFramesPerIrp = settings.Tuning.TransferMs;
    m_audioStreamPropertySet.MaxIrpNumber = settings.Tuning.Transfers;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::LoadSettings(
    ULONG & sampleRate
)
{
    WDFKEY key = nullptr;
    ULONG  bufferPeriod = UAC_DEFAULT_ASIO_BUFFER_SIZE;
    ULONG  value = 0;

    PAGED_CODE();

    sampleRate = UAC_DEFAULT_SAMPLE_RATE;
    if (NT_SUCCESS(OpenSettingsKey(key)))
    {
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &c_SuggestedBufferPeriodName, &value)) && IsBufferPeriod(value))
        {
            bufferPeriod = value;
        }
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &c_SampleRateName, &value)))
        {
            sampleRate = value;
        }
        WdfRegistryClose(key);
    }

    m_audioStreamPropertySet.SuggestedBufferPeriod = bufferPeriod;
    UpdateFramesPerIrp(bufferPeriod, false);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void AudioIsochronousEngine::SaveSettings()
{
    WDFKEY key = nullptr;

    PAGED_CODE();

    if (NT_SUCCESS(OpenSettingsKey(key)))
    {
        (void)WdfRegistryAssignULong(key, &c_SuggestedBufferPeriodName, m_audioStreamPropertySet.SuggestedBufferPeriod);
        (void)WdfRegistryAssignULong(key, &c_SampleRateName, m_audioStreamPropertySet.AudioProperty.SampleRate);
        WdfRegistryClose(key);
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
AudioIsochronousEngine::OpenSettingsKey(
    WDFKEY & settingsKey
)
{
    DECLARE_CONST_UNICODE_STRING(subKeyName, L"000");
    WDFKEY deviceKey = nullptr;

    PAGED_CODE();

    RETURN_NTSTATUS_IF_FAILED(WdfDeviceOpenRegistryKey(m_deviceContext->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &deviceKey));
    const NTSTATUS status = WdfRegistryCreateKey(deviceKey, &subKeyName, KEY_READ | KEY_WRITE, REG_OPTION_NON_VOLATILE, nullptr, WDF_NO_OBJECT_ATTRIBUTES, &settingsKey);
    WdfRegistryClose(deviceKey);

    return status;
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
        SaveSettings();
    }
}
