// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================
// ASIO is a trademark and software of Steinberg Media Technologies GmbH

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
#include "AudioFormats.h"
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
    bool                        IsInput,
    WDFDEVICE                   Device,
    ACXPIN                      Pin,
    ACXCIRCUIT                  Circuit,
    const ULONG                 SupportedSampleRate,
    const ULONG                 Channels,
    USBAudioDataFormatManager * UsbAudioDataFormatManager
)
{
    NTSTATUS                            status = STATUS_SUCCESS;
    ACXDATAFORMAT                       acxDataFormat{};
    ACXDATAFORMAT                       currentDataFormat = nullptr;
    ACXDATAFORMATLIST                   formatList;
    KSDATAFORMAT_WAVEFORMATEXTENSIBLE * ksDataFormatWaveFormatExtensible = nullptr;
    WDFMEMORY                           ksDataFormatWaveFormatExtensibleMemory = nullptr;

    PAGED_CODE();

    // The format the device runs at while the pin is created. It becomes the pin's default format below.
    const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet = AudioIsochronousEngine->GetAudioStreamPropertySet();
    const AUDIO_PROPERTY &            currentProperty = IsInput ? audioStreamPropertySet.InputProperty : audioStreamPropertySet.OutputProperty;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Entry");

    auto allocateSupportedFormatsScope = wil::scope_exit([&]() {
        if (ksDataFormatWaveFormatExtensibleMemory != nullptr)
        {
            WdfObjectDelete(ksDataFormatWaveFormatExtensibleMemory);
            ksDataFormatWaveFormatExtensibleMemory = nullptr;
        }
        ksDataFormatWaveFormatExtensible = nullptr;
    });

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
    for (ULONG formatIndex = 0; formatIndex < UsbAudioDataFormatManager->GetNumOfUSBAudioDataFormats(); formatIndex++)
    {
        for (ULONG mask = 1, index = 0; mask != 0; mask <<= 1, index++)
        {
            if (mask & SupportedSampleRate)
            {
                ULONG sampleRate = GetSampleRateFromIndex(index);

                ///////////////////////////////////////////////////////////
                //
                // Allocate the formats this circuit supports.
                //
                UCHAR bytesPerSample = UsbAudioDataFormatManager->GetBytesPerSample(formatIndex);
                UCHAR validBits = UsbAudioDataFormatManager->GetValidBits(formatIndex);

                status = USBAudioDataFormat::BuildWaveFormatExtensible(
                    Device,
                    sampleRate,
                    (UCHAR)Channels,
                    bytesPerSample,
                    validBits,
                    UsbAudioDataFormatManager->GetFormatType(formatIndex),
                    UsbAudioDataFormatManager->GetFormat(formatIndex),
                    false,
                    ksDataFormatWaveFormatExtensible,
                    ksDataFormatWaveFormatExtensibleMemory
                );

                if (NT_SUCCESS(status))
                {
                    RETURN_NTSTATUS_IF_FAILED(AllocateFormat(ksDataFormatWaveFormatExtensible, Circuit, Device, &acxDataFormat));

                    // The driver uses this DDI to add data formats to the raw
                    // processing mode list associated with the current circuit.
                    RETURN_NTSTATUS_IF_FAILED(AcxDataFormatListAddDataFormat(formatList, acxDataFormat));

                    if ((currentDataFormat == nullptr) &&
                        (sampleRate == audioStreamPropertySet.AudioProperty.SampleRate) &&
                        (bytesPerSample == currentProperty.BytesPerSample) &&
                        (validBits == currentProperty.ValidBitsPerSample) &&
                        (UsbAudioDataFormatManager->GetFormatType(formatIndex) == currentProperty.FormatType) &&
                        (UsbAudioDataFormatManager->GetFormat(formatIndex) == currentProperty.Format))
                    {
                        currentDataFormat = acxDataFormat;
                    }
                }
                else if (status != STATUS_NOT_SUPPORTED)
                {
                    RETURN_NTSTATUS_IF_FAILED(status);
                }

                if (ksDataFormatWaveFormatExtensibleMemory != nullptr)
                {
                    WdfObjectDelete(ksDataFormatWaveFormatExtensibleMemory);
                    ksDataFormatWaveFormatExtensibleMemory = nullptr;
                }
                ksDataFormatWaveFormatExtensible = nullptr;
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

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Exit");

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
    CODEC_PIN_CONTEXT *   pinContext = nullptr;
    NTSTATUS              status = STATUS_SUCCESS;
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Entry, id %u, device index %u, channel %u, channels count %u", Id, DeviceIndex, Channel, ChannelsCount);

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

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CODEC_PIN_CONTEXT);
    attributes.EvtCleanupCallback = Codec_EvtPinContextCleanup;
    attributes.ParentObject = Circuit;

    //
    // The driver uses this DDI to create one or more pins on the circuits.
    //
    RETURN_NTSTATUS_IF_FAILED(AcxPinCreate(Circuit, &attributes, &pinCfg, &Pin));

    pinContext = GetCodecPinContext(Pin);
    ASSERT(pinContext);
    pinContext->Device = Device;
    pinContext->CodecPinType = CodecPinTypeHost;
    pinContext->DeviceIndex = DeviceIndex;
    pinContext->Channel = Channel;
    pinContext->NumOfChannelsPerDevice = ChannelsCount;
    pinContext->AudioIsochronousEngine = AudioIsochronousEngine;
    pinContext->AudioIsochronousEngine->AddRef();
    pinContext->TerminalID = USBAudioConfiguration::InvalidID;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Exit");

    return status;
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
    CODEC_PIN_CONTEXT *   pinContext = nullptr;
    ACX_PIN_CALLBACKS     pinCallbacks{};
    NTSTATUS              status = STATUS_SUCCESS;
    UCHAR                 channelNames = 0;
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Entry, id %u, device index %u, channel %u, channels count %u", Id, DeviceIndex, Channel, ChannelsCount);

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

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CODEC_PIN_CONTEXT);
    attributes.EvtCleanupCallback = Codec_EvtPinContextCleanup;
    attributes.ParentObject = Circuit;

    //
    // The driver uses this DDI to create one or more pins on the circuits.
    //
    RETURN_NTSTATUS_IF_FAILED(AcxPinCreate(Circuit, &attributes, &pinCfg, &Pin));

    pinContext = GetCodecPinContext(Pin);
    ASSERT(pinContext);
    pinContext->Device = Device;
    pinContext->CodecPinType = CodecPinTypeDevice;
    pinContext->DeviceIndex = DeviceIndex;
    pinContext->Channel = Channel;
    pinContext->NumOfChannelsPerDevice = ChannelsCount;
    pinContext->AudioIsochronousEngine = AudioIsochronousEngine;
    pinContext->AudioIsochronousEngine->AddRef();
    pinContext->ChannelNames = channelNames;
    pinContext->TerminalID = TerminalID;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Exit");

    return status;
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
    CODEC_PIN_CONTEXT *   pinContext = nullptr;
    NTSTATUS              status = STATUS_SUCCESS;
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Entry, id %u, device index %u, channel %u, channels count %u", Id, DeviceIndex, Channel, ChannelsCount);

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

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CODEC_PIN_CONTEXT);
    attributes.EvtCleanupCallback = Codec_EvtPinContextCleanup;
    attributes.ParentObject = Circuit;

    //
    // The driver uses this DDI to create one or more pins on the circuits.
    //
    RETURN_NTSTATUS_IF_FAILED(AcxPinCreate(Circuit, &attributes, &pinCfg, &Pin));
    ASSERT(Pin != nullptr);
    pinContext = GetCodecPinContext(Pin);
    ASSERT(pinContext);
    pinContext->Device = Device;
    pinContext->CodecPinType = CodecPinTypeHost;
    pinContext->DeviceIndex = DeviceIndex;
    pinContext->Channel = Channel;
    pinContext->NumOfChannelsPerDevice = ChannelsCount;
    pinContext->AudioIsochronousEngine = AudioIsochronousEngine;
    pinContext->AudioIsochronousEngine->AddRef();
    pinContext->TerminalID = USBAudioConfiguration::InvalidID;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Exit");

    return status;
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
    CODEC_PIN_CONTEXT *   pinContext = nullptr;
    ACX_PIN_CALLBACKS     pinCallbacks{};
    NTSTATUS              status = STATUS_SUCCESS;
    UCHAR                 channelNames = 0;
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Entry, id %u, device index %u, channel %u, channels count %u", Id, DeviceIndex, Channel, ChannelsCount);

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

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CODEC_PIN_CONTEXT);
    attributes.EvtCleanupCallback = Codec_EvtPinContextCleanup;
    attributes.ParentObject = Circuit;

    //
    // The driver uses this DDI to create one or more pins on the circuits.
    //
    RETURN_NTSTATUS_IF_FAILED(AcxPinCreate(Circuit, &attributes, &pinCfg, &Pin));
    ASSERT(Pin != nullptr);
    pinContext = GetCodecPinContext(Pin);
    ASSERT(pinContext);
    pinContext->Device = Device;
    pinContext->CodecPinType = CodecPinTypeDevice;
    pinContext->DeviceIndex = DeviceIndex;
    pinContext->Channel = Channel;
    pinContext->NumOfChannelsPerDevice = ChannelsCount;
    pinContext->AudioIsochronousEngine = AudioIsochronousEngine;
    pinContext->AudioIsochronousEngine->AddRef();
    pinContext->ChannelNames = channelNames;
    pinContext->TerminalID = TerminalID;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Exit");

    return status;
}
