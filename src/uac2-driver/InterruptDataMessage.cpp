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

    InterruptDataMessage.cpp

Abstract:

   Implements the process to respond to the interrupt data message.

Environment:

    Kernel-mode Driver Framework

--*/

#include "Driver.h"
#include "Device.h"
#include "InterruptDataMessage.h"
#include "DeviceControl.h"
#include "Public.h"
#include "Common.h"
#include "USBAudio.h"
#include "USBAudioConfiguration.h"
#include "ErrorStatistics.h"
#include "WorkerThread.h"
#include "AudioIsochronousEngine.h"
#include "Ka6.h"

#ifndef __INTELLISENSE__
#include "InterruptDataMessage.tmh"
#endif

//
//  Global variables
//

//
// Static variables

//
//  Local function prototypes
//
static __drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
void InterruptMessageWorkerThreadFunction(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ WorkerThread *  thisThread
);

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS USBAudioAcxDriverStartInterruptDataReception(
    PDEVICE_CONTEXT deviceContext
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! Entry");

    if (deviceContext->InterruptMessageProperty.IsValid && deviceContext->InterruptInterfaceAndPipe.Pipe != nullptr)
    {
        WDF_USB_CONTINUOUS_READER_CONFIG continuousReaderConfig;

        ASSERT(deviceContext->InterruptMessageWorkerThread == nullptr);
        deviceContext->InterruptMessageWorkerThread = WorkerThread::CreateWorkerThread(deviceContext);

        RETURN_NTSTATUS_IF_FAILED(deviceContext->InterruptMessageWorkerThread->CreateThread(InterruptMessageWorkerThreadFunction, LOW_REALTIME_PRIORITY));

        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! MaxPacketSize = %u", deviceContext->InterruptInterfaceAndPipe.PipeInfo.MaximumPacketSize);

        WDF_USB_CONTINUOUS_READER_CONFIG_INIT(&continuousReaderConfig, USBAudioAcxDriverEvtInterruptDataMessageCompletionRoutine, deviceContext, max(sizeof(NS_USBAudio0200::INTERRUPT_DATA_MESSAGE_FORMAT), deviceContext->InterruptInterfaceAndPipe.PipeInfo.MaximumPacketSize));

        RETURN_NTSTATUS_IF_FAILED(WdfUsbTargetPipeConfigContinuousReader(deviceContext->InterruptInterfaceAndPipe.Pipe, &continuousReaderConfig));

        RETURN_NTSTATUS_IF_FAILED(WdfIoTargetStart(WdfUsbTargetPipeGetIoTarget(deviceContext->InterruptInterfaceAndPipe.Pipe)));
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! Exit %!STATUS!", status);
    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS USBAudioAcxDriverStopInterruptDataReception(
    PDEVICE_CONTEXT deviceContext
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! Entry");

    if (deviceContext->InterruptMessageProperty.IsValid && deviceContext->InterruptInterfaceAndPipe.Pipe != nullptr)
    {
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "call WdfIoTargetStop");
        WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(deviceContext->InterruptInterfaceAndPipe.Pipe), WdfIoTargetCancelSentIo);
    }

    if (deviceContext->InterruptMessageWorkerThread != nullptr)
    {
        deviceContext->InterruptMessageWorkerThread->Terminate();
        delete deviceContext->InterruptMessageWorkerThread;
        deviceContext->InterruptMessageWorkerThread = nullptr;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! Exit %!STATUS!", status);
    return status;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
VOID USBAudioAcxDriverEvtInterruptDataMessageCompletionRoutine(
    WDFUSBPIPE /* pipe */,
    WDFMEMORY  buffer,
    size_t     numBytesTransferred,
    WDFCONTEXT context
)
{
    NTSTATUS status = STATUS_SUCCESS;
    // WDFDEVICE       device;
    PDEVICE_CONTEXT deviceContext = (PDEVICE_CONTEXT)context;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! Entry, %llu bytes transferred.", numBytesTransferred);

    if (sizeof(NS_USBAudio0200::INTERRUPT_DATA_MESSAGE_FORMAT) <= numBytesTransferred)
    {
        NS_USBAudio0200::PINTERRUPT_DATA_MESSAGE_FORMAT message = (NS_USBAudio0200::PINTERRUPT_DATA_MESSAGE_FORMAT)WdfMemoryGetBuffer(buffer, nullptr);

        if (Ka6IsClockMessage(message->bInfo, message->bAttribute, message->wValue, message->wIndex))
        {
            Ka6RequestClockCheck(deviceContext, KA6_CLOCK_CHECK_REPORTED);
        }
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! Exit %!STATUS!", status);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void InterruptMessageWorkerThreadFunction(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ WorkerThread * /* thisThread */
)
{
    PAGED_CODE();
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! Entry");

    for (;;)
    {
        NTSTATUS wakeupReason = STATUS_SUCCESS;

        wakeupReason = deviceContext->InterruptMessageWorkerThread->Wait();

        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "InterruptMessageWorkerThreadFunction() WakeUp reason = %d", static_cast<int>(wakeupReason));

        // If the wakeup result is an error, exit.
        if (!NT_SUCCESS(wakeupReason) || (wakeupReason == STATUS_WAIT_0))
        {
            break;
        }

        Ka6ProcessClockCheck(deviceContext);
    }
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "%!FUNC! Exit");
}
