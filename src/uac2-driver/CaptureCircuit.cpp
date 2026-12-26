// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    CaptureCircuit.cpp

Abstract:

    Capture Circuit. This file contains routines to create and handle
    capture circuit.

Environment:

    Kernel mode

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
#include "CaptureCircuit.tmh"
#endif

#pragma warning(disable : 4127)

//
//  Local function prototypes
//

PAGED_CODE_SEG
NTSTATUS
CodecC_EvtAcxPinRetrieveName(
    _In_ ACXPIN           Pin,
    _Out_ PUNICODE_STRING Name
)
/*++

Routine Description:

    The ACX pin callback EvtAcxPinRetrieveName calls this function in order to retrieve the pin name.

Return Value:

    NTSTATUS

--*/
{
    NTSTATUS  status = STATUS_SUCCESS;
    WDFMEMORY memory = nullptr;
    PWSTR     channelName = nullptr;

    PAGED_CODE();

    auto retrieveNameScope = wil::scope_exit([&]() {
        if (memory != nullptr)
        {
            WdfObjectDelete(memory);
            memory = nullptr;
            channelName = nullptr;
        }
    });

    CODEC_PIN_CONTEXT * pinContext = GetCodecPinContext(Pin);
    ASSERT(pinContext != nullptr);
    ASSERT(pinContext->AudioIsochronousEngine != nullptr);

    if (pinContext->ChannelNames != USBAudioConfiguration::InvalidString)
    {
        UNICODE_STRING retrievedName{};
        if (pinContext->NumOfChannelsPerDevice == 1)
        {
            RETURN_NTSTATUS_IF_FAILED(pinContext->AudioIsochronousEngine->GetChannelName(true, pinContext->Channel, memory, channelName));
        }
        else
        {
            RETURN_NTSTATUS_IF_FAILED(pinContext->AudioIsochronousEngine->GetStereoChannelName(true, pinContext->Channel, memory, channelName));
        }
        RtlInitUnicodeString(&retrievedName, channelName);
        // ACX owns Name->Buffer (MAX_PATH WCHARs), so copy into it instead of replacing it.
        RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringCopy(Name, &retrievedName));
    }
    else
    {
        ULONG channel = pinContext->Channel + 1;

        if (pinContext->NumOfChannelsPerDevice == 1)
        {
            RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringPrintf(Name, L"Input %u", channel));
        }
        else
        {
            RETURN_NTSTATUS_IF_FAILED(RtlUnicodeStringPrintf(Name, L"Input %u/%u", channel, channel + 1));
        }
    }

    return status;
}

PAGED_CODE_SEG
VOID CodecC_EvtCircuitCleanup(
    _In_ WDFOBJECT Object
)
{
    PAGED_CODE();

    ACXCIRCUIT circuit = (ACXCIRCUIT)Object;

    PCODEC_CIRCUIT_CONTEXT circuitContext = GetCircuitContext(circuit);

    ASSERT(circuitContext != nullptr);

    if (circuitContext->AudioIsochronousEngine != nullptr)
    {
        circuitContext->AudioIsochronousEngine->Release();
        circuitContext->AudioIsochronousEngine = nullptr;
    }
    circuitContext->NumOfDevices = 0;
}

PAGED_CODE_SEG
NTSTATUS
CodecC_AddStaticCapture(
    _In_ WDFDEVICE                Device,
    _In_ const GUID *             ComponentGuid,
    _In_ const GUID *             MicCustomName,
    _In_ const UNICODE_STRING *   CircuitName,
    _In_ AudioIsochronousEngine * AudioIsochronousEngine
)
/*++

Routine Description:

    Creates the static capture circuit (pictured below)
    and adds it to the device context. This is called
    when a new device is detected and the AddDevice
    call is made by the pnp manager.

    ******************************************************
    * Capture Circuit                                    *
    *                                                    *
    *              +-----------------------+             *
    *              |                       |             *
    *              |    +-------------+    |             *
    * Host  ------>|    | Volume Node |    |---> Bridge  *
    * Pin          |    +-------------+    |      Pin    *
    *              |                       |             *
    *              +-----------------------+             *
    *                                                    *
    ******************************************************

    For example, if the Circuit name is "CaptureDevice000", the path to the device interface for this Circuit would be:
    "\\?\usb#vid_0499&pid_1509#5&3821233e&0&11#{6994ad04-93ef-11d0-a3cc-00a0c9223196}\CaptureDevice000"

Return Value:

    NTSTATUS

--*/
{
    NTSTATUS   status = STATUS_SUCCESS;
    ACXCIRCUIT captureCircuit = nullptr;

    PAGED_CODE();

    //
    // Create a capture circuit associated with this child device.
    //
    RETURN_NTSTATUS_IF_FAILED(CodecC_CreateCaptureCircuit(Device, ComponentGuid, MicCustomName, CircuitName, AudioIsochronousEngine, AudioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SupportedSampleRate /* & GetSampleRateMask(AudioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate) */, &captureCircuit));

    AudioIsochronousEngine->SetCaptureCircuit(captureCircuit);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
CodecC_CreateCaptureCircuit(
    WDFDEVICE    Device,
    const GUID * ComponentGuid,
    const GUID * /* MicCustomName */,
    const UNICODE_STRING *   CircuitName,
    AudioIsochronousEngine * AudioIsochronousEngine,
    const ULONG              SupportedSampleRate,
    ACXCIRCUIT *             Circuit
)
/*++

Routine Description:

    This routine builds the CODEC capture circuit.

Return Value:

    NT status value

--*/
{
    NTSTATUS                status;
    PDEVICE_CONTEXT         deviceContext;
    WDF_OBJECT_ATTRIBUTES   attributes;
    ACXCIRCUIT              circuit;
    CODEC_CIRCUIT_CONTEXT * circuitContext = nullptr;

    PAGED_CODE();

    deviceContext = GetDeviceContext(Device);
    ASSERT(deviceContext != nullptr);

    //
    // Init output value.
    //
    *Circuit = nullptr;

    ///////////////////////////////////////////////////////////
    //
    // Create a circuit.
    //
    {
        PACXCIRCUIT_INIT               circuitInit = nullptr;
        ACX_CIRCUIT_PNPPOWER_CALLBACKS powerCallbacks;

        //
        // The driver uses this DDI to allocate an ACXCIRCUIT_INIT
        // structure. This opaque structure is used when creating
        // a standalone audio circuit representing an audio device.
        //
        circuitInit = AcxCircuitInitAllocate(Device);

        //
        // A driver uses this DDI to free the allocated
        // ACXCIRCUIT_INIT structure when an error is detected.
        // Normally the structures is deleted/cleared by ACX when
        // an ACX circuit is created successfully.
        //
        auto circuitInitScope = wil::scope_exit([&circuitInit]() {
            if (circuitInit)
            {
                AcxCircuitInitFree(circuitInit);
            }
        });

        //
        // The driver uses this DDI to specify the Component ID
        // of the ACX circuit. This ID is a guid that uniquely
        // identifies the circuit instance (vendor specific).
        //
        AcxCircuitInitSetComponentId(circuitInit, ComponentGuid);

        //
        // The driver uses this DDI to specify the circuit name.
        // For standalone circuits, this is the audio device name
        // which is used by clients to open handles to the audio devices.
        //
        (VOID) AcxCircuitInitAssignName(circuitInit, CircuitName);

        //
        // The driver uses this DDI to specify the circuit type. The
        // circuit type can be AcxCircuitTypeCapture, AcxCircuitTypeCapture,
        // AcxCircuitTypeOther, or AcxCircuitTypeMaximum (for validation).
        //
        AcxCircuitInitSetCircuitType(circuitInit, AcxCircuitTypeCapture);

        //
        // The driver uses this DDI to assign its (if any) power callbacks.
        //
        ACX_CIRCUIT_PNPPOWER_CALLBACKS_INIT(&powerCallbacks);
        powerCallbacks.EvtAcxCircuitPowerUp = CodecC_EvtCircuitPowerUp;
        powerCallbacks.EvtAcxCircuitPowerDown = CodecC_EvtCircuitPowerDown;
        AcxCircuitInitSetAcxCircuitPnpPowerCallbacks(circuitInit, &powerCallbacks);

        //
        // The driver uses this DDI to register for a stream-create callback.
        //
        RETURN_NTSTATUS_IF_FAILED(AcxCircuitInitAssignAcxCreateStreamCallback(circuitInit, CodecC_EvtCircuitCreateStream));

        //
        // The driver uses this DDI to create a new ACX circuit.
        //
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CODEC_CIRCUIT_CONTEXT);
        attributes.EvtCleanupCallback = CodecC_EvtCircuitCleanup;
        RETURN_NTSTATUS_IF_FAILED(AcxCircuitCreate(Device, &attributes, &circuitInit, &circuit));

        circuitContext = GetCircuitContext(circuit);
        ASSERT(circuitContext);

        circuitContext->NumOfDevices = 1;
        circuitContext->AudioIsochronousEngine = AudioIsochronousEngine;
        circuitContext->AudioIsochronousEngine->AddRef();
        circuitInitScope.release();
    }

    WDFMEMORY        pinsMemory = nullptr;
    ACXPIN *         pins = nullptr;
    WDFMEMORY        connectionsMemory = nullptr;
    ACX_CONNECTION * connections = nullptr;
    const USHORT     terminalType = Layout.Input.TerminalType;
    const UCHAR      terminalLink = Layout.Input.TerminalID;
    const ULONG      numOfDevices = Layout.StereoPairs;
    ULONG            numOfConnections = 0;

    auto createCaptureCircuitScope = wil::scope_exit([&]() {
        if (pinsMemory != nullptr)
        {
            WdfObjectDelete(pinsMemory);
            pinsMemory = nullptr;
            pins = nullptr;
        }

        if (connectionsMemory != nullptr)
        {
            WdfObjectDelete(connectionsMemory);
            connectionsMemory = nullptr;
            connections = nullptr;
        }
    });

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Device;
    RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, sizeof(ACXPIN) * CodecCapturePinCount * numOfDevices, &pinsMemory, (PVOID *)&pins));
    RtlZeroMemory(pins, sizeof(ACXPIN) * CodecCapturePinCount * numOfDevices);

    numOfConnections = numOfDevices;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Device;

    RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, sizeof(ACX_CONNECTION) * numOfConnections, &connectionsMemory, nullptr));
    connections = (ACX_CONNECTION *)WdfMemoryGetBuffer(connectionsMemory, nullptr);
    RtlZeroMemory(connections, sizeof(ACX_CONNECTION) * numOfConnections);

    circuitContext->NumOfDevices = numOfDevices;

    //
    // Post circuit creation initialization.
    //
    for (ULONG index = 0; index < numOfDevices; index++)
    {
        ///////////////////////////////////////////////////////////
        //
        // Create the pins for the circuit.
        //
        ///////////////////////////////////////////////////////////
        //
        // Create capture streaming pin.
        //
        RETURN_NTSTATUS_IF_FAILED(Codec_CreateCaptureStreamingPin(AudioIsochronousEngine, Device, circuit, pins[index * CodecCapturePinCount + CodecCaptureHostPin], index * CodecCapturePinCount + CodecCaptureHostPin, index, index * 2, 2));

        ///////////////////////////////////////////////////////////
        //
        // Create capture endpoint pin.
        //
        RETURN_NTSTATUS_IF_FAILED(Codec_CreateCaptureEndpointPin(AudioIsochronousEngine, Device, circuit, pins[index * CodecCapturePinCount + CodecCaptureBridgePin], index * CodecCapturePinCount + CodecCaptureBridgePin, index, index * 2, 2, terminalType, terminalLink));

        ///////////////////////////////////////////////////////////
        //
        // Add audio jack to bridge pin.
        // For more information on audio jack see: https://docs.microsoft.com/en-us/windows/win32/api/devicetopology/ns-devicetopology-ksjack_description
        //
        RETURN_NTSTATUS_IF_FAILED(Codec_AddAudioDummyJackToBridgePin(pins[index * CodecCapturePinCount + CodecCaptureBridgePin]));

        RETURN_NTSTATUS_IF_FAILED(Codec_AllocateSupportedFormats(AudioIsochronousEngine, Device, pins[index * CodecCapturePinCount + CodecCaptureHostPin], circuit, SupportedSampleRate, 2));
    }

    ///////////////////////////////////////////////////////////
    //
    // The driver uses this DDI post circuit creation to add ACXPINs.
    //
    RETURN_NTSTATUS_IF_FAILED(AcxCircuitAddPins(circuit, pins, CodecCapturePinCount * numOfDevices));

    {
        ULONG connectionIndex = 0;
        for (UCHAR index = 0; index < numOfDevices; index++)
        {
            ACX_CONNECTION_INIT(&connections[connectionIndex], circuit, circuit);
            connections[connectionIndex].FromPin.Id = index * CodecCapturePinCount + CodecCaptureBridgePin;
            connections[connectionIndex].ToPin.Id = index * CodecCapturePinCount + CodecCaptureHostPin;
            connectionIndex++;
        }
        //
        // Add the connections linking circuit to elements.
        //
        RETURN_NTSTATUS_IF_FAILED(AcxCircuitAddConnections(circuit, connections, connectionIndex));
    }

    //
    // Set output value.
    //
    *Circuit = circuit;

    //
    // Done.
    //
    status = STATUS_SUCCESS;

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CodecC_EvtCircuitPowerUp(
    _In_            WDFDEVICE /* Device */,
    _In_ ACXCIRCUIT Circuit,
    _In_            WDF_POWER_DEVICE_STATE /* PreviousState */
)
{
    PAGED_CODE();

    NTSTATUS status = Ka6AdvertiseBlocks(Circuit, GetDeviceContext(AcxCircuitGetWdfDevice(Circuit))->Ka6WindowsBuffering);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CIRCUIT, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CodecC_EvtCircuitPowerDown(
    _In_ WDFDEVICE /* Device */,
    _In_ ACXCIRCUIT /* Circuit */,
    _In_ WDF_POWER_DEVICE_STATE /* TargetState */
)
{
    PAGED_CODE();

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
NTSTATUS
CodecC_EvtCircuitCreateStream(
    _In_ WDFDEVICE       Device,
    _In_ ACXCIRCUIT      Circuit,
    _In_ ACXPIN          Pin,
    _In_ PACXSTREAM_INIT StreamInit,
    _In_ ACXDATAFORMAT   StreamFormat,
    _In_ const GUID * /* SignalProcessingMode */,
    _In_ ACXOBJECTBAG /* VarArguments */
)
/*++

Routine Description:

    This routine creates a stream for the specified circuit.

Return Value:

    NT status value

--*/
{
    PAGED_CODE();

    return Codec_CreateStream(true, Device, Circuit, Pin, StreamInit, StreamFormat);
}

PAGED_CODE_SEG
NTSTATUS
CodecC_EvtStreamGetCapturePacket(
    _In_ ACXSTREAM    Stream,
    _Out_ ULONG *     LastCapturePacket,
    _Out_ ULONGLONG * QPCPacketStart,
    _Out_ BOOLEAN *   MoreData
)
{
    PSTREAMENGINE_CONTEXT  context;
    CCaptureStreamEngine * streamEngine = nullptr;

    PAGED_CODE();

    context = GetStreamEngineContext(Stream);

    streamEngine = static_cast<CCaptureStreamEngine *>(context->StreamEngine);

    return streamEngine->GetCapturePacket(LastCapturePacket, QPCPacketStart, MoreData);
}
