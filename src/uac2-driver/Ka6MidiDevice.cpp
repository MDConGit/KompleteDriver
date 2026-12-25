// Licensed under the MIT License
// Komplete Audio 6 (Mk1): the USB side of MIDI, and the child device the MIDI port driver loads on.

#include "Driver.h"
#include "Device.h"
#include "Public.h"
#include "Common.h"
#include "Ka6MidiBus.h"
#include "Ka6MidiDevice.h"

#ifndef __INTELLISENSE__
#include "Ka6MidiDevice.tmh"
#endif

static constexpr UCHAR Ka6MidiInterface = 3;
static constexpr UCHAR Ka6MidiPipeIn = 0x83;
static constexpr UCHAR Ka6MidiPipeOut = 0x02;
static constexpr ULONG Ka6MidiSends = 16;

struct KA6_MIDI_SEND
{
    struct KA6_MIDI_DEVICE * Owner;
    WDFREQUEST               Request;
    WDFMEMORY                Memory;
    bool                     InUse;
};

struct KA6_MIDI_DEVICE
{
    WDFSPINLOCK           Lock;     // everything below except the pipes
    WDFUSBPIPE            PipeIn;   // set while the hardware is prepared
    WDFUSBPIPE            PipeOut;
    bool                  Ready;    // in D0 with the pipes running
    bool                  SendRefused;
    volatile LONG         Sending;  // senders between checking Ready and having sent
    WDFDEVICE             Child;
    KA6_MIDI_RECEIVE *    Receive;
    KA6_MIDI_SEND_READY * SendReady;
    PVOID                 CallbackContext;
    KA6_MIDI_SEND         Sends[Ka6MidiSends];
    ULONG                 InPackets;
    ULONG                 OutPackets;
    ULONG                 Errors;
};

static EVT_WDF_USB_READER_COMPLETION_ROUTINE  Ka6MidiEvtReadComplete;
static EVT_WDF_USB_READERS_FAILED             Ka6MidiEvtReadersFailed;
static EVT_WDF_REQUEST_COMPLETION_ROUTINE     Ka6MidiEvtSendComplete;

NONPAGED_CODE_SEG
_Use_decl_annotations_
static VOID Ka6MidiEvtReadComplete(WDFUSBPIPE /* pipe */, WDFMEMORY buffer, size_t length, WDFCONTEXT context)
{
    KA6_MIDI_DEVICE * midi = static_cast<KA6_MIDI_DEVICE *>(context);
    const ULONG       usable = static_cast<ULONG>(length) & ~3UL;

    if (usable == 0)
    {
        return;
    }
    WdfSpinLockAcquire(midi->Lock);
    midi->InPackets += usable / 4;
    if (midi->Receive != nullptr)
    {
        midi->Receive(midi->CallbackContext, static_cast<const UCHAR *>(WdfMemoryGetBuffer(buffer, nullptr)), usable);
    }
    WdfSpinLockRelease(midi->Lock);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
static BOOLEAN Ka6MidiEvtReadersFailed(WDFUSBPIPE /* pipe */, NTSTATUS status, USBD_STATUS usbdStatus)
{
    TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "%!FUNC! %!STATUS!, usbd %08x", status, usbdStatus);
    return TRUE; // reset the pipe and go on
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
static VOID Ka6MidiEvtSendComplete(WDFREQUEST /* request */, WDFIOTARGET /* target */, PWDF_REQUEST_COMPLETION_PARAMS params, WDFCONTEXT context)
{
    KA6_MIDI_SEND *   send = static_cast<KA6_MIDI_SEND *>(context);
    KA6_MIDI_DEVICE * midi = send->Owner;

    WdfSpinLockAcquire(midi->Lock);
    send->InUse = false;
    if (!NT_SUCCESS(params->IoStatus.Status))
    {
        ++midi->Errors;
    }
    if (midi->SendRefused)
    {
        midi->SendRefused = false;
        if (midi->SendReady != nullptr)
        {
            midi->SendReady(midi->CallbackContext);
        }
    }
    WdfSpinLockRelease(midi->Lock);
}

NONPAGED_CODE_SEG
static VOID Ka6MidiSetCallbacks(_In_ PVOID busContext, _In_opt_ KA6_MIDI_RECEIVE * receive, _In_opt_ KA6_MIDI_SEND_READY * sendReady, _In_opt_ PVOID context)
{
    KA6_MIDI_DEVICE * midi = static_cast<KA6_MIDI_DEVICE *>(busContext);

    // Callbacks run with this lock held, so none is running once it has been taken.
    WdfSpinLockAcquire(midi->Lock);
    midi->Receive = receive;
    midi->SendReady = sendReady;
    midi->CallbackContext = context;
    WdfSpinLockRelease(midi->Lock);
}

NONPAGED_CODE_SEG
static NTSTATUS Ka6MidiSend(_In_ PVOID busContext, _In_reads_bytes_(length) const UCHAR * packets, _In_ ULONG length)
{
    KA6_MIDI_DEVICE * midi = static_cast<KA6_MIDI_DEVICE *>(busContext);
    KA6_MIDI_SEND *   send = nullptr;
    WDFIOTARGET       target = nullptr;
    NTSTATUS          status = STATUS_SUCCESS;

    if ((length == 0) || (length > KA6_MIDI_MAX_SEND) || ((length % 4) != 0))
    {
        return STATUS_INVALID_PARAMETER;
    }

    WdfSpinLockAcquire(midi->Lock);
    if (!midi->Ready)
    {
        status = STATUS_DEVICE_NOT_READY;
    }
    else
    {
        for (ULONG i = 0; (i < Ka6MidiSends) && (send == nullptr); ++i)
        {
            send = midi->Sends[i].InUse ? nullptr : &midi->Sends[i];
        }
        if (send == nullptr)
        {
            midi->SendRefused = true;
            status = STATUS_DEVICE_BUSY;
        }
        else
        {
            send->InUse = true;
        }
    }

    if (NT_SUCCESS(status))
    {
        WDF_REQUEST_REUSE_PARAMS reuse;
        WDFMEMORY_OFFSET         range{0, length};

        RtlCopyMemory(WdfMemoryGetBuffer(send->Memory, nullptr), packets, length);
        WDF_REQUEST_REUSE_PARAMS_INIT(&reuse, WDF_REQUEST_REUSE_NO_FLAGS, STATUS_SUCCESS);
        status = WdfRequestReuse(send->Request, &reuse);
        if (NT_SUCCESS(status))
        {
            status = WdfUsbTargetPipeFormatRequestForWrite(midi->PipeOut, send->Request, send->Memory, &range);
        }
        if (NT_SUCCESS(status))
        {
            WdfRequestSetCompletionRoutine(send->Request, Ka6MidiEvtSendComplete, send);
            midi->OutPackets += length / 4;
            target = WdfUsbTargetPipeGetIoTarget(midi->PipeOut);
            InterlockedIncrement(&midi->Sending); // the pipe stays until this is back to zero
        }
        else
        {
            send->InUse = false;
            ++midi->Errors;
        }
    }
    WdfSpinLockRelease(midi->Lock);

    // Sent without the lock, because the completion routine can run before this returns. The callers are serialized
    // by the MIDI stream, so the order is kept.
    if (target != nullptr)
    {
        if (!WdfRequestSend(send->Request, target, WDF_NO_SEND_OPTIONS))
        {
            status = WdfRequestGetStatus(send->Request);
            WdfSpinLockAcquire(midi->Lock);
            send->InUse = false;
            ++midi->Errors;
            WdfSpinLockRelease(midi->Lock);
        }
        InterlockedDecrement(&midi->Sending);
    }
    return status;
}

PAGED_CODE_SEG
static NTSTATUS Ka6MidiCreateChild(_In_ PDEVICE_CONTEXT deviceContext, _In_ KA6_MIDI_DEVICE * midi)
{
    DECLARE_CONST_UNICODE_STRING(hardwareId, KA6_MIDI_HARDWARE_ID);
    DECLARE_CONST_UNICODE_STRING(instanceId, L"0");
    DECLARE_CONST_UNICODE_STRING(description, L"Komplete Audio 6 MIDI");
    DECLARE_CONST_UNICODE_STRING(location, L"Komplete Audio 6");

    PAGED_CODE();

    PWDFDEVICE_INIT childInit = WdfPdoInitAllocate(deviceContext->Device);
    RETURN_NTSTATUS_IF_TRUE(childInit == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    WDFDEVICE child = nullptr;
    auto      cleanup = wil::scope_exit([&]() {
        if (child != nullptr)
        {
            WdfObjectDelete(child);
        }
        if (childInit != nullptr)
        {
            WdfDeviceInitFree(childInit);
        }
    });

    WdfDeviceInitSetDeviceType(childInit, FILE_DEVICE_BUS_EXTENDER);
    RETURN_NTSTATUS_IF_FAILED(WdfPdoInitAssignDeviceID(childInit, &hardwareId));
    RETURN_NTSTATUS_IF_FAILED(WdfPdoInitAddHardwareID(childInit, &hardwareId));
    RETURN_NTSTATUS_IF_FAILED(WdfPdoInitAssignInstanceID(childInit, &instanceId));
    RETURN_NTSTATUS_IF_FAILED(WdfPdoInitAddDeviceText(childInit, &description, &location, 0x409));
    WdfPdoInitSetDefaultLocale(childInit, 0x409);

    RETURN_NTSTATUS_IF_FAILED(WdfDeviceCreate(&childInit, WDF_NO_OBJECT_ATTRIBUTES, &child));

    KA6_MIDI_BUS_INTERFACE busInterface{};
    busInterface.Header.Size = sizeof(busInterface);
    busInterface.Header.Version = KA6_MIDI_BUS_VERSION;
    busInterface.Header.Context = midi;
    busInterface.Header.InterfaceReference = WdfDeviceInterfaceReferenceNoOp;
    busInterface.Header.InterfaceDereference = WdfDeviceInterfaceDereferenceNoOp;
    busInterface.SetCallbacks = Ka6MidiSetCallbacks;
    busInterface.Send = Ka6MidiSend;

    WDF_QUERY_INTERFACE_CONFIG interfaceConfig;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&interfaceConfig, &busInterface.Header, &GUID_KA6_MIDI_BUS_INTERFACE, nullptr);
    RETURN_NTSTATUS_IF_FAILED(WdfDeviceAddQueryInterface(child, &interfaceConfig));

    WDF_DEVICE_PNP_CAPABILITIES capabilities;
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&capabilities);
    capabilities.SurpriseRemovalOK = WdfTrue;
    capabilities.Address = Ka6MidiInterface;
    WdfDeviceSetPnpCapabilities(child, &capabilities);

    RETURN_NTSTATUS_IF_FAILED(WdfFdoAddStaticChild(deviceContext->Device, child));
    midi->Child = child;
    child = nullptr;

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
static void Ka6MidiFindPipes(_In_ PDEVICE_CONTEXT deviceContext, _In_ KA6_MIDI_DEVICE * midi)
{
    PAGED_CODE();

    for (UCHAR i = 0; i < deviceContext->NumberOfConfiguredInterfaces; ++i)
    {
        WDFUSBINTERFACE usbInterface = deviceContext->Pairs[i].UsbInterface;
        if (WdfUsbInterfaceGetInterfaceNumber(usbInterface) != Ka6MidiInterface)
        {
            continue;
        }
        for (UCHAR pipeIndex = 0; pipeIndex < WdfUsbInterfaceGetNumConfiguredPipes(usbInterface); ++pipeIndex)
        {
            WDF_USB_PIPE_INFORMATION info;
            WDF_USB_PIPE_INFORMATION_INIT(&info);
            WDFUSBPIPE pipe = WdfUsbInterfaceGetConfiguredPipe(usbInterface, pipeIndex, &info);
            if ((pipe == nullptr) || (info.PipeType != WdfUsbPipeTypeBulk))
            {
                continue;
            }
            if (info.EndpointAddress == Ka6MidiPipeIn)
            {
                midi->PipeIn = pipe;
            }
            else if (info.EndpointAddress == Ka6MidiPipeOut)
            {
                midi->PipeOut = pipe;
            }
        }
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS Ka6MidiPrepareHardware(PDEVICE_CONTEXT deviceContext)
{
    WDF_OBJECT_ATTRIBUTES attributes;

    PAGED_CODE();

    KA6_MIDI_DEVICE * midi = deviceContext->Ka6Midi;
    if (midi == nullptr)
    {
        WDFMEMORY memory = nullptr;
        PVOID     buffer = nullptr;

        WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
        attributes.ParentObject = deviceContext->Device;
        RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, 'm6aK', sizeof(KA6_MIDI_DEVICE), &memory, &buffer));
        RtlZeroMemory(buffer, sizeof(KA6_MIDI_DEVICE));
        midi = static_cast<KA6_MIDI_DEVICE *>(buffer);
        NTSTATUS status = WdfSpinLockCreate(&attributes, &midi->Lock);
        if (!NT_SUCCESS(status))
        {
            WdfObjectDelete(memory);
            return status;
        }
        deviceContext->Ka6Midi = midi;
    }

    auto forgetPipes = wil::scope_exit([&]() { midi->PipeIn = midi->PipeOut = nullptr; });
    Ka6MidiFindPipes(deviceContext, midi);
    RETURN_NTSTATUS_IF_TRUE((midi->PipeIn == nullptr) || (midi->PipeOut == nullptr), STATUS_DEVICE_CONFIGURATION_ERROR);

    // These belong to the pipe, which goes away when the configuration is selected again.
    for (KA6_MIDI_SEND & send : midi->Sends)
    {
        PVOID buffer = nullptr;
        send = {};
        send.Owner = midi;
        WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
        attributes.ParentObject = midi->PipeOut;
        RETURN_NTSTATUS_IF_FAILED(WdfRequestCreate(&attributes, WdfUsbTargetPipeGetIoTarget(midi->PipeOut), &send.Request));
        attributes.ParentObject = send.Request;
        RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, 'm6aK', KA6_MIDI_MAX_SEND, &send.Memory, &buffer));
    }

    WDF_USB_PIPE_INFORMATION info;
    WDF_USB_PIPE_INFORMATION_INIT(&info);
    WdfUsbTargetPipeGetInformation(midi->PipeIn, &info);

    WDF_USB_CONTINUOUS_READER_CONFIG readerConfig;
    WDF_USB_CONTINUOUS_READER_CONFIG_INIT(&readerConfig, Ka6MidiEvtReadComplete, midi, info.MaximumPacketSize);
    readerConfig.EvtUsbTargetPipeReadersFailed = Ka6MidiEvtReadersFailed;
    RETURN_NTSTATUS_IF_FAILED(WdfUsbTargetPipeConfigContinuousReader(midi->PipeIn, &readerConfig));

    if (midi->Child == nullptr)
    {
        RETURN_NTSTATUS_IF_FAILED(Ka6MidiCreateChild(deviceContext, midi));
    }
    forgetPipes.release();

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void Ka6MidiReleaseHardware(PDEVICE_CONTEXT deviceContext)
{
    PAGED_CODE();

    if (deviceContext->Ka6Midi != nullptr)
    {
        Ka6MidiD0Exit(deviceContext);
        deviceContext->Ka6Midi->PipeIn = nullptr;
        deviceContext->Ka6Midi->PipeOut = nullptr;
    }
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
void Ka6MidiD0Entry(PDEVICE_CONTEXT deviceContext)
{
    KA6_MIDI_DEVICE * midi = deviceContext->Ka6Midi;

    if ((midi == nullptr) || (midi->PipeIn == nullptr) || (midi->PipeOut == nullptr))
    {
        return;
    }
    NTSTATUS status = WdfIoTargetStart(WdfUsbTargetPipeGetIoTarget(midi->PipeOut));
    if (NT_SUCCESS(status))
    {
        status = WdfIoTargetStart(WdfUsbTargetPipeGetIoTarget(midi->PipeIn));
    }
    WdfSpinLockAcquire(midi->Lock);
    midi->Ready = NT_SUCCESS(status);
    WdfSpinLockRelease(midi->Lock);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! %!STATUS!", status);
}

NONPAGED_CODE_SEG // takes a spin lock
_Use_decl_annotations_
void Ka6MidiD0Exit(PDEVICE_CONTEXT deviceContext)
{
    KA6_MIDI_DEVICE * midi = deviceContext->Ka6Midi;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

    if ((midi == nullptr) || (midi->PipeIn == nullptr) || (midi->PipeOut == nullptr))
    {
        return;
    }
    WdfSpinLockAcquire(midi->Lock);
    midi->Ready = false;
    WdfSpinLockRelease(midi->Lock);

    while (InterlockedCompareExchange(&midi->Sending, 0, 0) != 0)
    {
        LARGE_INTEGER interval;
        interval.QuadPart = -10000; // 1 ms
        KeDelayExecutionThread(KernelMode, FALSE, &interval);
    }

    WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(midi->PipeIn), WdfIoTargetCancelSentIo);
    WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(midi->PipeOut), WdfIoTargetCancelSentIo);
}

PAGED_CODE_SEG
_Use_decl_annotations_
void Ka6MidiGetInfo(PDEVICE_CONTEXT deviceContext, PKA6_DEVICE_INFO info)
{
    const KA6_MIDI_DEVICE * midi = deviceContext->Ka6Midi;

    PAGED_CODE();

    if (midi != nullptr)
    {
        info->MidiReady = midi->Ready ? 1 : 0;
        info->MidiInPackets = midi->InPackets;
        info->MidiOutPackets = midi->OutPackets;
        info->MidiErrors = midi->Errors;
    }
}
