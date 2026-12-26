// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    CircuitCommon.cpp

Abstract:

    Circuit Common.
    This file implements common routines for the Render Circuit and the Capture Circuit.

Environment:

    Kernel-mode Driver Framework

--*/

#include "Private.h"
#include "Public.h"
#include <ks.h>
#include <mmsystem.h>
#include <ksmedia.h>
#include "StreamEngine.h"
#include "CircuitHelper.h"
#include "Device.h"
#include "Common.h"
#include "UAC_User.h"
#include "USBAudioConfiguration.h"
#include "AudioIsochronousEngine.h"

#ifndef __INTELLISENSE__
#include "CircuitCommon.tmh"
#endif

#pragma warning(disable : 4127)

//
//  Local function prototypes
//

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS Codec_AddAudioDummyJackToBridgePin(
    _In_ ACXPIN Pin
)
{
    ACX_JACK_CALLBACKS    jackCallbacks{};
    ACX_JACK_CONFIG       jackCfg{};
    ACXJACK               jack{};
    PJACK_CONTEXT         jackContext = nullptr;
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    //
    // Add audio jack to bridge pin.
    // For more information on audio jack see: https://docs.microsoft.com/en-us/windows/win32/api/devicetopology/ns-devicetopology-ksjack_description
    //
    ACX_JACK_CALLBACKS_INIT(&jackCallbacks);
    jackCallbacks.EvtAcxJackRetrievePresenceState = EvtJackRetrievePresence;

    ACX_JACK_CONFIG_INIT(&jackCfg);
    jackCfg.Description.ChannelMapping = 0;
    jackCfg.Description.Color = RGB(0, 0, 0);
    jackCfg.Description.ConnectionType = AcxConnTypeUnknown;
    jackCfg.Description.GeoLocation = AcxGeoLocNotApplicable;
    jackCfg.Description.GenLocation = AcxGenLocOther;
    jackCfg.Description.PortConnection = AcxPortConnUnknown;
    jackCfg.Flags = AcxJackConfigJackDetection;
    jackCfg.Callbacks = &jackCallbacks;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, JACK_CONTEXT);
    attributes.ParentObject = Pin;

    RETURN_NTSTATUS_IF_FAILED(AcxJackCreate(Pin, &attributes, &jackCfg, &jack));

    ASSERT(jack != nullptr);
    jackContext = GetJackContext(jack);
    ASSERT(jackContext);
    jackContext->IsConnected = TRUE;

    PCODEC_PIN_CONTEXT pinContext = GetCodecPinContext(Pin);
    pinContext->jack = jack;

    RETURN_NTSTATUS_IF_FAILED(AcxPinAddJacks(Pin, &jack, 1));
    return STATUS_SUCCESS;
}

///////////////////////////////////////////////////////////
//
// For more information on mute element see: https://docs.microsoft.com/en-us/windows-hardware/drivers/audio/ksnodetype-mute
//

///////////////////////////////////////////////////////////
//
// For more information on volume element see: https://docs.microsoft.com/en-us/windows-hardware/drivers/audio/ksnodetype-volume
//

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
Codec_AllocateSupportedFormats(
    AudioIsochronousEngine *    AudioIsochronousEngine,
    WDFDEVICE                   Device,
    ACXPIN                      Pin,
    ACXCIRCUIT                  Circuit,
    const ULONG                 SupportedSampleRate,
    const ULONG                 Channels
)
{
    NTSTATUS                            status = STATUS_SUCCESS;
    ACXDATAFORMAT                       acxDataFormat{};
    ACXDATAFORMAT                       currentDataFormat = nullptr;
    ACXDATAFORMATLIST                   formatList;

    PAGED_CODE();

    // The format the device runs at while the pin is created. It becomes the pin's default format below.
    const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet = AudioIsochronousEngine->GetAudioStreamPropertySet();

    ///////////////////////////////////////////////////////////
    //
    // Define supported formats for the host pin.
    //

    //
    // The raw processing mode list is associated with each single circuit
    // by ACX. The driver uses this DDI to retrieve the built-in raw
    // data-format list.
    //
    formatList = AcxPinGetRawDataFormatList(Pin);
    RETURN_NTSTATUS_IF_TRUE(formatList == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    //
    // Register ACXDATAFORMAT objects in ascending order to ensure that Windows correctly evaluates KSDATARANGE_AUDIO.
    //
    for (ULONG mask = 1, index = 0; mask != 0; mask <<= 1, index++)
    {
        if (mask & SupportedSampleRate)
        {
            ULONG sampleRate = GetSampleRateFromIndex(index);

            ///////////////////////////////////////////////////////////
            //
            // Allocate the formats this circuit supports.
            //
            KSDATAFORMAT_WAVEFORMATEXTENSIBLE waveFormat;
            Ka6BuildWaveFormat(sampleRate, Channels, waveFormat);
            RETURN_NTSTATUS_IF_FAILED(AllocateFormat(&waveFormat, Circuit, Device, &acxDataFormat));

            // The driver uses this DDI to add data formats to the raw
            // processing mode list associated with the current circuit.
            RETURN_NTSTATUS_IF_FAILED(AcxDataFormatListAddDataFormat(formatList, acxDataFormat));

            if (sampleRate == audioStreamPropertySet.AudioProperty.SampleRate)
            {
                currentDataFormat = acxDataFormat;
            }
        }
    }

    // ACX makes the first format in the list the default, which is the lowest sample rate.
    // Windows uses the default format for new endpoints, so set it to the format the device is running at.
    if (currentDataFormat != nullptr)
    {
        NTSTATUS assignStatus = AcxDataFormatListAssignDefaultDataFormat(formatList, currentDataFormat);
        if (!NT_SUCCESS(assignStatus))
        {
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_CIRCUIT, "%!FUNC! AcxDataFormatListAssignDefaultDataFormat failed, %!STATUS!", assignStatus);
        }
    }
    else
    {
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_CIRCUIT, "%!FUNC! no supported format matches the current sample rate %u", audioStreamPropertySet.AudioProperty.SampleRate);
    }

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
VOID Codec_EvtPinContextCleanup(
    WDFOBJECT WdfPin
)
/*++

Routine Description:

    In this callback, it cleans up pin context.

Arguments:

    WdfDevice - WDF device object

Return Value:

    nullptr

--*/
{
    CODEC_PIN_CONTEXT * pinContext = GetCodecPinContext(WdfPin);
    ASSERT(pinContext);

    if (pinContext->AudioIsochronousEngine != nullptr)
    {
        pinContext->AudioIsochronousEngine->Release();
        pinContext->AudioIsochronousEngine = nullptr;
    }
}

PAGED_CODE_SEG
static NTSTATUS Ka6CreatePin(
    _In_ AudioIsochronousEngine * audioIsochronousEngine,
    _In_ WDFDEVICE                device,
    _In_ ACXCIRCUIT               circuit,
    _Out_ ACXPIN &                pin,
    _In_ ACX_PIN_CONFIG &         config,
    _In_ CODEC_PIN_TYPE           type,
    _In_ ULONG                    deviceIndex,
    _In_ ULONG                    channel,
    _In_ ULONG                    channelsCount,
    _In_ UCHAR                    channelNames,
    _In_ UCHAR                    terminalId
)
{
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CODEC_PIN_CONTEXT);
    attributes.EvtCleanupCallback = Codec_EvtPinContextCleanup;
    attributes.ParentObject = circuit;

    RETURN_NTSTATUS_IF_FAILED(AcxPinCreate(circuit, &attributes, &config, &pin));

    CODEC_PIN_CONTEXT * pinContext = GetCodecPinContext(pin);
    ASSERT(pinContext);
    pinContext->Device = device;
    pinContext->CodecPinType = type;
    pinContext->DeviceIndex = deviceIndex;
    pinContext->Channel = channel;
    pinContext->NumOfChannelsPerDevice = channelsCount;
    pinContext->AudioIsochronousEngine = audioIsochronousEngine;
    pinContext->AudioIsochronousEngine->AddRef();
    pinContext->ChannelNames = channelNames;
    pinContext->TerminalID = terminalId;

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS Codec_CreateRenderPin(
    AudioIsochronousEngine * AudioIsochronousEngine,
    WDFDEVICE                Device,
    ACXCIRCUIT               Circuit,
    ACXPIN &                 Pin,
    ULONG                    Id,
    ULONG                    DeviceIndex,
    ULONG                    Channel,
    ULONG                    ChannelsCount
)
{
    ACX_PIN_CONFIG        pinCfg{};

    PAGED_CODE();

    ///////////////////////////////////////////////////////////
    //
    // Create Render Pin.
    //

    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Id = Id;
    pinCfg.Type = AcxPinTypeSink;
    // The driver keeps one stream per endpoint, so the audio engine must reuse the open stream instead of adding one.
    pinCfg.MaxStreams = 1;
    pinCfg.Communication = AcxPinCommunicationSink;
    pinCfg.Category = &KSCATEGORY_AUDIO;

    return Ka6CreatePin(AudioIsochronousEngine, Device, Circuit, Pin, pinCfg, CodecPinTypeHost, DeviceIndex, Channel, ChannelsCount, 0, USBAudioConfiguration::InvalidID);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS Codec_CreateBridgePin(
    AudioIsochronousEngine * AudioIsochronousEngine,
    WDFDEVICE                Device,
    ACXCIRCUIT               Circuit,
    ACXPIN &                 Pin,
    ULONG                    Id,
    ULONG                    DeviceIndex,
    ULONG                    Channel,
    ULONG                    ChannelsCount,
    USHORT                   TerminalType,
    UCHAR                    TerminalID
)
{
    ACX_PIN_CONFIG        pinCfg{};
    ACX_PIN_CALLBACKS     pinCallbacks{};
    UCHAR                 channelNames = 0;

    PAGED_CODE();

    ///////////////////////////////////////////////////////////
    //
    // Create Device Bridge Pin.
    //
    ACX_PIN_CALLBACKS_INIT(&pinCallbacks);
    channelNames = AudioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.ChannelNames;
    pinCallbacks.EvtAcxPinRetrieveName = CodecR_EvtAcxPinRetrieveName;

    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Id = Id;
    pinCfg.Type = AcxPinTypeSource;
    pinCfg.Communication = AcxPinCommunicationNone;

    //
    // When category is KSNODETYPE_SPEAKER, the name given by
    // EvtAcxPinRetrieveName is not used and becomes Speaker.
    //
    // To solve this problem, when category is KSNODETYPE_SPEAKER and
    // the name of EvtAcxPinRetrieveName is valid, change it to
    // KSNODETYPE_LINE_CONNECTOR.
    //
    if (IsEqualGUID(*ConvertTerminalType(TerminalType), KSNODETYPE_SPEAKER))
    {
        pinCfg.Category = &KSNODETYPE_LINE_CONNECTOR;
    }
    else
    {
        pinCfg.Category = ConvertTerminalType(TerminalType);
    }

    pinCfg.PinCallbacks = &pinCallbacks;

    return Ka6CreatePin(AudioIsochronousEngine, Device, Circuit, Pin, pinCfg, CodecPinTypeDevice, DeviceIndex, Channel, ChannelsCount, channelNames, TerminalID);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS Codec_CreateCaptureStreamingPin(
    AudioIsochronousEngine * AudioIsochronousEngine,
    WDFDEVICE                Device,
    ACXCIRCUIT               Circuit,
    ACXPIN &                 Pin,
    ULONG                    Id,
    ULONG                    DeviceIndex,
    ULONG                    Channel,
    ULONG                    ChannelsCount
)
{
    ACX_PIN_CONFIG        pinCfg{};

    PAGED_CODE();

    ///////////////////////////////////////////////////////////
    //
    // Create capture streaming pin.
    //
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Id = Id;
    pinCfg.Type = AcxPinTypeSource;
    // The driver keeps one stream per endpoint, so the audio engine must reuse the open stream instead of adding one.
    pinCfg.MaxStreams = 1;
    pinCfg.Communication = AcxPinCommunicationSink;
    pinCfg.Category = &KSCATEGORY_AUDIO;

    return Ka6CreatePin(AudioIsochronousEngine, Device, Circuit, Pin, pinCfg, CodecPinTypeHost, DeviceIndex, Channel, ChannelsCount, 0, USBAudioConfiguration::InvalidID);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS Codec_CreateCaptureEndpointPin(
    AudioIsochronousEngine * AudioIsochronousEngine,
    WDFDEVICE                Device,
    ACXCIRCUIT               Circuit,
    ACXPIN &                 Pin,
    ULONG                    Id,
    ULONG                    DeviceIndex,
    ULONG                    Channel,
    ULONG                    ChannelsCount,
    USHORT                   TerminalType,
    UCHAR                    TerminalID
)
{
    ACX_PIN_CONFIG        pinCfg{};
    ACX_PIN_CALLBACKS     pinCallbacks{};
    UCHAR                 channelNames = 0;

    PAGED_CODE();

    ///////////////////////////////////////////////////////////
    //
    // Create capture endpoint pin.
    //
    ACX_PIN_CALLBACKS_INIT(&pinCallbacks);
    channelNames = AudioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.ChannelNames;
    pinCallbacks.EvtAcxPinRetrieveName = CodecC_EvtAcxPinRetrieveName;

    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSink;
    pinCfg.Id = Id;
    pinCfg.Communication = AcxPinCommunicationNone;
    pinCfg.Category = ConvertTerminalType(TerminalType);
    pinCfg.PinCallbacks = &pinCallbacks;

    return Ka6CreatePin(AudioIsochronousEngine, Device, Circuit, Pin, pinCfg, CodecPinTypeDevice, DeviceIndex, Channel, ChannelsCount, channelNames, TerminalID);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
Codec_CreateStream(
    bool            isInput,
    WDFDEVICE       Device,
    ACXCIRCUIT      Circuit,
    ACXPIN          Pin,
    PACXSTREAM_INIT StreamInit,
    ACXDATAFORMAT   StreamFormat
)
{
    NTSTATUS                status;
    PDEVICE_CONTEXT         deviceContext;
    WDF_OBJECT_ATTRIBUTES   attributes{};
    ACXSTREAM               stream;
    STREAMENGINE_CONTEXT *  streamContext;
    ACX_STREAM_CALLBACKS    streamCallbacks;
    ACX_RT_STREAM_CALLBACKS rtCallbacks;
    CStreamEngine *         streamEngine = nullptr;
    PCODEC_PIN_CONTEXT      pinContext;
    CODEC_CIRCUIT_CONTEXT * circuitContext;
    ACXDATAFORMAT           convertedDataFormat = nullptr;

    auto circuitCreateStreamScope = wil::scope_exit([&]() {
        if (convertedDataFormat != nullptr)
        {
            WdfObjectDelete(convertedDataFormat);
            convertedDataFormat = nullptr;
        }
        if (streamEngine != nullptr)
        {
            delete streamEngine;
            streamEngine = nullptr;
        }
    });

    PAGED_CODE();

    ACXDATAFORMAT selectedDataFormat = StreamFormat;
    if (GetFormatTagFromAcxDataFormat(StreamFormat) != WAVE_FORMAT_EXTENSIBLE)
    {
        status = ConvertWaveFormatExToWaveFormatExtensible(Device, Circuit, StreamFormat, convertedDataFormat);
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "ConvertWaveFormatExToWaveFormatExtensible %!STATUS!", status);
        if (!NT_SUCCESS(status))
        {
            return status;
        }
        selectedDataFormat = convertedDataFormat;
    }
    //
    // From here on, use selectedDataFormat only. StreamFormat is cleared so that it is not used by mistake.
    // This only clears the local copy of the parameter; StreamFormat is owned by ACX and must not be deleted by the driver.
    //
    StreamFormat = nullptr;

    ASSERT(Circuit != nullptr);
    circuitContext = GetCircuitContext(Circuit);
    ASSERT(circuitContext);
    ASSERT(circuitContext->AudioIsochronousEngine);

    deviceContext = GetDeviceContext(Device);
    ASSERT(deviceContext != nullptr);

    pinContext = GetCodecPinContext(Pin);

    if (circuitContext->AudioIsochronousEngine->HasAsioOwnership())
    {
        ACXDATAFORMAT dataFormat = nullptr;
        ACXDATAFORMAT stereoDataFormat = nullptr;
        auto          hasAsioOwnershipScope = wil::scope_exit([&]() {
            if (stereoDataFormat != nullptr)
            {
                WdfObjectDelete(stereoDataFormat);
                stereoDataFormat = nullptr;
            }
            if (dataFormat != nullptr)
            {
                WdfObjectDelete(dataFormat);
                dataFormat = nullptr;
            }
        });

        status = circuitContext->AudioIsochronousEngine->GetCurrentDataFormat(isInput, dataFormat);
        RETURN_NTSTATUS_IF_FAILED(status);

        RETURN_NTSTATUS_IF_FAILED(SplitAcxDataFormatByDeviceChannels(Device, Circuit, pinContext->NumOfChannelsPerDevice, stereoDataFormat, dataFormat));

        if (!AcxDataFormatIsEqual(stereoDataFormat, selectedDataFormat))
        {
            status = STATUS_NOT_SUPPORTED;
            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Exit %!STATUS!", status);
            return status;
        }
    }

    //
    // Init streaming callbacks.
    //
    ACX_STREAM_CALLBACKS_INIT(&streamCallbacks);
    streamCallbacks.EvtAcxStreamPrepareHardware = EvtStreamPrepareHardware;
    streamCallbacks.EvtAcxStreamReleaseHardware = EvtStreamReleaseHardware;
    streamCallbacks.EvtAcxStreamRun = EvtStreamRun;
    streamCallbacks.EvtAcxStreamPause = EvtStreamPause;

    RETURN_NTSTATUS_IF_FAILED(AcxStreamInitAssignAcxStreamCallbacks(StreamInit, &streamCallbacks));

    //
    // Init RT streaming callbacks.
    //
    ACX_RT_STREAM_CALLBACKS_INIT(&rtCallbacks);
    rtCallbacks.EvtAcxStreamGetHwLatency = EvtStreamGetHwLatency;
    rtCallbacks.EvtAcxStreamAllocateRtPackets = EvtStreamAllocateRtPackets;
    rtCallbacks.EvtAcxStreamFreeRtPackets = EvtStreamFreeRtPackets;
    if (isInput)
    {
        rtCallbacks.EvtAcxStreamGetCapturePacket = CodecC_EvtStreamGetCapturePacket;
    }
    else
    {
        rtCallbacks.EvtAcxStreamSetRenderPacket = CodecR_EvtStreamSetRenderPacket;
    }
    rtCallbacks.EvtAcxStreamGetCurrentPacket = EvtStreamGetCurrentPacket;
    rtCallbacks.EvtAcxStreamGetPresentationPosition = EvtStreamGetPresentationPosition;

    RETURN_NTSTATUS_IF_FAILED(AcxStreamInitAssignAcxRtStreamCallbacks(StreamInit, &rtCallbacks));

    //
    // Buffer notifications are supported.
    //
    AcxStreamInitSetAcxRtStreamSupportsNotifications(StreamInit);

    //
    // Create the stream.
    //
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, STREAMENGINE_CONTEXT);
    attributes.EvtDestroyCallback = EvtStreamDestroy;
    RETURN_NTSTATUS_IF_FAILED(AcxRtStreamCreate(Device, Circuit, &attributes, &StreamInit, &stream));

    if (convertedDataFormat != nullptr)
    {
        RETURN_NTSTATUS_IF_FAILED(DuplicateAcxDataFormat(Device, stream, selectedDataFormat, convertedDataFormat));
    }

    //
    // Create the virtual streaming engine which will control
    // streaming logic for the circuit.
    //
    if (isInput)
    {
        streamEngine = new (POOL_FLAG_NON_PAGED, DRIVER_TAG) CCaptureStreamEngine(deviceContext, circuitContext->AudioIsochronousEngine, stream, selectedDataFormat, pinContext->DeviceIndex, pinContext->Channel, pinContext->NumOfChannelsPerDevice);
    }
    else
    {
        streamEngine = new (POOL_FLAG_NON_PAGED, DRIVER_TAG) CRenderStreamEngine(deviceContext, circuitContext->AudioIsochronousEngine, stream, selectedDataFormat, pinContext->DeviceIndex, pinContext->Channel, pinContext->NumOfChannelsPerDevice, FALSE);
    }
    RETURN_NTSTATUS_IF_TRUE(streamEngine == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    streamContext = GetStreamEngineContext(stream);
    ASSERT(streamContext);
    streamContext->StreamEngine = (PVOID)streamEngine;
    streamContext->DeviceIndex = pinContext->DeviceIndex;
    streamContext->Channel = pinContext->Channel;
    streamContext->NumOfChannelsPerDevice = pinContext->NumOfChannelsPerDevice;

    streamEngine = nullptr;

    //
    // Done.
    //

    status = STATUS_SUCCESS;
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Exit %!STATUS!", status);

    return status;
}
