// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// The playback and the recording circuit, which are how Windows sees the device.

#include "Private.h"
#include "Public.h"
#include <devguid.h>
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
#include "Ka6.h"

#ifndef __INTELLISENSE__
#include "CircuitCommon.tmh"
#endif

static constexpr ULONG c_PairChannels = 2; // each stereo pair is a Windows device

// The driver's own settings and the ASIO interface, which programs reach through the playback circuit.
#define UAC_ITEM(id, verbs, handler, valueSize) {&KSPROPSETID_LowLatencyAudio, toInt(KsPropertyUACLowLatencyAudio::id), verbs, handler, 0, 0, valueSize}
#define KA6_ITEM(id, verbs, handler, valueSize) {&KSPROPSETID_Ka6, id, verbs, handler, 0, 0, valueSize}
#define ITEM_GET ACX_PROPERTY_ITEM_FLAG_GET
#define ITEM_SET ACX_PROPERTY_ITEM_FLAG_SET

static ACX_PROPERTY_ITEM s_CircuitPropertyItems[] = {
    UAC_ITEM(GetAudioProperty, ITEM_GET, EvtUSBAudioAcxDriverGetAudioProperty, sizeof(UAC_AUDIO_PROPERTY)),
    UAC_ITEM(GetChannelInfo, ITEM_GET, EvtUSBAudioAcxDriverGetChannelInfo, 0),
    UAC_ITEM(GetClockInfo, ITEM_GET, EvtUSBAudioAcxDriverGetClockInfo, 0),
    UAC_ITEM(SetClockSource, ITEM_SET, EvtUSBAudioAcxDriverSetClockSource, sizeof(UAC_SET_CLOCK_SOURCE_CONTEXT)),
    UAC_ITEM(ChangeSampleRate, ITEM_SET, EvtUSBAudioAcxDriverChangeSampleRate, sizeof(ULONG)),
    UAC_ITEM(GetAsioOwnership, ITEM_SET, EvtUSBAudioAcxDriverGetAsioOwnership, 0),
    UAC_ITEM(StartAsioStream, ITEM_SET, EvtUSBAudioAcxDriverStartAsioStream, 0),
    UAC_ITEM(StopAsioStream, ITEM_SET, EvtUSBAudioAcxDriverStopAsioStream, 0),
    UAC_ITEM(SetAsioBuffer, ITEM_SET, EvtUSBAudioAcxDriverSetAsioBuffer, 0),
    UAC_ITEM(UnsetAsioBuffer, ITEM_SET, EvtUSBAudioAcxDriverUnsetAsioBuffer, 0),
    UAC_ITEM(ReleaseAsioOwnership, ITEM_SET, EvtUSBAudioAcxDriverReleaseAsioOwnership, 0),
    UAC_ITEM(GetBufferPeriod, ITEM_GET, EvtUSBAudioAcxDriverGetBufferPeriod, sizeof(ULONG)),
    UAC_ITEM(SetBufferPeriod, ITEM_SET, EvtUSBAudioAcxDriverSetBufferPeriod, sizeof(ULONG)),
    UAC_ITEM(GetInputLatency, ITEM_GET, EvtUSBAudioAcxDriverGetInputLatency, sizeof(LONG)),
    UAC_ITEM(GetOutputLatency, ITEM_GET, EvtUSBAudioAcxDriverGetOutputLatency, sizeof(LONG)),
    KA6_ITEM(KSPROPERTY_KA6_DIRECT_MONITOR, ITEM_GET | ITEM_SET, Ka6EvtDirectMonitorProcessRequest, sizeof(KA6_DIRECT_MONITOR)),
    KA6_ITEM(KSPROPERTY_KA6_STREAM_STATS, ITEM_GET, Ka6EvtStreamStatsProcessRequest, sizeof(KA6_STREAM_STATS)),
    KA6_ITEM(KSPROPERTY_KA6_CAPTURE, ITEM_GET | ITEM_SET, Ka6EvtCaptureProcessRequest, sizeof(ULONG)),
    KA6_ITEM(KSPROPERTY_KA6_SEND_TUNING, ITEM_SET, Ka6EvtSendTuningProcessRequest, sizeof(KA6_SEND_TUNING)),
    KA6_ITEM(KSPROPERTY_KA6_DEVICE_INFO, ITEM_GET, Ka6EvtDeviceInfoProcessRequest, sizeof(KA6_DEVICE_INFO)),
    KA6_ITEM(KSPROPERTY_KA6_OPTIONS, ITEM_GET | ITEM_SET, Ka6EvtOptionsProcessRequest, sizeof(KA6_OPTIONS)),
};

PAGED_CODE_SEG
static EVT_ACX_JACK_RETRIEVE_PRESENCE_STATE Ka6EvtJackRetrievePresence;
PAGED_CODE_SEG
static EVT_ACX_PIN_RETRIEVE_NAME Ka6EvtPinRetrieveName;
NONPAGED_CODE_SEG
static EVT_WDF_DEVICE_CONTEXT_CLEANUP Ka6EvtPinCleanup;
PAGED_CODE_SEG
static EVT_WDF_DEVICE_CONTEXT_CLEANUP Ka6EvtCircuitCleanup;
PAGED_CODE_SEG
static EVT_ACX_CIRCUIT_POWER_UP Ka6EvtCircuitPowerUp;
PAGED_CODE_SEG
static EVT_ACX_CIRCUIT_POWER_DOWN Ka6EvtCircuitPowerDown;
PAGED_CODE_SEG
static EVT_ACX_CIRCUIT_CREATE_STREAM Ka6EvtCreateRenderStream;
PAGED_CODE_SEG
static EVT_ACX_CIRCUIT_CREATE_STREAM Ka6EvtCreateCaptureStream;

_Use_decl_annotations_
PAGED_CODE_SEG
static NTSTATUS Ka6EvtJackRetrievePresence(
    ACXJACK /* Jack */,
    PBOOLEAN IsConnected
)
{
    PAGED_CODE();

    // The KA6 can't tell whether something is plugged in.
    *IsConnected = TRUE;

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
static NTSTATUS Ka6AddJack(
    _In_ ACXPIN pin
)
{
    ACX_JACK_CALLBACKS    jackCallbacks{};
    ACX_JACK_CONFIG       jackConfig{};
    ACXJACK               jack = nullptr;
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    ACX_JACK_CALLBACKS_INIT(&jackCallbacks);
    jackCallbacks.EvtAcxJackRetrievePresenceState = Ka6EvtJackRetrievePresence;

    ACX_JACK_CONFIG_INIT(&jackConfig);
    jackConfig.Description.ConnectionType = AcxConnTypeUnknown;
    jackConfig.Description.GeoLocation = AcxGeoLocNotApplicable;
    jackConfig.Description.GenLocation = AcxGenLocOther;
    jackConfig.Description.PortConnection = AcxPortConnUnknown;
    jackConfig.Flags = AcxJackConfigJackDetection;
    jackConfig.Callbacks = &jackCallbacks;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = pin;
    RETURN_NTSTATUS_IF_FAILED(AcxJackCreate(pin, &attributes, &jackConfig, &jack));

    return AcxPinAddJacks(pin, &jack, 1);
}

// Offers Windows a stereo format for each sample rate.
PAGED_CODE_SEG
static NTSTATUS Ka6AddFormats(
    _In_ const UAC_AUDIO_PROPERTY & audioProperty,
    _In_ WDFDEVICE                  device,
    _In_ ACXPIN                     pin,
    _In_ ACXCIRCUIT                 circuit
)
{
    ACXDATAFORMAT currentFormat = nullptr;

    PAGED_CODE();

    ACXDATAFORMATLIST formatList = AcxPinGetRawDataFormatList(pin);
    RETURN_NTSTATUS_IF_TRUE(formatList == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    // In ascending order, so that Windows correctly evaluates KSDATARANGE_AUDIO.
    for (ULONG index = 0; index < c_SampleRateCount; ++index)
    {
        if ((audioProperty.SupportedSampleRate & (1UL << index)) == 0)
        {
            continue;
        }
        ACXDATAFORMAT                     format = nullptr;
        KSDATAFORMAT_WAVEFORMATEXTENSIBLE waveFormat;
        Ka6BuildWaveFormat(c_SampleRateList[index], c_PairChannels, waveFormat);
        RETURN_NTSTATUS_IF_FAILED(AllocateFormat(&waveFormat, circuit, device, &format));
        RETURN_NTSTATUS_IF_FAILED(AcxDataFormatListAddDataFormat(formatList, format));

        if (c_SampleRateList[index] == audioProperty.SampleRate)
        {
            currentFormat = format;
        }
    }

    // ACX makes the first format in the list the default, which is the lowest sample rate.
    // Windows uses the default format for new endpoints, so set it to the format the device is running at.
    if (currentFormat != nullptr)
    {
        const NTSTATUS status = AcxDataFormatListAssignDefaultDataFormat(formatList, currentFormat);
        if (!NT_SUCCESS(status))
        {
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_CIRCUIT, "%!FUNC! AcxDataFormatListAssignDefaultDataFormat failed, %!STATUS!", status);
        }
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
static VOID Ka6EvtPinCleanup(
    WDFOBJECT pin
)
{
    CODEC_PIN_CONTEXT * pinContext = GetCodecPinContext(pin);

    if (pinContext->AudioIsochronousEngine != nullptr)
    {
        pinContext->AudioIsochronousEngine->Release();
        pinContext->AudioIsochronousEngine = nullptr;
    }
}

// The host pin is the one Windows streams through, the bridge pin stands for the socket on the device.
PAGED_CODE_SEG
static NTSTATUS Ka6CreatePin(
    _In_ bool                     isInput,
    _In_ bool                     isHost,
    _In_ AudioIsochronousEngine * audioIsochronousEngine,
    _In_ ACXCIRCUIT               circuit,
    _In_ ULONG                    pair,
    _Out_ ACXPIN &                pin
)
{
    ACX_PIN_CONFIG        config{};
    ACX_PIN_CALLBACKS     callbacks{};
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    ACX_PIN_CONFIG_INIT(&config);
    config.Id = pair * CodecPinCount + (isHost ? CodecHostPin : CodecBridgePin);
    config.Type = (isInput == isHost) ? AcxPinTypeSource : AcxPinTypeSink;
    if (isHost)
    {
        // The driver keeps one stream per endpoint, so the audio engine must reuse the open stream instead of adding one.
        config.MaxStreams = 1;
        config.Communication = AcxPinCommunicationSink;
        config.Category = &KSCATEGORY_AUDIO;
    }
    else
    {
        // A speaker category would make Windows ignore the pin's name.
        config.Communication = AcxPinCommunicationNone;
        config.Category = isInput ? &KSNODETYPE_MICROPHONE : &KSNODETYPE_LINE_CONNECTOR;

        ACX_PIN_CALLBACKS_INIT(&callbacks);
        callbacks.EvtAcxPinRetrieveName = Ka6EvtPinRetrieveName;
        config.PinCallbacks = &callbacks;
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CODEC_PIN_CONTEXT);
    attributes.EvtCleanupCallback = Ka6EvtPinCleanup;
    attributes.ParentObject = circuit;
    RETURN_NTSTATUS_IF_FAILED(AcxPinCreate(circuit, &attributes, &config, &pin));

    CODEC_PIN_CONTEXT * pinContext = GetCodecPinContext(pin);
    pinContext->DeviceIndex = pair;
    pinContext->FirstChannelName = static_cast<UCHAR>((isInput ? Layout.Input : Layout.Output).ChannelNames + pair * c_PairChannels);
    pinContext->AudioIsochronousEngine = audioIsochronousEngine;
    pinContext->AudioIsochronousEngine->AddRef();

    return STATUS_SUCCESS;
}

// Names a socket after its two channels, from the names stored in the device.
_Use_decl_annotations_
PAGED_CODE_SEG
static NTSTATUS Ka6EvtPinRetrieveName(
    ACXPIN          Pin,
    PUNICODE_STRING Name
)
{
    WDFMEMORY      memory = nullptr;
    PWSTR          channelName = nullptr;
    UNICODE_STRING retrievedName{};

    PAGED_CODE();

    RETURN_NTSTATUS_IF_FAILED(GetDeviceContext(AcxCircuitGetWdfDevice(AcxPinGetCircuit(Pin)))->UsbAudioConfiguration->GetStereoChannelName(GetCodecPinContext(Pin)->FirstChannelName, memory, channelName));

    // ACX owns Name->Buffer (MAX_PATH WCHARs), so copy into it instead of replacing it.
    RtlInitUnicodeString(&retrievedName, channelName);
    const NTSTATUS status = RtlUnicodeStringCopy(Name, &retrievedName);
    WdfObjectDelete(memory);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
static VOID Ka6EvtCircuitCleanup(
    WDFOBJECT circuit
)
{
    PAGED_CODE();

    PCODEC_CIRCUIT_CONTEXT circuitContext = GetCircuitContext(circuit);

    if (circuitContext->AudioIsochronousEngine != nullptr)
    {
        circuitContext->AudioIsochronousEngine->Release();
        circuitContext->AudioIsochronousEngine = nullptr;
    }
}

// Creates the playback or the recording circuit, which holds a host pin and a bridge pin for each stereo pair:
//
//   playback:   Windows -> host pin   -> bridge pin -> output sockets
//   recording:  Windows <- host pin   <- bridge pin <- input sockets
_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS Codec_CreateCircuit(
    bool                     isInput,
    WDFDEVICE                device,
    const UNICODE_STRING *   circuitName,
    AudioIsochronousEngine * audioIsochronousEngine,
    ACXCIRCUIT &             circuit
)
{
    WDF_OBJECT_ATTRIBUTES          attributes{};
    ACX_CIRCUIT_PNPPOWER_CALLBACKS powerCallbacks;

    PAGED_CODE();

    circuit = nullptr;

    PACXCIRCUIT_INIT circuitInit = AcxCircuitInitAllocate(device);
    RETURN_NTSTATUS_IF_TRUE(circuitInit == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    auto circuitInitScope = wil::scope_exit([&circuitInit]() {
        if (circuitInit)
        {
            AcxCircuitInitFree(circuitInit);
        }
    });

    AcxCircuitInitSetComponentId(circuitInit, isInput ? &CODEC_CAPTURE_COMPONENT_GUID : &CODEC_RENDER_COMPONENT_GUID);
    (VOID) AcxCircuitInitAssignName(circuitInit, circuitName);
    AcxCircuitInitSetCircuitType(circuitInit, isInput ? AcxCircuitTypeCapture : AcxCircuitTypeRender);

    ACX_CIRCUIT_PNPPOWER_CALLBACKS_INIT(&powerCallbacks);
    powerCallbacks.EvtAcxCircuitPowerUp = Ka6EvtCircuitPowerUp;
    powerCallbacks.EvtAcxCircuitPowerDown = Ka6EvtCircuitPowerDown;
    AcxCircuitInitSetAcxCircuitPnpPowerCallbacks(circuitInit, &powerCallbacks);

    RETURN_NTSTATUS_IF_FAILED(AcxCircuitInitAssignAcxCreateStreamCallback(circuitInit, isInput ? Ka6EvtCreateCaptureStream : Ka6EvtCreateRenderStream));
    if (!isInput)
    {
        RETURN_NTSTATUS_IF_FAILED(AcxCircuitInitAssignProperties(circuitInit, s_CircuitPropertyItems, ARRAYSIZE(s_CircuitPropertyItems)));
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CODEC_CIRCUIT_CONTEXT);
    attributes.EvtCleanupCallback = Ka6EvtCircuitCleanup;
    RETURN_NTSTATUS_IF_FAILED(AcxCircuitCreate(device, &attributes, &circuitInit, &circuit));
    circuitInitScope.release();

    CODEC_CIRCUIT_CONTEXT * circuitContext = GetCircuitContext(circuit);
    circuitContext->AudioIsochronousEngine = audioIsochronousEngine;
    circuitContext->AudioIsochronousEngine->AddRef();

    ACXPIN         pins[Layout.StereoPairs * CodecPinCount]{};
    ACX_CONNECTION connections[Layout.StereoPairs]{};

    for (ULONG pair = 0; pair < Layout.StereoPairs; ++pair)
    {
        const ULONG hostPin = pair * CodecPinCount + CodecHostPin;
        const ULONG bridgePin = pair * CodecPinCount + CodecBridgePin;

        RETURN_NTSTATUS_IF_FAILED(Ka6CreatePin(isInput, true, audioIsochronousEngine, circuit, pair, pins[hostPin]));
        RETURN_NTSTATUS_IF_FAILED(Ka6CreatePin(isInput, false, audioIsochronousEngine, circuit, pair, pins[bridgePin]));
        RETURN_NTSTATUS_IF_FAILED(Ka6AddJack(pins[bridgePin]));
        RETURN_NTSTATUS_IF_FAILED(Ka6AddFormats(audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty, device, pins[hostPin], circuit));

        ACX_CONNECTION_INIT(&connections[pair], circuit, circuit);
        connections[pair].FromPin.Id = isInput ? bridgePin : hostPin;
        connections[pair].ToPin.Id = isInput ? hostPin : bridgePin;
    }

    RETURN_NTSTATUS_IF_FAILED(AcxCircuitAddPins(circuit, pins, ARRAYSIZE(pins)));

    return AcxCircuitAddConnections(circuit, connections, ARRAYSIZE(connections));
}

_Use_decl_annotations_
PAGED_CODE_SEG
static NTSTATUS Ka6EvtCircuitPowerUp(
    WDFDEVICE device,
    ACXCIRCUIT circuit,
    WDF_POWER_DEVICE_STATE /* previousState */
)
{
    PAGED_CODE();

    return Ka6AdvertiseBlocks(circuit, GetDeviceContext(device)->Ka6WindowsBuffering);
}

_Use_decl_annotations_
PAGED_CODE_SEG
static NTSTATUS Ka6EvtCircuitPowerDown(
    WDFDEVICE /* device */,
    ACXCIRCUIT /* circuit */,
    WDF_POWER_DEVICE_STATE /* targetState */
)
{
    PAGED_CODE();

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
static NTSTATUS Ka6CreateStream(
    _In_ bool            isInput,
    _In_ WDFDEVICE       device,
    _In_ ACXCIRCUIT      circuit,
    _In_ ACXPIN          pin,
    _In_ PACXSTREAM_INIT streamInit,
    _In_ ACXDATAFORMAT   streamFormat
)
{
    ACX_STREAM_CALLBACKS    streamCallbacks;
    ACX_RT_STREAM_CALLBACKS rtCallbacks;
    WDF_OBJECT_ATTRIBUTES   attributes{};
    ACXSTREAM               stream = nullptr;

    PAGED_CODE();

    AudioIsochronousEngine * audioIsochronousEngine = GetCircuitContext(circuit)->AudioIsochronousEngine;
    const ULONG              deviceIndex = GetCodecPinContext(pin)->DeviceIndex;

    // The older format structure can't say "24 bits in 4 bytes", which is all the KA6 has.
    RETURN_NTSTATUS_IF_TRUE(AcxDataFormatGetWaveFormatExtensible(streamFormat) == nullptr, STATUS_NOT_SUPPORTED);

    // An ASIO program decides the sample rate while it is open.
    if (audioIsochronousEngine->HasAsioOwnership() && (AcxDataFormatGetSampleRate(streamFormat) != audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate))
    {
        return STATUS_NOT_SUPPORTED;
    }

    ACX_STREAM_CALLBACKS_INIT(&streamCallbacks);
    streamCallbacks.EvtAcxStreamPrepareHardware = EvtStreamPrepareHardware;
    streamCallbacks.EvtAcxStreamReleaseHardware = EvtStreamReleaseHardware;
    streamCallbacks.EvtAcxStreamRun = EvtStreamRun;
    streamCallbacks.EvtAcxStreamPause = EvtStreamPause;
    RETURN_NTSTATUS_IF_FAILED(AcxStreamInitAssignAcxStreamCallbacks(streamInit, &streamCallbacks));

    ACX_RT_STREAM_CALLBACKS_INIT(&rtCallbacks);
    rtCallbacks.EvtAcxStreamGetHwLatency = EvtStreamGetHwLatency;
    rtCallbacks.EvtAcxStreamAllocateRtPackets = EvtStreamAllocateRtPackets;
    rtCallbacks.EvtAcxStreamFreeRtPackets = EvtStreamFreeRtPackets;
    if (isInput)
    {
        rtCallbacks.EvtAcxStreamGetCapturePacket = EvtStreamGetCapturePacket;
    }
    else
    {
        rtCallbacks.EvtAcxStreamSetRenderPacket = EvtStreamSetRenderPacket;
    }
    rtCallbacks.EvtAcxStreamGetCurrentPacket = EvtStreamGetCurrentPacket;
    rtCallbacks.EvtAcxStreamGetPresentationPosition = EvtStreamGetPresentationPosition;
    RETURN_NTSTATUS_IF_FAILED(AcxStreamInitAssignAcxRtStreamCallbacks(streamInit, &rtCallbacks));

    AcxStreamInitSetAcxRtStreamSupportsNotifications(streamInit);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, STREAMENGINE_CONTEXT);
    attributes.EvtDestroyCallback = EvtStreamDestroy;
    RETURN_NTSTATUS_IF_FAILED(AcxRtStreamCreate(device, circuit, &attributes, &streamInit, &stream));

    CStreamEngine * streamEngine = new (POOL_FLAG_NON_PAGED, DRIVER_TAG) CStreamEngine(isInput, audioIsochronousEngine, stream, streamFormat, deviceIndex, deviceIndex * c_PairChannels, c_PairChannels);
    RETURN_NTSTATUS_IF_TRUE(streamEngine == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    GetStreamEngineContext(stream)->StreamEngine = streamEngine;

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
static NTSTATUS Ka6EvtCreateRenderStream(
    WDFDEVICE       device,
    ACXCIRCUIT      circuit,
    ACXPIN          pin,
    PACXSTREAM_INIT streamInit,
    ACXDATAFORMAT   streamFormat,
    const GUID * /* signalProcessingMode */,
    ACXOBJECTBAG /* varArguments */
)
{
    PAGED_CODE();

    return Ka6CreateStream(false, device, circuit, pin, streamInit, streamFormat);
}

_Use_decl_annotations_
PAGED_CODE_SEG
static NTSTATUS Ka6EvtCreateCaptureStream(
    WDFDEVICE       device,
    ACXCIRCUIT      circuit,
    ACXPIN          pin,
    PACXSTREAM_INIT streamInit,
    ACXDATAFORMAT   streamFormat,
    const GUID * /* signalProcessingMode */,
    ACXOBJECTBAG /* varArguments */
)
{
    PAGED_CODE();

    return Ka6CreateStream(true, device, circuit, pin, streamInit, streamFormat);
}
