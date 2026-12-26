// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    TransferObject.cpp

Abstract:

    Implement a class to manage a single USB transfer.

Environment:

    Kernel-mode Driver Framework

--*/

#include "Driver.h"
#include "Device.h"
#include "Public.h"
#include "Common.h"
#include "USBAudio.h"
#include "TransferObject.h"
#include "StreamObject.h"
#include "AudioIsochronousEngine.h"
#include "Ka6.h"

#ifndef __INTELLISENSE__
#include "TransferObject.tmh"
#endif

_Use_decl_annotations_
PAGED_CODE_SEG
TransferObject * TransferObject::Create(
    PDEVICE_CONTEXT          deviceContext,
    AudioIsochronousEngine * audioIsochronousEngine,
    StreamObject *           streamObject,
    LONG                     index,
    IsoDirection             direction
)
{
    PAGED_CODE();

    TransferObject * transferObject = new (POOL_FLAG_NON_PAGED, DRIVER_TAG) TransferObject(deviceContext, audioIsochronousEngine, streamObject, index, direction);

    if ((transferObject != nullptr) && ((transferObject->m_spinLock == nullptr) || (transferObject->m_releaseWorkItem == nullptr) || (transferObject->m_releaseWorkItemSpinLock == nullptr)))
    {
        delete transferObject;
        transferObject = nullptr;
    }

    return transferObject;
}

_Use_decl_annotations_
PAGED_CODE_SEG
TransferObject::TransferObject(
    PDEVICE_CONTEXT          deviceContext,
    AudioIsochronousEngine * audioIsochronousEngine,
    StreamObject *           streamObject,
    LONG                     index,
    IsoDirection             direction
)
    : m_deviceContext(deviceContext), m_audioIsochronousEngine(audioIsochronousEngine), m_streamObject(streamObject), m_index(index), m_direction(direction)
{
    NTSTATUS              status = STATUS_SUCCESS;
    WDF_OBJECT_ATTRIBUTES attributes;

    PAGED_CODE();

    AddRef();

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);

    attributes.ParentObject = m_deviceContext->Device;
    status = WdfSpinLockCreate(&attributes, &m_spinLock);
    ASSERT(NT_SUCCESS(status));
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfSpinLockCreate failed %!STATUS!", status);
        m_spinLock = nullptr;
        return;
    }

    WDF_WORKITEM_CONFIG workItemConfig;
    WDF_WORKITEM_CONFIG_INIT(&workItemConfig, EvtWorkItemFunction);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, WORK_ITEM_CONTEXT);

    attributes.ParentObject = m_deviceContext->Device;
    status = WdfWorkItemCreate(&workItemConfig, &attributes, &m_releaseWorkItem);

    ASSERT(NT_SUCCESS(status));
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfWorkItemCreate failed %!STATUS!", status);
        m_releaseWorkItem = nullptr;
        return;
    }

    PWORK_ITEM_CONTEXT workItemContext = GetWorkItemContext(m_releaseWorkItem);
    ASSERT(workItemContext != nullptr);

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = m_releaseWorkItem;
    status = WdfSpinLockCreate(&attributes, &m_releaseWorkItemSpinLock);

    workItemContext->SpinLock = m_releaseWorkItemSpinLock;

    ASSERT(NT_SUCCESS(status));
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfSpinLockCreate failed %!STATUS!", status);
        workItemContext->SpinLock = m_releaseWorkItemSpinLock = nullptr;
        return;
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
TransferObject::~TransferObject()
{
    ASSERT(InterlockedCompareExchange(&m_requestState, 0, 0) != toLONG(RequestState::InFlight));

    Free();

    if (m_releaseWorkItem != nullptr)
    {
        WdfObjectDelete(m_releaseWorkItem);
        m_releaseWorkItem = nullptr;
    }

    if (m_spinLock != nullptr)
    {
        WdfSpinLockAcquire(m_spinLock);
    }
    if (m_request != nullptr)
    {
        WdfObjectDelete(m_request);
        m_request = nullptr;
    }
    if (m_spinLock != nullptr)
    {
        WdfSpinLockRelease(m_spinLock);
        WdfObjectDelete(m_spinLock);
        m_spinLock = nullptr;
    }
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
LONG TransferObject::AddRef(
)
{
    return InterlockedIncrement(&m_referenceCounter);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
LONG TransferObject::Release(
)
{
    LONG counter = InterlockedDecrement(&m_referenceCounter);
    if (counter == 0)
    {
        delete this;
    }
    return counter;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
TransferObject::AttachDataBuffer(
    PUCHAR dataBuffer,
    ULONG  numIsoPackets, // Number of packets in IsoPacket within the URB.
    ULONG  isoPacketSize, // Interval per offset of IsoPacket within the URB, for receive operations.
    ULONG  maxXferSize    // Size of the buffer used for transfer in the URB.
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    //
    // This must be called immediately after the object is created.
    //
    ASSERT((m_urbMemory == nullptr) && (m_dataBufferMdl == nullptr));
    ASSERT((m_numIsoPackets == 0) && (m_isoPacketSize == 0) && (m_maxXferSize == 0));

    IF_TRUE_ACTION_JUMP(numIsoPackets == 0, status = STATUS_INVALID_PARAMETER, AttachDataBuffer_Exit);
    IF_TRUE_ACTION_JUMP(numIsoPackets > ARRAYSIZE(m_isoPacketBuffer), status = STATUS_INVALID_PARAMETER, AttachDataBuffer_Exit);
    IF_TRUE_ACTION_JUMP(isoPacketSize == 0, status = STATUS_INVALID_PARAMETER, AttachDataBuffer_Exit);
    IF_TRUE_ACTION_JUMP(maxXferSize == 0, status = STATUS_INVALID_PARAMETER, AttachDataBuffer_Exit);

    m_dataBuffer = dataBuffer;
    m_numIsoPackets = numIsoPackets;
    m_isoPacketSize = isoPacketSize;
    m_maxXferSize = maxXferSize;

AttachDataBuffer_Exit:

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::Free()
{
    if (m_spinLock != nullptr)
    {
        WdfSpinLockAcquire(m_spinLock);
    }

    if (m_dataBufferMdl != nullptr)
    {
        IoFreeMdl(m_dataBufferMdl);
        m_dataBufferMdl = nullptr;
    }

    if (m_urbMemory != nullptr)
    {
        WdfObjectDelete(m_urbMemory);
        m_urbMemory = nullptr;
        m_urb = nullptr;
    }
    m_dataBuffer = nullptr;

    if (m_spinLock != nullptr)
    {
        WdfSpinLockRelease(m_spinLock);
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
TransferObject::Reset()
{
    PAGED_CODE();

    m_feedbackSamples = 0;
    m_presendSamples = 0;

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
NTSTATUS
TransferObject::SetUrbIsochronousParameters(
    ULONG      startFrame,
    WDFUSBPIPE pipe,
    bool       asap
)
{
    NTSTATUS              status = STATUS_SUCCESS;
    WDF_OBJECT_ATTRIBUTES attributes;

    //
    // The previous request must already have been deleted by its completion processing (FreeRequest), or made ready to be sent again (Ka6ReuseRequest).
    // Never delete m_request here: it may still be owned by the I/O target or by a running completion routine.
    // This check is done before the scope_exit below so that a request this function did not create is never deleted.
    //
    if ((m_request != nullptr) && !m_ka6RequestReady)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! m_request %p is still alive, m_index = %u", m_request, m_index);
        return STATUS_INVALID_DEVICE_STATE;
    }

    auto setUrbIsochronousParametersScope = wil::scope_exit([&]() {
        if (!NT_SUCCESS(status))
        {
            if (status == STATUS_INVALID_PARAMETER)
            {
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, " - NumPackets = %d, PacketSize = %d, maxXferSize = %d, pipe = %p, m_dataBuffer = %p", m_numIsoPackets, m_isoPacketSize, m_maxXferSize, pipe, m_dataBuffer);
            }
            if (status == STATUS_UNSUCCESSFUL)
            {
                TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, " - ContiguousMemory = %p, m_request = %p", m_audioIsochronousEngine->GetContiguousMemory(), m_request);
            }
            Free();
        }

        if (!NT_SUCCESS(status))
        {
            WdfSpinLockAcquire(m_spinLock);

            // Since WdfRequestCreate is used to create the request within this function, the following call is unnecessary.
            // WdfRequestCompleteWithInformation(request, status, 0);
            if (m_request != nullptr)
            {
                WdfObjectDelete(m_request);
                m_request = nullptr;
            }
            WdfSpinLockRelease(m_spinLock);
        }
    });

    RETURN_NTSTATUS_IF_TRUE_ACTION(pipe == nullptr, status = STATUS_INVALID_PARAMETER, status);
    RETURN_NTSTATUS_IF_TRUE_ACTION(m_audioIsochronousEngine->GetContiguousMemory() == nullptr, status = STATUS_UNSUCCESSFUL, status);
    RETURN_NTSTATUS_IF_TRUE_ACTION(m_dataBuffer == nullptr, status = STATUS_INVALID_PARAMETER, status);
    RETURN_NTSTATUS_IF_TRUE_ACTION(m_numIsoPackets == 0, status = STATUS_UNSUCCESSFUL, status);

    // Since the context set by WdfDeviceInitSetRequestAttributes() is not applied to the request created here, a new ISOCHRONOUS_REQUEST_CONTEXT is set.
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, ISOCHRONOUS_REQUEST_CONTEXT);
    attributes.ParentObject = m_deviceContext->Device;

    // If nullptr is specified for the WDFIOTARGET IoTarget in WdfRequestCreate(),
    // a BSOD with KMODE_EXCEPTION_NOT_HANDLED (1e) will occur in WdfRequestRetrieveInputWdmMdl().
    // If WDF_OBJECT_ATTRIBUTES::ParentObject is nullptr in WdfRequestCreate(),
    // a BSOD with DRIVER_IRQL_NOT_LESS_OR_EQUAL (d1) will occur in FxRequest::GetMdl within WdfRequestRetrieveInputWdmMdl().
    {
        WdfSpinLockAcquire(m_spinLock);
        if (m_request == nullptr)
        {
            status = WdfRequestCreate(&attributes, WdfUsbTargetPipeGetIoTarget(pipe), &m_request);
        }
        m_ka6RequestReady = false;
        WdfSpinLockRelease(m_spinLock);
    }
    RETURN_NTSTATUS_IF_FAILED_MSG(status, "WdfRequestCreate failed");

    {
        WdfSpinLockAcquire(m_spinLock);
        if (m_dataBufferMdl == nullptr)
        {
            // Using an MDL allocated with maxXferSize set to 0 causes a DRIVER_IRQL_NOT_LESS_OR_EQUAL (d1) BSOD in USBXHCI.SYS.
            m_dataBufferMdl = IoAllocateMdl(m_dataBuffer, (ULONG)m_maxXferSize, FALSE, FALSE, nullptr);
            if (m_dataBufferMdl == nullptr)
            {
                WdfSpinLockRelease(m_spinLock);
                status = STATUS_INSUFFICIENT_RESOURCES;
                RETURN_NTSTATUS_IF_FAILED(status);
            }
            MmBuildMdlForNonPagedPool(m_dataBufferMdl);
        }
        WdfSpinLockRelease(m_spinLock);
    }

    {
        WdfSpinLockAcquire(m_spinLock);
        if (m_urbMemory == nullptr)
        {
            //
            // Allocate memory for URB.
            //
            WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
            status = WdfUsbTargetDeviceCreateIsochUrb(m_deviceContext->UsbDevice, &attributes, m_numIsoPackets, &m_urbMemory, nullptr);

            if (!NT_SUCCESS(status))
            {
                WdfSpinLockRelease(m_spinLock);
                RETURN_NTSTATUS_IF_FAILED_MSG(status, "WdfUsbTargetDeviceCreateIsochUrb failed");
            }
            m_urb = static_cast<PURB>(WdfMemoryGetBuffer(m_urbMemory, nullptr));
        }
        WdfSpinLockRelease(m_spinLock);
    }

    ULONG siz = GET_ISO_URB_SIZE(m_numIsoPackets);

    m_urb->UrbIsochronousTransfer.StartFrame = startFrame;
    m_urb->UrbIsochronousTransfer.Hdr.Length = (USHORT)siz;
    m_urb->UrbIsochronousTransfer.Hdr.Function = URB_FUNCTION_ISOCH_TRANSFER;
    m_urb->UrbIsochronousTransfer.PipeHandle = WdfUsbTargetPipeWdmGetPipeHandle(pipe);
    m_urb->UrbIsochronousTransfer.TransferBufferMDL = m_dataBufferMdl;
    m_urb->UrbIsochronousTransfer.NumberOfPackets = m_numIsoPackets;
    m_urb->UrbIsochronousTransfer.UrbLink = nullptr;

    if (m_direction == IsoDirection::Out)
    {
        const AUDIO_STREAM_PROPERTY_SET & properties = m_audioIsochronousEngine->GetAudioStreamPropertySet();
        ULONG                             totalProcessedBytes = 0;

        m_urb->UrbIsochronousTransfer.TransferFlags = USBD_TRANSFER_DIRECTION_OUT | (asap ? USBD_START_ISO_TRANSFER_ASAP : 0);
        m_urb->UrbIsochronousTransfer.TransferBufferLength = m_streamObject->CalculateTransferSizeAndSetURB(m_index, m_urb, m_numIsoPackets, &m_asyncPacketsCount, &m_syncPacketsCount);

        for (ULONG i = 0; i < m_numIsoPackets; ++i)
        {
            USBD_ISO_PACKET_DESCRIPTOR & isoPacket = m_urb->UrbIsochronousTransfer.IsoPacket[i];

            isoPacket.Status = 0;
            m_isoPacketBuffer[i] = &(m_dataBuffer[isoPacket.Offset]);
            m_isoPacketLength[i] = isoPacket.Length;
            m_totalProcessedBytesSoFar[i] = totalProcessedBytes;
            totalProcessedBytes += isoPacket.Length;
        }

        Ka6FillTransfer(m_deviceContext, m_dataBuffer, m_urb->UrbIsochronousTransfer.TransferBufferLength, properties.OutputProperty.BytesPerBlock, properties.OutputProperty.BytesPerSample, properties.AudioProperty.SampleRate);
    }
    else
    {
        if (m_direction == IsoDirection::Feedback)
        {
            // Anything found here after the transfer was put there by the transfer.
            RtlZeroMemory(m_dataBuffer, static_cast<SIZE_T>(m_numIsoPackets) * m_isoPacketSize);
        }

        m_urb->UrbIsochronousTransfer.TransferFlags = USBD_TRANSFER_DIRECTION_IN | (asap ? USBD_START_ISO_TRANSFER_ASAP : 0);
        m_urb->UrbIsochronousTransfer.TransferBufferLength = m_numIsoPackets * m_isoPacketSize;

        for (ULONG i = 0; i < m_numIsoPackets; ++i)
        {
            USBD_ISO_PACKET_DESCRIPTOR & isoPacket = m_urb->UrbIsochronousTransfer.IsoPacket[i];

            isoPacket.Offset = i * m_isoPacketSize;
            isoPacket.Length = (m_direction == IsoDirection::In) ? m_isoPacketSize : 0;
            isoPacket.Status = 0;
            m_isoPacketBuffer[i] = &(m_dataBuffer[isoPacket.Offset]);
            // m_isoPacketLength still describes the last transfer, which the mixing thread may be reading.
        }
    }

    if (m_direction == IsoDirection::In)
    {
        m_ka6Marked = false; // the mixing thread still has to read the audio of the last transfer, so mark later
    }

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
NTSTATUS
TransferObject::FreeRequest()
{
    NTSTATUS status = STATUS_SUCCESS;

    WdfSpinLockAcquire(m_spinLock);
    if (m_request != nullptr)
    {
        // Don't call WdfRequestComplete() on a Request created with WdfRequestCreate(); instead, call WdfObjectDelete().
        // https://learn.microsoft.com/ja-jp/windows-hardware/drivers/ddi/wdfrequest/nf-wdfrequest-wdfrequestcreate
        // https://learn.microsoft.com/ja-jp/windows-hardware/drivers/wdf/completing-i-o-requests
        // Calling WdfRequestCompleteWithInformation() causes a BSOD.
        // WdfRequestCompleteWithInformation(Request, status = STATUS_SUCCESS, length);
        WdfObjectDelete(m_request);
        m_request = nullptr;
    }

    WdfSpinLockRelease(m_spinLock);

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::Ka6ReuseRequest()
{
    // Called by the completion routine, which owns the request until it is sent again.
    WdfSpinLockAcquire(m_spinLock);
    if (m_request != nullptr)
    {
        WDF_REQUEST_REUSE_PARAMS reuse;
        WDF_REQUEST_REUSE_PARAMS_INIT(&reuse, WDF_REQUEST_REUSE_NO_FLAGS, STATUS_SUCCESS);

        // CancelRequest may still be using the request outside the lock. Then it is replaced by a new one, as FreeRequest does.
        if (!m_ka6CancelSeen && NT_SUCCESS(WdfRequestReuse(m_request, &reuse)))
        {
            m_ka6RequestReady = true;
        }
        else
        {
            WdfObjectDelete(m_request);
            m_request = nullptr;
            m_ka6CancelSeen = false;
        }
    }
    WdfSpinLockRelease(m_spinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
NTSTATUS
TransferObject::SendIsochronousRequest(
    IsoDirection                       direction,
    PFN_WDF_REQUEST_COMPLETION_ROUTINE completionRoutine,
    bool                               isResend,
    bool &                             sent
)
{
    NTSTATUS                     status = STATUS_SUCCESS;
    WDFUSBPIPE                   pipe = nullptr;
    PISOCHRONOUS_REQUEST_CONTEXT requestContext = nullptr;

    sent = false;

    RETURN_NTSTATUS_IF_TRUE_ACTION(m_deviceContext->Device == nullptr, status = STATUS_UNSUCCESSFUL, status);
    RETURN_NTSTATUS_IF_TRUE_ACTION(m_request == nullptr, status = STATUS_UNSUCCESSFUL, status);

    WdfSpinLockAcquire(m_spinLock);

    if (direction == IsoDirection::In)
    {
        pipe = m_audioIsochronousEngine->GetInputInterfaceAndPipe().Pipe;
    }
    else if (direction == IsoDirection::Out)
    {
        pipe = m_audioIsochronousEngine->GetOutputInterfaceAndPipe().Pipe;
    }
    else
    {
        pipe = m_audioIsochronousEngine->GetFeedbackInterfaceAndPipe().Pipe;
    }

    requestContext = GetIsochronousRequestContext(m_request);
    NT_ASSERT(requestContext != nullptr);

    //
    // Associate the URB with the request.
    // WdfUsbTargetPipeFormatRequestForUrb is called while holding m_spinLock intentionally.
    // It can be called at IRQL <= DISPATCH_LEVEL, only formats the request without issuing I/O, so the impact on the lock hold time is small.
    // WdfRequestSend is called outside the lock.
    //
    status = WdfUsbTargetPipeFormatRequestForUrb(pipe, m_request, m_urbMemory, nullptr);
    if (!NT_SUCCESS(status))
    {
        WdfSpinLockRelease(m_spinLock);
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfUsbTargetPipeFormatRequestForUrb failed");
        return status;
    }
    WdfRequestSetCompletionRoutine(m_request, completionRoutine, requestContext);

    requestContext->DeviceContext = m_deviceContext;
    requestContext->IsochronousRequestSpinLock = m_deviceContext->IsochronousRequestSpinLock;

    {
        WdfSpinLockAcquire(requestContext->IsochronousRequestSpinLock);
        requestContext->AudioIsochronousEngine = m_audioIsochronousEngine;
        requestContext->StreamObject = m_streamObject;
        requestContext->TransferObject = this;
        if (!isResend)
        {
            m_audioIsochronousEngine->AddRef();
            m_streamObject->AddRef();
            AddRef();
        }
        requestContext->ReleaseWorkItem = m_releaseWorkItem;

        WdfSpinLockRelease(requestContext->IsochronousRequestSpinLock);
    }

    WdfSpinLockRelease(m_spinLock);

    //
    // Count the request as outstanding before it is handed to the I/O target.
    // The count is decremented by TransferObject::EvtWorkItemFunction after the completion routine has finished
    // and the references held by ISOCHRONOUS_REQUEST_CONTEXT have been released, or below if WdfRequestSend fails.
    //
    // A request that is sent again keeps the references and the count it already has. They stay with the completion routine if the send fails.
    //
    if (!isResend)
    {
        m_streamObject->IncrementPendingRequests();
    }

    InterlockedExchange(&m_requestState, toLONG(RequestState::InFlight));
    if (WdfRequestSend(m_request, WdfUsbTargetPipeGetIoTarget(pipe), WDF_NO_SEND_OPTIONS) == FALSE)
    {
        InterlockedCompareExchange(&m_requestState, toLONG(RequestState::Idle), toLONG(RequestState::InFlight));
        status = WdfRequestGetStatus(m_request);

        WdfSpinLockAcquire(requestContext->IsochronousRequestSpinLock);
        AudioIsochronousEngine * audioIsochronousEngine = requestContext->AudioIsochronousEngine;
        StreamObject *           streamObject = requestContext->StreamObject;
        TransferObject *         transferObject = requestContext->TransferObject;

        requestContext->TransferObject = nullptr;
        requestContext->StreamObject = nullptr;
        requestContext->AudioIsochronousEngine = nullptr;
        requestContext->ReleaseWorkItem = nullptr;
        WdfSpinLockRelease(requestContext->IsochronousRequestSpinLock);

        if (isResend)
        {
            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfRequestSend failed %!STATUS!", status);
            return status;
        }

        if (streamObject != nullptr)
        {
            streamObject->Release();
            streamObject = nullptr;
        }

        if (audioIsochronousEngine != nullptr)
        {
            audioIsochronousEngine->Release();
            audioIsochronousEngine = nullptr;
        }

        if (transferObject != nullptr)
        {
            transferObject->Release();
            transferObject = nullptr;
        }

        //
        // The request was not sent, so no completion routine will run for it.
        // The StreamObject is still referenced by this TransferObject's owner (AudioIsochronousEngine::m_streamObject).
        //
        m_streamObject->DecrementPendingRequests();

        if (!NT_SUCCESS(status))
        {
            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfRequestSend failed");
            return status;
        }
        return status;
    }

    // It may already have finished on another processor and taken this object with it, so nothing of it may be used from here on.
    sent = true;

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
NTSTATUS
TransferObject::CancelRequest()
{
    NTSTATUS status = STATUS_SUCCESS;

    if (InterlockedCompareExchange(&m_requestState, toLONG(RequestState::Cancelling), toLONG(RequestState::InFlight)) == toLONG(RequestState::InFlight))
    {
        //
        // Only request cancellation here. Ownership of the sent request stays with the completion path:
        //  - ISOCHRONOUS_REQUEST_CONTEXT keeps its references to AudioIsochronousEngine / StreamObject / TransferObject
        //    until the completion routine has run, so none of them can be destroyed while the request is outstanding.
        //  - The completion processing deletes the request (FreeRequest) and decrements the pending request count.
        //  - StopIsoStream() waits for the pending request count to reach zero before releasing the objects.
        //
        // Keep the request object valid while canceling the sent request, because the completion routine may delete it concurrently.
        // https://learn.microsoft.com/en-us/windows-hardware/drivers/wdf/synchronizing-cancellation-of-sent-requests
        //
        WDFREQUEST request = nullptr;

        WdfSpinLockAcquire(m_spinLock);
        if (m_request != nullptr)
        {
            request = m_request;
            m_ka6CancelSeen = true; // from here on Ka6ReuseRequest leaves this request alone
            WdfObjectReference(request);
        }
        WdfSpinLockRelease(m_spinLock);

        if (request != nullptr)
        {
            WdfRequestCancelSentRequest(request);
            WdfObjectDereference(request);
        }
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::CompleteRequest(
    ULONGLONG qpcPosition,
    ULONGLONG periodQPCPosition
)
{
    WdfSpinLockAcquire(m_spinLock);

    InterlockedExchange(&m_requestState, toLONG(RequestState::Idle));
    m_qpcPosition = qpcPosition;
    m_periodQPCPosition = periodQPCPosition;
    WdfSpinLockRelease(m_spinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
USBD_STATUS
TransferObject::GetUSBDStatus()
{
    USBD_STATUS usbdStatus = USBD_STATUS_SUCCESS;

    WdfSpinLockAcquire(m_spinLock);
    if (m_urb == nullptr)
    {
        // Treat it as a success
        usbdStatus = USBD_STATUS_SUCCESS;
    }
    else
    {
        usbdStatus = m_urb->UrbHeader.Status;
    }
    WdfSpinLockRelease(m_spinLock);

    return usbdStatus;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG
TransferObject::GetStartFrame()
{
    ULONG startFrame = 0;

    WdfSpinLockAcquire(m_spinLock);
    if (m_urb != nullptr)
    {
        startFrame = m_urb->UrbIsochronousTransfer.StartFrame;
    }
    WdfSpinLockRelease(m_spinLock);

    return startFrame;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
NTSTATUS
TransferObject::UpdateTransferredBytesInThisIrp(ULONG & transferredBytesInThisIrp, ULONG * invalidPacket)
{
    NTSTATUS status = STATUS_SUCCESS;
    transferredBytesInThisIrp = 0;

    WdfSpinLockAcquire(m_spinLock);

    if (m_urb != nullptr)
    {
        switch (m_direction)
        {
        case IsoDirection::In: {
            for (ULONG i = 0; i < m_urb->UrbIsochronousTransfer.NumberOfPackets; ++i)
            {
                USBD_STATUS usbdStatus = m_urb->UrbIsochronousTransfer.IsoPacket[i].Status;
                if (!USBD_SUCCESS(usbdStatus))
                {
                    TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "in frame %u iso packet %d : failed with status %08x, %d bytes", m_urb->UrbIsochronousTransfer.StartFrame, i, usbdStatus, m_urb->UrbIsochronousTransfer.IsoPacket[i].Length);
                    status = STATUS_UNSUCCESSFUL;
                }
                else
                {
                    ULONG length = m_urb->UrbIsochronousTransfer.IsoPacket[i].Length;
                    transferredBytesInThisIrp += length;
                    // Detect when a sample ends in the middle of a packet.
                    if (((length % (m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock) != 0) || (((length < m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock * (m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.SamplesPerPacket - 1)) ||
                                                                                                                                  (length > m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock * (m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.SamplesPerPacket + 1))))))
                    {
                        if (length != 0)
                        {
                            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "in frame %u iso packet %d : invalid length %u bytes, in %u bytes per sample, %u samples per packet", m_urb->UrbIsochronousTransfer.StartFrame, i, length, m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock, m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.SamplesPerPacket);

                            if (invalidPacket != nullptr)
                            {
                                ++(*invalidPacket);
                            }
                            // SPEC-COMPLIANT: No error handling needed for now - may be revisited if requirements change
                        }
                        else
                        {
                            TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "in frame %u iso packet %d : zero length, in %u bytes per sample, %u samples per packet", m_urb->UrbIsochronousTransfer.StartFrame, i, m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock, m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.SamplesPerPacket);
                        }
                    }
                    if (length != 0)
                    {
                        ULONG measuredSampleRate = m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.MeasuredSampleRate;
                        // detecting sampling rate
                        m_streamObject->CalculateSampleRate(true, m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock, m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.PacketsPerSec, length, measuredSampleRate);
                        m_audioIsochronousEngine->SetMeasuredSampleRate(true, measuredSampleRate);
                    }
                }
            }
        }
        break;
        case IsoDirection::Out: {
            for (ULONG i = 0; i < m_urb->UrbIsochronousTransfer.NumberOfPackets; ++i)
            {
                USBD_STATUS usbdStatus = m_urb->UrbIsochronousTransfer.IsoPacket[i].Status;

                if (!USBD_SUCCESS(usbdStatus))
                {
                    TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "out frame %u iso packet %d : failed with status %08x, %d bytes, packet head %02x %02x %02x %02x", m_urb->UrbIsochronousTransfer.StartFrame, i, usbdStatus, m_urb->UrbIsochronousTransfer.IsoPacket[i].Length, m_dataBuffer[m_urb->UrbIsochronousTransfer.IsoPacket[i].Offset], m_dataBuffer[m_urb->UrbIsochronousTransfer.IsoPacket[i].Offset + 1], m_dataBuffer[m_urb->UrbIsochronousTransfer.IsoPacket[i].Offset + 2], m_dataBuffer[m_urb->UrbIsochronousTransfer.IsoPacket[i].Offset + 3]);
                    status = STATUS_UNSUCCESSFUL;
                    // SPEC-COMPLIANT: No error handling needed for now - may be revisited if requirements change
                }
                else
                {
                    ULONG measuredSampleRate = m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.MeasuredSampleRate;

                    // The following two comments are from sample code in Microsoft's documentation.
                    // Length is a return value for isochronous IN transfers.
                    // Length is ignored by the USB driver stack for isochronous OUT transfers.
                    // https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/transfer-data-to-isochronous-endpoints
                    // For this reason, it is not possible to detect when a sample ends in the middle of a packet.

                    // detecting sampling rate
                    ULONG length = m_urb->UrbIsochronousTransfer.IsoPacket[i].Length;
                    m_streamObject->CalculateSampleRate(false, m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.BytesPerBlock, m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.PacketsPerSec, length, measuredSampleRate);
                    m_audioIsochronousEngine->SetMeasuredSampleRate(false, measuredSampleRate);
                }
            }
            // For isochronous out, IsoPacket[].Length field is not updated by the USB stack.
            transferredBytesInThisIrp = m_urb->UrbIsochronousTransfer.TransferBufferLength;
        }
        break;
        case IsoDirection::Feedback: {
            for (ULONG i = 0; i < m_urb->UrbIsochronousTransfer.NumberOfPackets; ++i)
            {
                USBD_STATUS usbdStatus = m_urb->UrbIsochronousTransfer.IsoPacket[i].Status;
                if (!USBD_SUCCESS(usbdStatus))
                {
                    status = STATUS_UNSUCCESSFUL;
                }
                else
                {
                    transferredBytesInThisIrp += m_urb->UrbIsochronousTransfer.IsoPacket[i].Length;
                }
            }
        }
        break;
        default:
            break;
        }
        m_transferredBytesInThisIrp = transferredBytesInThisIrp;
        m_totalBytesProcessed += transferredBytesInThisIrp;
    }

    WdfSpinLockRelease(m_spinLock);

    return status;
}

// An input packet can get lost on the bus. Left out, the ASIO program would get that many samples too few, and as it hands over as many as
// it gets, its output would be later for good. So put a straight line between the samples before and after it in its place.
_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::Ka6FillLostPackets()
{
    const auto &    properties = m_audioIsochronousEngine->GetAudioStreamPropertySet();
    const ULONG     bytesPerBlock = properties.InputProperty.BytesPerBlock;
    const ULONG     channels = bytesPerBlock / sizeof(LONG);
    const ULONGLONG rate = properties.AudioProperty.SampleRate;
    const LONG *    before = nullptr;

    ASSERT(m_direction == IsoDirection::In);

    WdfSpinLockAcquire(m_spinLock);
    if ((m_urb != nullptr) && (m_dataBuffer != nullptr) && (channels != 0) && (properties.InputProperty.BytesPerSample == sizeof(LONG)))
    {
        auto &      packets = m_urb->UrbIsochronousTransfer.IsoPacket;
        const ULONG count = min(m_numIsoPackets, m_urb->UrbIsochronousTransfer.NumberOfPackets);
        const auto  isGood = [&](ULONG i) { return USBD_SUCCESS(packets[i].Status) && (packets[i].Length >= bytesPerBlock) && (packets[i].Length <= m_isoPacketSize); };

        for (ULONG i = 0; i < count; ++i)
        {
            LONG * const data = reinterpret_cast<LONG *>(m_dataBuffer + i * m_isoPacketSize);
            if (!isGood(i))
            {
                const ULONG  samples = static_cast<ULONG>((i + 1) * rate / 8000 - i * rate / 8000);
                const LONG * after = ((i + 1 < count) && isGood(i + 1)) ? reinterpret_cast<const LONG *>(m_dataBuffer + (i + 1) * m_isoPacketSize) : before;
                if ((samples == 0) || (samples * bytesPerBlock > m_isoPacketSize))
                {
                    continue;
                }
                for (ULONG channel = 0; channel < channels; ++channel)
                {
                    const LONGLONG to = (after != nullptr) ? after[channel] : 0;
                    const LONGLONG from = (before != nullptr) ? before[channel] : to;
                    for (ULONG sample = 0; sample < samples; ++sample)
                    {
                        data[sample * channels + channel] = static_cast<LONG>(from + (to - from) * (sample + 1) / (samples + 1));
                    }
                }
                packets[i].Length = samples * bytesPerBlock;
                packets[i].Status = USBD_STATUS_SUCCESS;
                InterlockedIncrement(&m_deviceContext->Ka6LostPackets);
            }
            before = data + (packets[i].Length / bytesPerBlock - 1) * channels;
        }
    }
    WdfSpinLockRelease(m_spinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::RecordIsoPacketLength()
{
    ULONG totalProcessedBytes = 0;

    ASSERT(m_direction == IsoDirection::In);
    ASSERT(m_urb != nullptr);
    ASSERT(m_urb->UrbIsochronousTransfer.NumberOfPackets == m_numIsoPackets);

    WdfSpinLockAcquire(m_spinLock);
    m_ka6Marked = false; // the results below are final
    for (ULONG i = 0; i < min(m_ka6EarlyCount, m_numIsoPackets); ++i)
    {
        const bool sameLength = (m_ka6EarlyLength[i] == m_urb->UrbIsochronousTransfer.IsoPacket[i].Length);
        if (!sameLength || (m_ka6HasCheck[i] && (m_ka6Check[i] != Ka6GetCheck(i, m_ka6EarlyLength[i]))))
        {
            InterlockedIncrement(&m_deviceContext->Ka6EarlyWrong);
        }
    }
    m_ka6EarlyCount = 0;
    WdfSpinLockRelease(m_spinLock);

    for (ULONG i = 0; i < m_urb->UrbIsochronousTransfer.NumberOfPackets; ++i)
    {
        m_totalProcessedBytesSoFar[i] = totalProcessedBytes;
        m_isoPacketLength[i] = m_urb->UrbIsochronousTransfer.IsoPacket[i].Length;
        totalProcessedBytes += m_isoPacketLength[i];
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG TransferObject::Ka6GetMarkOffset() const
{
    // The last value of the shortest packet expected at this rate: one sample below the average.
    const ULONG bytesPerBlock = m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock;
    const ULONG samples = m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate / 8000;
    const ULONG end = (samples > 1) ? (samples - 1) * bytesPerBlock : 0;
    return ((end >= 2 * sizeof(ULONG)) && (end <= m_isoPacketSize)) ? end - sizeof(ULONG) : 0;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::Ka6MarkBuffer()
{
    WdfSpinLockAcquire(m_spinLock);
    const ULONG tail = Ka6GetMarkOffset();
    const ULONG bytesPerBlock = m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock;
    if ((m_direction == IsoDirection::In) && (m_dataBuffer != nullptr) && (tail != 0))
    {
        // Both ends of each packet, so it shows when the device has overwritten them.
        for (ULONG i = 0; i < m_numIsoPackets; ++i)
        {
            *reinterpret_cast<volatile ULONG *>(m_dataBuffer + i * m_isoPacketSize) = c_Ka6Mark;
            *reinterpret_cast<volatile ULONG *>(m_dataBuffer + i * m_isoPacketSize + tail) = c_Ka6Mark;
            // The next samples may or may not come. Their marks show the length.
            for (ULONG extra = 0, offset = tail + sizeof(ULONG); (extra < 3) && (offset + sizeof(ULONG) <= m_isoPacketSize); ++extra, offset += bytesPerBlock)
            {
                *reinterpret_cast<volatile ULONG *>(m_dataBuffer + i * m_isoPacketSize + offset) = c_Ka6Mark;
            }
        }
        m_ka6EarlyCount = 0;
        m_ka6Marked = true;
    }
    WdfSpinLockRelease(m_spinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG TransferObject::Ka6CountArrivedPackets()
{
    ULONG arrived = MAXULONG;

    WdfSpinLockAcquire(m_spinLock);
    const ULONG tail = Ka6GetMarkOffset();
    if (m_ka6Marked && (m_dataBuffer != nullptr) && (tail != 0))
    {
        arrived = 0;
        while ((arrived < m_numIsoPackets) &&
               (*reinterpret_cast<volatile ULONG *>(m_dataBuffer + arrived * m_isoPacketSize) != c_Ka6Mark) &&
               (*reinterpret_cast<volatile ULONG *>(m_dataBuffer + arrived * m_isoPacketSize + tail) != c_Ka6Mark))
        {
            ++arrived;
        }
    }
    WdfSpinLockRelease(m_spinLock);
    return arrived;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG TransferObject::Ka6GetCheck(ULONG packet, ULONG length) const
{
    ULONG check = 0;
    for (ULONG offset = 0; offset + sizeof(ULONG) <= min(length, m_isoPacketSize); offset += sizeof(ULONG))
    {
        check = _rotl(check, 1) ^ *reinterpret_cast<const volatile ULONG *>(m_dataBuffer + packet * m_isoPacketSize + offset);
    }
    return check;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG TransferObject::Ka6TakeEarlyPackets(bool takeLast, ULONGLONG startQpc)
{
    // Data arrives in order, so once a packet has come in, the one before it is complete.
    const ULONG arrived = Ka6CountArrivedPackets();
    const ULONG keep = takeLast ? 0 : 1;
    if ((arrived == MAXULONG) || (arrived <= keep))
    {
        return 0;
    }

    const ULONG usable = min(arrived - keep, static_cast<ULONG>(ARRAYSIZE(m_ka6EarlyLength)));
    if (takeLast && (usable > m_ka6EarlyCount))
    {
        // Only one or two samples of the newest packet can still be on their way, which takes about 1 us on the bus.
        KeStallExecutionProcessor(2);
    }
    WdfSpinLockAcquire(m_spinLock);
    const ULONG tail = Ka6GetMarkOffset();
    if (!m_ka6Marked || (m_dataBuffer == nullptr) || (tail == 0))
    {
        WdfSpinLockRelease(m_spinLock);
        return 0; // finished meanwhile
    }
    const ULONG bytesPerBlock = m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock;
    m_ka6EarlyStartQpc = startQpc;
    for (ULONG packet = m_ka6EarlyCount; packet < usable; ++packet)
    {
        ULONG length = tail + sizeof(ULONG);
        for (ULONG extra = 0; (extra < 3) && (length + bytesPerBlock <= m_isoPacketSize) &&
                              (*reinterpret_cast<volatile ULONG *>(m_dataBuffer + packet * m_isoPacketSize + length) != c_Ka6Mark);
             ++extra)
        {
            length += bytesPerBlock;
        }
        m_ka6EarlyLength[packet] = length;
        m_isoPacketLength[packet] = length;
        m_totalProcessedBytesSoFar[packet] = (packet == 0) ? 0 : (m_totalProcessedBytesSoFar[packet - 1] + m_isoPacketLength[packet - 1]);
        // The newest packet is the one that could still change, so check all of them when it is used.
        m_ka6HasCheck[packet] = takeLast || ((packet == 0) && (m_index == 0));
        if (m_ka6HasCheck[packet])
        {
            m_ka6Check[packet] = Ka6GetCheck(packet, length);
        }
        m_ka6EarlyCount = packet + 1;
        InterlockedIncrement(&m_deviceContext->Ka6EarlyPackets);
    }
    WdfSpinLockRelease(m_spinLock);
    return usable;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONGLONG TransferObject::Ka6GetStartQpc() const
{
    const KA6_SEND_SETTINGS & send = m_deviceContext->Ka6SendInUse;
    const ULONGLONG           perMs = m_deviceContext->Ka6QpcPerMs;

    // With a lead, transfers last 1 ms and m_qpcPosition is when this one last finished.
    if ((m_direction == IsoDirection::In) && (send.LeadEighths != 0) && (send.EarlyInput != 0))
    {
        return m_ka6Marked ? m_ka6EarlyStartQpc : (m_qpcPosition - perMs);
    }
    if ((m_direction == IsoDirection::Out) && (send.LeadEighths != 0))
    {
        // It plays after all the others that were queued then, and is written this much before that.
        return m_qpcPosition + perMs * (send.Tuning.Transfers - 1) - perMs * send.LeadEighths / 8;
    }
    return m_qpcPosition;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG TransferObject::GetFeedbackSum(ULONG & validFeedback)
{
    ULONG feedbackSum = 0;
    validFeedback = 0;

    ASSERT(m_direction == IsoDirection::Feedback);
    ASSERT(m_urb != nullptr);
    ASSERT(m_urb->UrbIsochronousTransfer.NumberOfPackets == m_numIsoPackets);

    for (ULONG i = 0; i < m_urb->UrbIsochronousTransfer.NumberOfPackets; ++i)
    {
        PUCHAR inBuffer = (PUCHAR)(m_dataBuffer) + m_urb->UrbIsochronousTransfer.IsoPacket[i].Offset;
        ULONG  feedbackValue = 0;

        // A packet that failed or came back empty leaves old data in the buffer, so it must not be counted.
        const bool received = USBD_SUCCESS(m_urb->UrbIsochronousTransfer.IsoPacket[i].Status) && (m_urb->UrbIsochronousTransfer.IsoPacket[i].Length >= 3);
        InterlockedIncrement(&m_deviceContext->Ka6FeedbackPackets);
        if (!received)
        {
            InterlockedIncrement(&m_deviceContext->Ka6FeedbackMissing);
        }
        if (!received)
        {
            continue;
        }

        if (m_urb->UrbIsochronousTransfer.IsoPacket[i].Length == 3)
        {
            // If the length is 3 bytes, the value is treated as a 24-bit fixed-point number in 10.14 format.
            feedbackValue = ((ULONG)inBuffer[0]) | (((ULONG)inBuffer[1]) << 8) | (((ULONG)inBuffer[2]) << 16);
        }
        else
        {
            // If the length is any other value, the value is treated as a 32-bit fixed-point number in 16.16 format.
            feedbackValue = *(PULONG)inBuffer;
        }
        if ((m_urb->UrbIsochronousTransfer.IsoPacket[i].Length != 3) && (feedbackValue != 0))
        {
            // A clock can't be off by more than an eighth. Believing such a report would upset the size of many packets to come.
            const ULONG nominal = static_cast<ULONG>((static_cast<ULONGLONG>(m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate) << 16) / (m_deviceContext->FramesPerMs * 1000));
            if ((feedbackValue < nominal - nominal / 8) || (feedbackValue > nominal + nominal / 8))
            {
                InterlockedIncrement(&m_deviceContext->Ka6FeedbackBad);
                m_deviceContext->Ka6FeedbackBadLast = feedbackValue;
                continue;
            }
        }
        if (feedbackValue != 0)
        {
            m_deviceContext->Ka6FeedbackLast = feedbackValue;
            m_deviceContext->Ka6FeedbackMin = (m_deviceContext->Ka6FeedbackMin == 0) ? feedbackValue : min(m_deviceContext->Ka6FeedbackMin, feedbackValue);
            m_deviceContext->Ka6FeedbackMax = max(m_deviceContext->Ka6FeedbackMax, feedbackValue);
            m_deviceContext->Ka6DriverRate = m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate;
            m_streamObject->SetFeedbackStable();
        }
        if (m_streamObject->IsFeedbackStable())
        {
            feedbackSum += feedbackValue;
            ++validFeedback;
        }
    }

    // The sum has to cover the whole transfer, so let the received packets stand in for the missing ones.
    if ((validFeedback != 0) && (validFeedback < m_urb->UrbIsochronousTransfer.NumberOfPackets))
    {
        feedbackSum = static_cast<ULONG>((static_cast<ULONGLONG>(feedbackSum) * m_urb->UrbIsochronousTransfer.NumberOfPackets) / validFeedback);
    }
    return feedbackSum;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::UpdatePositionsIn(ULONG transferredSamplesInThisIrp)
{
    ASSERT(m_direction == IsoDirection::In);
    ASSERT(m_urb != nullptr);

    for (ULONG i = 0; i < m_urb->UrbIsochronousTransfer.NumberOfPackets; ++i)
    {
        m_streamObject->UpdatePositionsIn(m_urb->UrbIsochronousTransfer.IsoPacket[i].Length);
    }
    m_streamObject->Ka6CountInput(transferredSamplesInThisIrp);
    m_feedbackSamples = transferredSamplesInThisIrp;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::CompensateNonFeedbackOutput(
    ULONG transferredSamplesInThisIrp
)
{
    if (m_presendSamples != 0)
    {
        const LONG difference = static_cast<LONG>(transferredSamplesInThisIrp) - static_cast<LONG>(m_presendSamples);
        const LONG most = static_cast<LONG>(m_numIsoPackets);
        if ((difference >= -most) && (difference <= most)) // more than that is a transfer that was partly empty while the stream started
        {
            m_streamObject->AddCompensateSamples(difference);
        }
        m_presendSamples = 0;
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::SetPresendSamples(
    ULONG presendSamples
)
{
    m_presendSamples = presendSamples;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void TransferObject::SetFeedbackSamples(
    ULONG feedbackSamples
)
{
    m_feedbackSamples = feedbackSamples;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG TransferObject::GetFeedbackSamples()
{
    return m_feedbackSamples;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
IsoDirection
TransferObject::GetDirection()
{
    return m_direction;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
LONG TransferObject::GetIndex()
{
    return m_index;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG
TransferObject::GetNumPackets(
)
{
    WdfSpinLockAcquire(m_spinLock);
    ULONG NumPackets = m_numIsoPackets;
    WdfSpinLockRelease(m_spinLock);

    return NumPackets;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG
TransferObject::GetTransferredBytesInThisIrp()
{
    WdfSpinLockAcquire(m_spinLock);
    ULONG transferredBytesInThisIrp = m_transferredBytesInThisIrp;
    WdfSpinLockRelease(m_spinLock);

    return transferredBytesInThisIrp;
}

_Use_decl_annotations_
PAGED_CODE_SEG
PUCHAR
TransferObject::GetRecordedIsoPacketBuffer(
    ULONG isoPacket
)
{
    PAGED_CODE();

    ASSERT(isoPacket < ARRAYSIZE(m_isoPacketBuffer));

    if (isoPacket >= ARRAYSIZE(m_isoPacketBuffer))
    {
        return nullptr;
    }

    return m_isoPacketBuffer[isoPacket];
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
TransferObject::GetRecordedIsoPacketLength(
    ULONG isoPacket
)
{
    PAGED_CODE();

    ASSERT(isoPacket < ARRAYSIZE(m_isoPacketLength));

    if (isoPacket >= ARRAYSIZE(m_isoPacketLength))
    {
        return 0;
    }

    return m_isoPacketLength[isoPacket];
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
TransferObject::GetTotalProcessedBytesSoFar(
    ULONG isoPacket
)
{
    PAGED_CODE();

    ASSERT(isoPacket < ARRAYSIZE(m_totalProcessedBytesSoFar));

    if (isoPacket >= ARRAYSIZE(m_totalProcessedBytesSoFar))
    {
        return 0;
    }

    return m_totalProcessedBytesSoFar[isoPacket];
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG
TransferObject::GetNumberOfPacketsInThisIrp()
{
    ASSERT(m_urb != nullptr);

    return m_urb->UrbIsochronousTransfer.NumberOfPackets;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG TransferObject::GetStartFrameInThisIrp()
{
    ASSERT(m_urb != nullptr);

    return m_urb->UrbIsochronousTransfer.StartFrame;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONGLONG
TransferObject::CalculateEstimatedQPCPosition(
    ULONG bytesCopiedUpToBoundary
)
{
    WdfSpinLockAcquire(m_spinLock);
    ULONG     transferredBytesInThisIrp = m_transferredBytesInThisIrp;
    ULONGLONG qpcPosition = Ka6GetStartQpc();
    ULONGLONG periodQPCPosition = m_periodQPCPosition;
    ULONGLONG estimatedQPCPosition = qpcPosition;

    if (transferredBytesInThisIrp != 0)
    {
        estimatedQPCPosition += ((periodQPCPosition * bytesCopiedUpToBoundary) / transferredBytesInThisIrp);
    }
    WdfSpinLockRelease(m_spinLock);

    if (transferredBytesInThisIrp == 0)
    {
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_DEVICE, "Skipping QPC position estimation: transferred byte count is zero");
    }

    return estimatedQPCPosition;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
VOID TransferObject::EvtWorkItemFunction(
    WDFWORKITEM workItem
)
{
    PWORK_ITEM_CONTEXT workItemContext = GetWorkItemContext(workItem);
    ASSERT(workItemContext != nullptr);

    WdfSpinLockAcquire(workItemContext->SpinLock);
    LONG                     counter = workItemContext->Counter;
    TransferObject *         transferObject = workItemContext->TransferObject;
    StreamObject *           streamObject = workItemContext->StreamObject;
    AudioIsochronousEngine * audioIsochronousEngine = workItemContext->AudioIsochronousEngine;

    workItemContext->TransferObject = nullptr;
    workItemContext->StreamObject = nullptr;
    workItemContext->AudioIsochronousEngine = nullptr;
    workItemContext->Counter = 0;
    WdfSpinLockRelease(workItemContext->SpinLock);

    for (LONG i = 0; i < counter; i++)
    {
        if (transferObject != nullptr)
        {
            transferObject->Release();
        }

        if (streamObject != nullptr)
        {
            streamObject->Release();
        }

        if (audioIsochronousEngine != nullptr)
        {
            audioIsochronousEngine->Release();
        }
    }

    if (streamObject != nullptr)
    {
        for (LONG i = 0; i < counter; i++)
        {
            streamObject->DecrementPendingRequests();
        }
    }
    else
    {
        ASSERT(counter == 0);
    }
}
