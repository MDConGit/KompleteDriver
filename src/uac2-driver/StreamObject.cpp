// Copyright (c) Yamaha Corporation.
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    StreamObject.cpp

Abstract:

    Implement a class to manage USB streaming.

Environment:

    Kernel-mode Driver Framework

--*/

#include "Driver.h"
#include "Device.h"
#include "Public.h"
#include "Common.h"
#include "USBAudio.h"
#include "USBAudioConfiguration.h"
#include "StreamObject.h"
#include "StreamEngine.h"
#include "ErrorStatistics.h"
#include "TransferObject.h"
#include "RtPacketObject.h"
#include "AsioBufferObject.h"
#include "AudioIsochronousEngine.h"

#include "Ka6.h"

#ifndef __INTELLISENSE__
#include "StreamObject.tmh"
#endif

_Use_decl_annotations_
PAGED_CODE_SEG
StreamObject * StreamObject::Create(
    PDEVICE_CONTEXT          deviceContext,
    AudioIsochronousEngine * audioIsochronousEngine,
    const StreamStatuses     ioStable,
    const StreamStatuses     ioStreaming,
    const StreamStatuses     ioSteady,
    const ULONG              maxIrpNumber
)
{
    PAGED_CODE();

    StreamObject * streamObject = new (POOL_FLAG_NON_PAGED, DRIVER_TAG) StreamObject(deviceContext, audioIsochronousEngine, ioStable, ioStreaming, ioSteady, maxIrpNumber);

    if ((streamObject != nullptr) && ((streamObject->m_positionSpinLock == nullptr) || (streamObject->m_packetSpinLock == nullptr)))
    {
        delete streamObject;
        streamObject = nullptr;
    }

    return streamObject;
}

_Use_decl_annotations_
PAGED_CODE_SEG
StreamObject::StreamObject(
    PDEVICE_CONTEXT          deviceContext,
    AudioIsochronousEngine * audioIsochronousEngine,
    const StreamStatuses     ioStable,
    const StreamStatuses     ioStreaming,
    const StreamStatuses     ioSteady,
    const ULONG              maxIrpNumber
)
    : m_deviceContext(deviceContext), m_audioIsochronousEngine(audioIsochronousEngine), c_ioStable(ioStable), c_ioStreaming(ioStreaming), c_ioSteady(ioSteady), c_maxIrpNumber(maxIrpNumber)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS              status;

    PAGED_CODE();

    AddRef();

    KeInitializeEvent(&m_noPendingRequestEvent, NotificationEvent, FALSE);

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = deviceContext->Device;
    status = WdfSpinLockCreate(&attributes, &m_positionSpinLock);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfSpinLockCreate failed %!STATUS!", status);
        m_positionSpinLock = nullptr;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = deviceContext->Device;
    status = WdfSpinLockCreate(&attributes, &m_packetSpinLock);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfSpinLockCreate failed %!STATUS!", status);
        m_packetSpinLock = nullptr;
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
StreamObject::~StreamObject()
{
    PAGED_CODE();

    //
    // In cases where WaitForPendingRequests() is never called, m_pendingRequests will have a value of 1; therefore, this state is determined using m_pendingRequestsRundown.
    //
    ASSERT(InterlockedCompareExchange(&m_pendingRequests, 0, 0) == ((m_pendingRequestsRundown == TRUE) ? 0 : 1));

    TerminateMixingEngineThread();

    for (ULONG index = 0; index < UAC_MAX_IRP_NUMBER; index++)
    {
        if (m_inputTransferObject[index] != nullptr)
        {
            m_inputTransferObject[index]->Release();
            m_inputTransferObject[index] = nullptr;
        }
        if (m_outputTransferObject[index] != nullptr)
        {
            m_outputTransferObject[index]->Release();
            m_outputTransferObject[index] = nullptr;
        }

        if (m_transferObjectFeedback[index] != nullptr)
        {
            m_transferObjectFeedback[index]->Release();
            m_transferObjectFeedback[index] = nullptr;
        }
    }

    if (m_packetSpinLock != nullptr)
    {
        WdfObjectDelete(m_packetSpinLock);
        m_packetSpinLock = nullptr;
    }

    if (m_positionSpinLock != nullptr)
    {
        WdfObjectDelete(m_positionSpinLock);
        m_positionSpinLock = nullptr;
    }
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
LONG StreamObject::AddRef()
{
    return InterlockedIncrement(&m_referenceCounter);
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
LONG StreamObject::Release()
{
    LONG counter = InterlockedDecrement(&m_referenceCounter);
    if (counter == 0)
    {
        delete this;
    }
    return counter;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::IncrementPendingRequests()
{
    LONG pendingRequests = InterlockedIncrement(&m_pendingRequests);
    ASSERT(pendingRequests > 1);
    UNREFERENCED_PARAMETER(pendingRequests);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::DecrementPendingRequests()
{
    LONG pendingRequests = InterlockedDecrement(&m_pendingRequests);
    ASSERT(pendingRequests >= 0);

    if (pendingRequests == 0)
    {
        KeSetEvent(&m_noPendingRequestEvent, IO_NO_INCREMENT, FALSE);
    }
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS StreamObject::WaitForPendingRequests()
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    //
    // While the following document specifies a timeout of 5 minutes, we will set it to 5 seconds—a more realistic duration for an audio driver.
    // https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/canceling-irps
    //
    LARGE_INTEGER timeout;
    timeout.QuadPart = -5000LL * 10000LL; // 5 seconds

    const LONG alreadyRundown = InterlockedCompareExchange(&m_pendingRequestsRundown, TRUE, FALSE);
    ASSERT(alreadyRundown == FALSE);
    if (alreadyRundown == FALSE)
    {
        DecrementPendingRequests();
    }
    if (KeWaitForSingleObject(&m_noPendingRequestEvent, Executive, KernelMode, FALSE, &timeout) == STATUS_TIMEOUT)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! timeout occurred during the wait operation, pending requests %ld", InterlockedCompareExchange(&m_pendingRequests, 0, 0));
        status = STATUS_IO_TIMEOUT;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::ResetNextMeasureFrames(
    LONG inputMeasureFrames,
    LONG outputMeasureFrames
)
{
    PAGED_CODE();

    m_inputProcessedFrames = 0;
    m_inputBytesLastOneSec = 0;
    m_outputProcessedFrames = 0;
    m_outputBytesLastOneSec = 0;

    m_inputNextMeasureFrames = inputMeasureFrames;
    m_outputNextMeasureFrames = outputMeasureFrames;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::SetStartIsoFrame(
    ULONG currentFrame,
    LONG  outputFrameDelay
)
{
    WdfSpinLockAcquire(m_positionSpinLock);
    m_inputNextIsoFrame = m_outputNextIsoFrame = m_feedbackNextIsoFrame = currentFrame;

    if (outputFrameDelay >= 0)
    {
        m_outputNextIsoFrame += outputFrameDelay;
    }
    else
    {
        m_inputNextIsoFrame += (ULONG)(0 - outputFrameDelay);
    }

    WdfSpinLockRelease(m_positionSpinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::SetIsoFrameDelay(
    ULONG firstPacketLatency
)
{
    WdfSpinLockAcquire(m_positionSpinLock);
    m_inputIsoFrameDelay =
        m_outputIsoFrameDelay =
            m_feedbackIsoFrameDelay = firstPacketLatency;

    WdfSpinLockRelease(m_positionSpinLock);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::SetTransferObject(
    LONG             index,
    IsoDirection     direction,
    TransferObject * transferObject
)
{
    class TransferObject ** transferObjectArray = nullptr;

    PAGED_CODE();

    ASSERT((ULONG)index < c_maxIrpNumber);

    switch (direction)
    {
    case IsoDirection::In:
        transferObjectArray = &(m_inputTransferObject[index]);
        break;
    case IsoDirection::Out:
        transferObjectArray = &(m_outputTransferObject[index]);
        break;
    case IsoDirection::Feedback:
        transferObjectArray = &(m_transferObjectFeedback[index]);
        break;
    default:
        ASSERT((direction == IsoDirection::In) || (direction == IsoDirection::Out) || (direction == IsoDirection::Feedback));
        break;
    }

    if (transferObject != nullptr)
    {
        ASSERT(transferObjectArray != nullptr);
        if (transferObjectArray != nullptr)
        {
            *transferObjectArray = transferObject;
        }
    }
    else
    {
        ASSERT(transferObjectArray != nullptr);
        if (transferObjectArray != nullptr)
        {
            *transferObjectArray = nullptr;
        }
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::Ka6MarkReadInput(LONGLONG inCompletedPacket, ULONG packetsPerIrp, bool lastPacketPartlyRead)
{
    PAGED_CODE();

    const LONGLONG completed = inCompletedPacket / packetsPerIrp;
    const LONGLONG read = (m_inputProcessedPacket - (lastPacketPartlyRead ? 1 : 0)) / packetsPerIrp;

    // Once the next transfer has finished too, this one is certainly queued again.
    for (; (m_ka6NextToMark < read) && (m_ka6NextToMark + 2 <= completed); ++m_ka6NextToMark)
    {
        Ka6MarkIfIdle(m_ka6NextToMark, packetsPerIrp);
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::Ka6MarkIfIdle(LONGLONG transferNumber, ULONG packetsPerIrp)
{
    TransferObject * transferObject = m_inputTransferObject[transferNumber % c_maxIrpNumber];
    KIRQL            irql;

    if (transferObject == nullptr)
    {
        return;
    }

    // No other thread may run between the check and the marks.
    KeRaiseIrql(DISPATCH_LEVEL, &irql);

    LONGLONG inCompletedPacket = 0;
    LONGLONG outCompletedPacket = 0;
    GetCompletedPacket(inCompletedPacket, outCompletedPacket);

    // The completion itself may be reported late, so count the time since the last one as well.
    const LONGLONG transferUs = 125LL * packetsPerIrp;
    const LONGLONG sinceUs = static_cast<LONGLONG>(USBAudioAcxDriverStreamGetCurrentTimeUs(m_deviceContext, nullptr)) - static_cast<LONGLONG>(m_inputIsoRequestCompletionTime.LastTimeUs);
    const LONGLONG finished = inCompletedPacket / packetsPerIrp + max(sinceUs, 0LL) / transferUs;

    // Leave it alone if it is about to run. Without marks its audio is read when it finishes.
    if (transferNumber + static_cast<LONGLONG>(c_maxIrpNumber) >= finished + 2)
    {
        transferObject->Ka6MarkBuffer();
    }
    KeLowerIrql(irql);
}

_Use_decl_annotations_
PAGED_CODE_SEG
TransferObject *
StreamObject::GetTransferObject(
    LONG         index,
    IsoDirection direction
)
{
    TransferObject * transferObject = nullptr;

    PAGED_CODE();

    ASSERT((ULONG)index < c_maxIrpNumber);

    switch (direction)
    {
    case IsoDirection::In:
        transferObject = m_inputTransferObject[index];
        break;
    case IsoDirection::Out:
        transferObject = m_outputTransferObject[index];
        break;
    case IsoDirection::Feedback:
        transferObject = m_transferObjectFeedback[index];
        break;
    default:
        ASSERT((direction == IsoDirection::In) || (direction == IsoDirection::Out) || (direction == IsoDirection::Feedback));
        break;
    }

    return transferObject;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG
StreamObject::GetStartFrame(
    IsoDirection direction,
    ULONG        numPackets
)
{
    ULONG startFrame = 0;

    WdfSpinLockAcquire(m_positionSpinLock);

    switch (direction)
    {
    case IsoDirection::In: {
        startFrame = m_inputNextIsoFrame + m_inputIsoFrameDelay;
        m_inputNextIsoFrame = startFrame + ((numPackets << (m_audioIsochronousEngine->GetInputInterfaceAndPipe().PipeInfo.Interval - 1)) / m_deviceContext->FramesPerMs);
        m_inputIsoFrameDelay = 0;
    }
    break;
    case IsoDirection::Out: {
        startFrame = m_outputNextIsoFrame + m_outputIsoFrameDelay;
        m_outputNextIsoFrame = startFrame + ((numPackets << (m_audioIsochronousEngine->GetOutputInterfaceAndPipe().PipeInfo.Interval - 1)) / m_deviceContext->FramesPerMs);
        m_outputIsoFrameDelay = 0;
    }
    break;
    case IsoDirection::Feedback: {
        startFrame = m_feedbackNextIsoFrame + m_feedbackIsoFrameDelay;
        m_feedbackNextIsoFrame = startFrame + ((numPackets << (m_audioIsochronousEngine->GetAudioStreamPropertySet().FeedbackProperty.FeedbackInterval - 1)) / m_deviceContext->FramesPerMs);
        m_feedbackIsoFrameDelay = 0;
    }
    break;
    default:
        ASSERT((direction == IsoDirection::In) || (direction == IsoDirection::Out));
        break;
    }

    WdfSpinLockRelease(m_positionSpinLock);

    return startFrame;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
StreamObject::CancelRequestAll()
{
    NTSTATUS status = STATUS_SUCCESS;
    PAGED_CODE();

    for (ULONG index = 0; index < UAC_MAX_IRP_NUMBER; index++)
    {
        if (m_inputTransferObject[index] != nullptr)
        {
            m_inputTransferObject[index]->CancelRequest();
        }
        if (m_outputTransferObject[index] != nullptr)
        {
            m_outputTransferObject[index]->CancelRequest();
        }
        if (m_transferObjectFeedback[index] != nullptr)
        {
            m_transferObjectFeedback[index]->CancelRequest();
        }
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit %!STATUS!", status);
    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::ResetIsoRequestCompletionTime()
{
    PAGED_CODE();

    m_inputIsoRequestCompletionTime.LastTimeUs = 0ULL;
    m_inputIsoRequestCompletionTime.LastPeriodUs = 0ULL;
    m_outputIsoRequestCompletionTime.LastTimeUs = 0ULL;
    m_outputIsoRequestCompletionTime.LastPeriodUs = 0ULL;
    m_feedbackIsoRequestCompletionTime.LastTimeUs = 0ULL;
    m_feedbackIsoRequestCompletionTime.LastPeriodUs = 0ULL;
}

// The first time a Complete Request is made, 0 is returned as the interval time.
_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::CompleteRequest(
    const IsoDirection direction,
    const ULONGLONG    currentTimeUs,
    const ULONGLONG    qpcPosition,
    ULONGLONG &        periodUs,
    ULONGLONG &        periodQPCPosition
)
{
    ISO_REQUEST_COMPLETION_TIME & isoRequestCompletionTime = (direction == IsoDirection::In) ? m_inputIsoRequestCompletionTime : (direction == IsoDirection::Out) ? m_outputIsoRequestCompletionTime
                                                                                                                                                                  : m_feedbackIsoRequestCompletionTime;
    ULONGLONG                     lastTimeUs = isoRequestCompletionTime.LastTimeUs;
    ULONGLONG                     timeDiffUs = (LONGLONG)currentTimeUs - lastTimeUs;
    ULONG                         thresholdUs = CalculateDropoutThresholdTime();

    if ((lastTimeUs != 0) && (timeDiffUs > thresholdUs))
    {
        InterlockedExchange(&m_overloadDetected, TRUE);
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "process transfer %s: dropout detected. Elapsed time after previous DPC: %llu us, threshold %uus.", GetDirectionString(direction), timeDiffUs, thresholdUs);
        m_deviceContext->ErrorStatistics->LogErrorOccurrence(ErrorStatus::DropoutDetectedElapsedTime, (ULONG)(timeDiffUs - thresholdUs));
    }

    if (isoRequestCompletionTime.LastTimeUs == 0ULL)
    {
        isoRequestCompletionTime.LastPeriodUs = 0ULL;
        isoRequestCompletionTime.LastPeriodQPCPosition = 0ULL;
    }
    else
    {
        isoRequestCompletionTime.LastPeriodUs = currentTimeUs - isoRequestCompletionTime.LastTimeUs;
        isoRequestCompletionTime.LastPeriodQPCPosition = qpcPosition - isoRequestCompletionTime.LastQPCPosition;
    }

    isoRequestCompletionTime.LastTimeUs = currentTimeUs;
    isoRequestCompletionTime.LastQPCPosition = qpcPosition;

    periodUs = isoRequestCompletionTime.LastPeriodUs;
    periodQPCPosition = isoRequestCompletionTime.LastPeriodQPCPosition;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
bool StreamObject::CalculateSampleRate(
    const bool       input,
    const ULONG      bytesPerBlock,
    const ULONG      packetsPerSec,
    const ULONG      length,
    volatile ULONG & measuredSampleRate
)
{
    volatile LONG * processedFrames = 0;
    volatile LONG * bytesLastOneSec = nullptr;
    LONG *          nextMeasureFrames = nullptr;
    bool            updated = false;

    if (input)
    {
        processedFrames = &m_inputProcessedFrames;
        bytesLastOneSec = &m_inputBytesLastOneSec;
        nextMeasureFrames = &m_inputNextMeasureFrames;
    }
    else
    {
        processedFrames = &m_outputProcessedFrames;
        bytesLastOneSec = &m_outputBytesLastOneSec;
        nextMeasureFrames = &m_outputNextMeasureFrames;
    }

    InterlockedIncrement(processedFrames);
    InterlockedExchangeAdd(bytesLastOneSec, (LONG)length);

    ASSERT(bytesPerBlock != 0);
    if (*processedFrames >= *nextMeasureFrames)
    {
        updated = true;
        InterlockedExchangeAdd(nextMeasureFrames, packetsPerSec);
        LONG bytesOneSec = InterlockedExchange(bytesLastOneSec, 0);
        measuredSampleRate = bytesOneSec / bytesPerBlock;
        if (input && (++m_ka6RateSeconds > 2)) // the stream is still settling in the first ones
        {
            m_deviceContext->Ka6DriverRate = m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate;
            m_deviceContext->Ka6DeviceRate = measuredSampleRate;
            m_deviceContext->Ka6DeviceRateMin = (m_deviceContext->Ka6DeviceRateMin == 0) ? measuredSampleRate : min(m_deviceContext->Ka6DeviceRateMin, measuredSampleRate);
            m_deviceContext->Ka6DeviceRateMax = max(m_deviceContext->Ka6DeviceRateMax, measuredSampleRate);
        }
    }
    return updated;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG
StreamObject::CalculateTransferSizeAndSetURB(
    const LONG  index,
    PURB        urb,
    const ULONG numPackets,
    LONG *      asyncPacketsCount,
    LONG *      syncPacketsCount
)
{
    ULONG    transferSamples = 0;
    ULONG    transferSize = 0;
    LONGLONG requiredSamples = 0;

    // Use only the contents of the previous IRP
    ULONG irpIndex = (index == 0) ? m_audioIsochronousEngine->GetAudioStreamPropertySet().InternalParameters.MaxIrpNumber - 1 : index - 1;

    requiredSamples = 0;

    if (m_transferObjectFeedback[irpIndex] != nullptr)
    {
        requiredSamples = m_transferObjectFeedback[irpIndex]->GetFeedbackSamples();
        if (requiredSamples != 0)
        {
            m_transferObjectFeedback[irpIndex]->SetFeedbackSamples(0);
        }
    }
    else if (m_inputTransferObject[irpIndex] != nullptr)
    {
        requiredSamples = m_inputTransferObject[irpIndex]->GetFeedbackSamples();
        if (requiredSamples != 0)
        {
            m_inputTransferObject[irpIndex]->SetFeedbackSamples(0);
        }
        // While the stream starts, a transfer can be partly empty. The output must not copy that.
        const LONGLONG nominal = static_cast<LONGLONG>(m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate) * m_audioIsochronousEngine->GetAudioStreamPropertySet().ClassicFramesPerIrp / 1000;
        if ((requiredSamples < nominal - static_cast<LONG>(numPackets)) || (requiredSamples > nominal + static_cast<LONG>(numPackets)))
        {
            requiredSamples = 0;
        }
    }

    if (((m_streamStatus & toInt(c_ioStable)) != (ULONG)toInt(c_ioStable) && !m_feedbackStable) || (requiredSamples < numPackets))
    {
        transferSamples = 0;

        LONG  remainder = m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate % m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.PacketsPerSec;
        ULONG rounded = m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.SamplesPerPacket * m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.PacketsPerSec;
        if (((m_streamStatus & toInt(c_ioStable)) == (ULONG)toInt(c_ioStable)) && (m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.MeasuredSampleRate != 0))
        {
            remainder = ((LONG)m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.MeasuredSampleRate - (LONG)rounded) % (LONG)m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.PacketsPerSec;
        }
        for (ULONG i = 0; i < numPackets; ++i)
        {
            ULONG samples = m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.SamplesPerPacket;
            m_outputRemainder += remainder;
            if (m_outputRemainder - (LONG)m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.PacketsPerSec >= 0)
            {
                ++samples;
                m_outputRemainder -= m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.PacketsPerSec;
                if (m_compensateSamples < 0)
                {
                    ++m_compensateSamples;
                    --samples;
                }
            }
            else if (m_outputRemainder + (LONG)m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.PacketsPerSec <= 0)
            {
                --samples;
                m_outputRemainder += m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.PacketsPerSec;
            }
            else
            {
                if (m_compensateSamples > 0)
                {
                    --m_compensateSamples;
                    ++samples;
                }
            }

            if (Ka6IsFastStart(m_deviceContext->Ka6SendInUse.FastOutput, m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate))
            {
                const ULONG fastSamples = Ka6FastStartSamples(m_ka6FirstPackets, m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate);
                if (fastSamples != 0)
                {
                    samples = fastSamples;
                    ++m_ka6FirstPackets;
                }
            }

            ULONG packetSize = samples * m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.BytesPerBlock;
            if (transferSize + packetSize > m_audioIsochronousEngine->GetOutputInterfaceAndPipe().MaximumTransferSize)
            {
                packetSize = 0;
            }
            urb->UrbIsochronousTransfer.IsoPacket[i].Offset = transferSize;
            urb->UrbIsochronousTransfer.IsoPacket[i].Length = packetSize;
            transferSize += packetSize;
            InterlockedIncrement(asyncPacketsCount);
        }
        if ((m_streamStatus & toInt(c_ioStable)) == (ULONG)toInt(c_ioStable) || m_feedbackStable)
        {
            // In cases where the OUT DPC comes back before the IN DPC,
            // the number of samples is calculated based on the theoretical value and sent.
            transferSamples = transferSize / m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.BytesPerBlock;

            if (m_feedbackStable && (m_transferObjectFeedback[index] != nullptr))
            {
                m_transferObjectFeedback[index]->SetPresendSamples(transferSamples);
            }
            else if ((m_streamStatus & toInt(c_ioStable)) == (ULONG)toInt(c_ioStable) && (m_inputTransferObject[index] != nullptr))
            {
                m_inputTransferObject[index]->SetPresendSamples(transferSamples);
            }

            m_outputSyncPosition += transferSize;
        }
    }
    else
    {
        ULONG remainSamples = static_cast<ULONG>(requiredSamples);
        if (m_compensateSamples != 0)
        {
            remainSamples = (ULONG)((LONG)remainSamples + m_compensateSamples);
            m_compensateSamples = 0;
        }

        ULONG limitSamplesPerPacket = min((m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.MaxSamplesPerPacket), (m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.SamplesPerPacket + 1));
        if (remainSamples > limitSamplesPerPacket * numPackets)
        {
            m_compensateSamples = remainSamples - (limitSamplesPerPacket * numPackets);
            // Packet size is limited so that packets larger than MaximumPacketSize are not sent.
            remainSamples = limitSamplesPerPacket * numPackets;
        }
        transferSamples = remainSamples;
        ULONG framesPerPacket = remainSamples / numPackets;
        ULONG remainder = remainSamples % numPackets;
        ULONG remainderSum = numPackets - 1;
        for (ULONG i = 0; i < numPackets; ++i)
        {
            ULONG samples = framesPerPacket;
            remainderSum += remainder;
            if (remainderSum >= numPackets)
            {
                ++samples;
                remainderSum -= numPackets;
            }

            ULONG packetSize = samples * m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.BytesPerBlock;
            if (transferSize + packetSize > m_audioIsochronousEngine->GetOutputInterfaceAndPipe().MaximumTransferSize)
            {
                packetSize = 0;
            }
            urb->UrbIsochronousTransfer.IsoPacket[i].Offset = transferSize;
            urb->UrbIsochronousTransfer.IsoPacket[i].Length = packetSize;
            transferSize += packetSize;
            InterlockedIncrement(syncPacketsCount);
        }
        m_outputSyncPosition += transferSize;
    }
    m_outputReadPosition += transferSize;
    Ka6CheckDrift(transferSize / m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.BytesPerBlock);

    return transferSize;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
StreamObject::CreateMixingEngineThread(
    KPRIORITY priority,
    LONG      wakeUpIntervalUs
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    ASSERT(m_deviceContext != nullptr);
    if (m_mixingEngineThread == nullptr)
    {
        m_mixingEngineThread = MixingEngineThread::CreateMixingEngineThread(m_deviceContext, this, 1000);
        IF_TRUE_ACTION_JUMP(m_mixingEngineThread == nullptr, status = STATUS_INSUFFICIENT_RESOURCES, CreateMixingEngineThread_Exit);

        status = m_mixingEngineThread->CreateThread(MixingEngineThreadFunction, priority, wakeUpIntervalUs, m_audioIsochronousEngine->GetAudioStreamPropertySet().ClassicFramesPerIrp);
    }

CreateMixingEngineThread_Exit:

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::TerminateMixingEngineThread()
{
    PAGED_CODE();

    if (m_mixingEngineThread != nullptr)
    {
        m_mixingEngineThread->Terminate();
        delete m_mixingEngineThread;
        m_mixingEngineThread = nullptr;
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::Ka6WakeWhenBothDone()
{
    // The thread only moves audio once the input and the output transfer of the same millisecond are finished, so the first of the two
    // would wake it for nothing. Call this after the index of the finished transfer is stored, or the thread can miss it.
    bool isProcessIo = false;
    (void)GetStreamStatuses(isProcessIo);
    if (isProcessIo && (m_mixingEngineThread != nullptr))
    {
        m_mixingEngineThread->WakeUp();
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS StreamObject::Wait()
{
    NTSTATUS status = STATUS_UNSUCCESSFUL;

    PAGED_CODE();

    if (m_mixingEngineThread != nullptr)
    {
        status = m_mixingEngineThread->Wait();
    }
    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
StreamStatuses StreamObject::GetStreamStatuses(bool & isProcessIo)
{
    StreamStatuses status;

    WdfSpinLockAcquire(m_positionSpinLock);

    status = static_cast<StreamStatuses>(m_streamStatus);
    isProcessIo = m_inputLastProcessedIrpIndex == m_outputLastProcessedIrpIndex;

    WdfSpinLockRelease(m_positionSpinLock);

    return status;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
StreamStatuses StreamObject::GetStreamStatuses()
{
    StreamStatuses status;

    WdfSpinLockAcquire(m_positionSpinLock);

    status = static_cast<StreamStatuses>(m_streamStatus);

    WdfSpinLockRelease(m_positionSpinLock);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::IncrementWakeUpCount()
{
    PAGED_CODE();

    m_threadWakeUpCount++;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::IsFirstWakeUp()
{
    PAGED_CODE();

    return (m_threadWakeUpCount <= 1);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::ResetAsioPositions()
{
    PAGED_CODE();

    m_asioReadyPosition = 0LL;
    m_outputAsioBufferedPosition = 0LL;
    m_inputAsioBufferedPosition = 0LL;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::SaveStartPCUs()
{
    ULONGLONG currentTimePC = 0ULL;

    PAGED_CODE();

    m_startPCUs = USBAudioAcxDriverStreamGetCurrentTimeUs(m_deviceContext, &currentTimePC);
    m_elapsedPCUs = 0ULL;
    m_wakeUpDiffPCUs = 0ULL;
    m_lastWakePCUs = 0ULL;
    m_syncElapsedTimeUs = 0;
    m_asioElapsedTimeUs = 0;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::SaveWakeUpTimePCUs(ULONGLONG currentTimePCUs)
{
    PAGED_CODE();

    m_elapsedPCUs = currentTimePCUs - m_startPCUs;
    m_wakeUpDiffPCUs = currentTimePCUs - m_lastWakePCUs;
    m_lastWakePCUs = currentTimePCUs;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONGLONG
StreamObject::GetWakeUpDiffPCUs()
{
    PAGED_CODE();

    return m_wakeUpDiffPCUs;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
StreamObject::EstimateUSBBusTime(
    ULONG usbBusTimeCurrent,
    ULONG wakeupDiffPCUs
)
{
    ULONG usbBusTimeDiff = 0;

    PAGED_CODE();

    if (IsFirstWakeUp())
    {
        // First loop
        usbBusTimeDiff = 0;
        m_usbBusTimeEstimated = 0;
        m_usbBusTimePrev = usbBusTimeCurrent;
    }
    else if (m_usbBusTimeEstimated != 0)
    {
        // If an estimated value was used last time, measure the difference between the estimated value and the current value.
        if ((usbBusTimeCurrent < m_usbBusTimeEstimated) || ((usbBusTimeCurrent - m_usbBusTimeEstimated) > m_audioIsochronousEngine->GetAudioStreamPropertySet().ClassicFramesPerIrp))
        {
            // If the guessed value is wrong, erase it as a fixed value.
            usbBusTimeDiff = 0;
        }
        else
        {
            usbBusTimeDiff = usbBusTimeCurrent - m_usbBusTimeEstimated;
        }
        m_usbBusTimePrev = usbBusTimeCurrent;
        m_usbBusTimeEstimated = 0;
    }
    else if ((usbBusTimeCurrent < m_usbBusTimePrev) || ((usbBusTimeCurrent - m_usbBusTimePrev) > m_audioIsochronousEngine->GetAudioStreamPropertySet().ClassicFramesPerIrp))
    {
        // When an abnormal value is detected in BusTime,the elapsed time is estimated from Performance Counter.
        usbBusTimeDiff = (wakeupDiffPCUs + 500) / 1000;
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "USB bus time error, current %x prev %x, assuming Tdiff %u", usbBusTimeCurrent, m_usbBusTimePrev, usbBusTimeDiff);
        m_deviceContext->ErrorStatistics->LogErrorOccurrence(ErrorStatus::IllegalBusTime, 0);
        m_usbBusTimeEstimated = m_usbBusTimePrev + usbBusTimeDiff;
    }
    else
    {
        usbBusTimeDiff = usbBusTimeCurrent - m_usbBusTimePrev;
        m_usbBusTimePrev = usbBusTimeCurrent;
    }

    return usbBusTimeDiff;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::UpdateElapsedTimeUs(ULONG wakeUpDiffPCUs)
{
    PAGED_CODE();

    m_syncElapsedTimeUs += wakeUpDiffPCUs;
    m_asioElapsedTimeUs += wakeUpDiffPCUs;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::IsOverrideIgnoreEstimation()
{
    bool overrideIgnoreEstimation = false;

    PAGED_CODE();

    ASSERT(m_mixingEngineThread != nullptr);

    // if(m_audioIsochronousEngine->GetAsioBufferObject() != nullptr && (m_mixingEngineThread->GetCurrentTimerResolution * 2) > (m_audioIsochronousEngine->GetAsioBufferObject().BufferPeriod * 10000000 / m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate)){
    // 	overrideIgnoreEstimation = true;
    // }

    return overrideIgnoreEstimation;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::GetCompletedPacket(
    LONGLONG & inCompletedPacket,
    LONGLONG & outCompletedPacket
)
{
    WdfSpinLockAcquire(m_packetSpinLock);
    inCompletedPacket = m_inputCompletedPacket;
    outCompletedPacket = m_outputCompletedPacket;
    WdfSpinLockRelease(m_packetSpinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::GetCompletedPacket(
    bool       isInput,
    LONGLONG & completedPacket
)
{
    WdfSpinLockAcquire(m_packetSpinLock);
    if (isInput)
    {
        completedPacket = m_inputCompletedPacket;
    }
    else
    {
        completedPacket = m_outputCompletedPacket;
    }
    WdfSpinLockRelease(m_packetSpinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::UpdateCompletedPacket(
    bool  isInput,
    ULONG index,
    ULONG numberOfPackets
)
{
    ULONG currentPacketNumber = 0;

    WdfSpinLockAcquire(m_packetSpinLock);
    if (isInput)
    {
        currentPacketNumber = (ULONG)((m_inputCompletedPacket / numberOfPackets) % m_audioIsochronousEngine->GetAudioStreamPropertySet().InternalParameters.MaxIrpNumber);
        m_inputCompletedPacket += numberOfPackets;
    }
    else
    {
        currentPacketNumber = (ULONG)((m_outputCompletedPacket / numberOfPackets) % m_audioIsochronousEngine->GetAudioStreamPropertySet().InternalParameters.MaxIrpNumber);
        m_outputCompletedPacket += numberOfPackets;
    }
    WdfSpinLockRelease(m_packetSpinLock);

    if (currentPacketNumber != index)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "IN current packet number %u does not match transfer index %u", currentPacketNumber, index);
        InterlockedIncrement(&m_requirePortReset);
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::DeterminePacket(
    const LONGLONG inCompletedPacket,
    const ULONG    usbBusTimeDiff,
    const ULONG    packetsPerIrp,
    const ULONG    packetsPerMs
)
{
    PAGED_CODE();

    if (IsOverrideIgnoreEstimation())
    {
        // Ignore callback time calculations entirely and process all INs as soon as they are recognized
        m_inputSyncPacket = m_inputEstimatedPacket = inCompletedPacket;
    }
    else if (m_inputSyncPacket == inCompletedPacket)
    {
        // If the number of INs completed has not changed since the previous loop,
        // predict the position of the packet to be currently processed according to the USB bus time elapsed since the previous loop.
        LONG packetRoom = (LONG)(m_inputSyncPacket - m_inputEstimatedPacket);
        if (packetRoom > 0)
        {
            ULONG packetsPerUsbBusTimeDiff = usbBusTimeDiff * packetsPerMs;
            if (packetRoom > (LONG)packetsPerUsbBusTimeDiff)
            {
                m_inputEstimatedPacket += packetsPerUsbBusTimeDiff;
            }
            else
            {
                m_inputEstimatedPacket += packetRoom;
            }
        }
    }
    else
    {
        // If an IN is found for the first time in this loop
        m_inputSyncPacket = inCompletedPacket;
        m_inputEstimatedPacket = m_inputSyncPacket - packetsPerIrp;
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::CreateCompletedInputPacketList(
    PBUFFER_PROPERTY inputBuffers,
    PBUFFER_PROPERTY inputRemainder,
    const ULONG      packetsPerIrp,
    const ULONG      numIrp
)
{
    bool  inProcessRemainder = false;
    ULONG evaluatedPacketsCount = 0;
    ULONG obtainedBuffersCount = 0;

    PAGED_CODE();

    // The caller stops at m_inputEstimatedPacket, so nothing after it is needed. One more for the remainder.
    const LONGLONG needed = max(m_inputEstimatedPacket - m_inputProcessedPacket, 0LL) + 1;
    const ULONG    count = static_cast<ULONG>(min(needed, static_cast<LONGLONG>(packetsPerIrp) * numIrp));

    // >>comment-001<<
    for (ULONG i = 0; i < count; ++i)
    {
        // Count packets that have completed isochronous IN processing and create a list

        // If inputRemainder->Buffer is not nullptr, it is assumed that there is valid remainder in inputRemainder and it is assigned to InBuffer[0].
        if ((inputRemainder->Buffer != nullptr) && (i == 0))
        {
            inputBuffers[i] = *inputRemainder;
            inProcessRemainder = true;
        }
        else
        {
            ULONG            irp = (ULONG)(((m_inputProcessedPacket + evaluatedPacketsCount) / packetsPerIrp) % numIrp);
            ULONG            packet = (ULONG)((m_inputProcessedPacket + evaluatedPacketsCount) % packetsPerIrp);
            TransferObject * transferObject = m_inputTransferObject[irp];
            if (transferObject != nullptr)
            {
                inputBuffers[i].Buffer = transferObject->GetRecordedIsoPacketBuffer(packet);
                inputBuffers[i].Length = transferObject->GetRecordedIsoPacketLength(packet);
                inputBuffers[i].TotalProcessedBytesSoFar = transferObject->GetTotalProcessedBytesSoFar(packet);
                inputBuffers[i].Offset = 0;
                inputBuffers[i].Irp = irp;
                inputBuffers[i].Packet = packet;
                inputBuffers[i].TransferObject = transferObject;
                if (inputBuffers[i].Length != 0)
                {
                    obtainedBuffersCount++;
                }
            }

            ++evaluatedPacketsCount;
        }
    }

    return inProcessRemainder;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::CreateCompletedOutputPacketList(
    PBUFFER_PROPERTY outputBuffers,
    PBUFFER_PROPERTY outputRemainder,
    const ULONG      outputBuffersCount,
    const ULONG      packetsPerIrp,
    const ULONG      numIrp
)
{
    bool outProcessRemainder = false;

    PAGED_CODE();

    if (outputBuffersCount < (packetsPerIrp * numIrp))
    {
        outputBuffers[outputBuffersCount] = *outputRemainder;

        if (outputBuffers[outputBuffersCount].Buffer != nullptr)
        {
            outProcessRemainder = true;
        }
        else
        {
            ULONG            irp = (ULONG)((m_outputProcessedPacket / packetsPerIrp) % numIrp);
            ULONG            packet = (ULONG)(m_outputProcessedPacket % packetsPerIrp);
            TransferObject * transferObject = m_outputTransferObject[irp];
            if (transferObject != nullptr)
            {
                outputBuffers[outputBuffersCount].Buffer = transferObject->GetRecordedIsoPacketBuffer(packet);
                outputBuffers[outputBuffersCount].Length = transferObject->GetRecordedIsoPacketLength(packet);
                outputBuffers[outputBuffersCount].TotalProcessedBytesSoFar = transferObject->GetTotalProcessedBytesSoFar(packet);
                outputBuffers[outputBuffersCount].Offset = 0;
                outputBuffers[outputBuffersCount].Irp = irp;
                outputBuffers[outputBuffersCount].Packet = packet;
                outputBuffers[outputBuffersCount].TransferObject = transferObject;
            }
        }
    }

    return outProcessRemainder;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::IsInputPacketAtEstimatedPosition(
    _In_ ULONG inOffsetFrame
)
{
    PAGED_CODE();

    return (m_inputProcessedPacket + inOffsetFrame) >= m_inputEstimatedPacket;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::IsOutputPacketOverlapWithEstimatePosition(
    _In_ const ULONG outLimit,
    _In_ const ULONG inputInterval,
    _In_ const ULONG outputInterval
)
{
    PAGED_CODE();

    if (inputInterval == outputInterval)
    {
        // Use Input m_inputEstimatedPacket
        return m_outputProcessedPacket >= (m_inputEstimatedPacket + outLimit);
    }
    else if (inputInterval > outputInterval)
    {
        return m_outputProcessedPacket >= ((m_inputEstimatedPacket << (inputInterval - outputInterval)) + outLimit);
    }
    else // (inputInterval < outputInterval)
    {
        return (m_outputProcessedPacket << (outputInterval - inputInterval)) >= (m_inputEstimatedPacket + (outLimit << (outputInterval - inputInterval)));
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::IncrementInputProcessedPacket(
)
{
    PAGED_CODE();

    m_inputProcessedPacket++;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::IncrementOutputProcessedPacket()
{
    PAGED_CODE();

    m_outputProcessedPacket++;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
bool StreamObject::CheckInputStability(
    ULONG index,
    ULONG numberOfPacketsInThisIrp,
    ULONG transferredBytesInThisIrp,
    ULONG invalidPacket
)
{
    ULONG transferredSamplesInThisIrp = transferredBytesInThisIrp / m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock;

    WdfSpinLockAcquire(m_positionSpinLock);
    m_inputLastProcessedIrpIndex = index;
    m_inputCompletedPosition += transferredSamplesInThisIrp;

    if (!(m_streamStatus & toInt(StreamStatuses::InputStable)))
    {
        if (invalidPacket == 0)
        {
            InterlockedOr(reinterpret_cast<volatile LONG *>(&m_streamStatus), toInt(StreamStatuses::InputStable));
            if ((m_streamStatus & toInt(StreamStatuses::OutputStable)) != 0)
            {
                WdfSpinLockRelease(m_positionSpinLock);
                return false;
            }
        }
        else
        {
            WdfSpinLockRelease(m_positionSpinLock);
            return false;
        }
    }
    else
    {
        // If an abnormally small number of packets arrive after stabilization, it will raise an error and reset.
        // abnormally small number = 1 sample or less per packet.
        if (((m_deviceContext->DeviceClass == USB_AUDIO_CLASS) || (m_deviceContext->DeviceProtocol == NS_USBAudio0200::AF_VERSION_02_00)) &&
            (transferredSamplesInThisIrp < numberOfPacketsInThisIrp))
        {
            WdfSpinLockRelease(m_positionSpinLock);
            return false;
        }
    }
    WdfSpinLockRelease(m_positionSpinLock);

    return true;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::UpdatePositionsIn(ULONG length)
{
    WdfSpinLockAcquire(m_positionSpinLock);
    m_inputWritePosition += length;
    m_inputSyncPosition += length;
    WdfSpinLockRelease(m_positionSpinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG StreamObject::UpdatePositionsFeedback(
    TransferObject * transferObject,
    ULONG            feedbackSum,
    ULONG            validFeedback
)
{
    feedbackSum <<= (m_audioIsochronousEngine->GetAudioStreamPropertySet().FeedbackProperty.FeedbackInterval - 1);
    feedbackSum += m_feedbackRemainder;
    m_feedbackRemainder = 0;

    if (validFeedback != 0)
    {
        // For high-speed endpoints, the value is treated as a fixed-point number in 16.16 format.
        m_lastFeedbackSize = feedbackSum / 0x10000;
        m_feedbackRemainder = feedbackSum % 0x10000;

        {
            m_feedbackPosition += m_lastFeedbackSize;
            transferObject->SetFeedbackSamples(m_lastFeedbackSize);
        }
    }

    return m_lastFeedbackSize;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::SetOutputStable()
{
    if (!(m_streamStatus & toInt(StreamStatuses::OutputStable)))
    {
        InterlockedOr(reinterpret_cast<volatile LONG *>(&m_streamStatus), toInt(StreamStatuses::OutputStable));
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::SetInputStreaming()
{
    if (!(m_streamStatus & toInt(StreamStatuses::InputStreaming)))
    {
        InterlockedOr(reinterpret_cast<volatile LONG *>(&m_streamStatus), toInt(StreamStatuses::InputStreaming));
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::SetOutputStreaming(
    ULONG Index
)
{
    if (!(m_streamStatus & toInt(StreamStatuses::OutputStreaming)))
    {
        InterlockedOr(reinterpret_cast<volatile LONG *>(&m_streamStatus), toInt(StreamStatuses::OutputStreaming));
    }
    WdfSpinLockAcquire(m_positionSpinLock);
    m_outputLastProcessedIrpIndex = Index;
    WdfSpinLockRelease(m_positionSpinLock);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
bool StreamObject::IsIoSteady()
{
    bool isIoSteady = false;

    WdfSpinLockAcquire(m_positionSpinLock);

    isIoSteady = (m_streamStatus == (ULONG)toInt(c_ioSteady));

    WdfSpinLockRelease(m_positionSpinLock);

    return isIoSteady;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::SetFeedbackStable()
{
    m_feedbackStable = true;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
bool StreamObject::IsFeedbackStable()
{
    return m_feedbackStable;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
bool StreamObject::Ka6IsSteady() const
{
    return (m_streamStatus & toInt(c_ioSteady)) == static_cast<ULONG>(toInt(c_ioSteady));
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::Ka6CountInput(ULONG samples)
{
    const auto & properties = m_audioIsochronousEngine->GetAudioStreamPropertySet();

    WdfSpinLockAcquire(m_positionSpinLock);
    // A failed transfer still took its time on the bus, so it counts as a normal one.
    m_ka6InSamples += (samples != 0) ? samples : (properties.AudioProperty.SampleRate * properties.ClassicFramesPerIrp / 1000);
    ++m_ka6InTransfers;
    WdfSpinLockRelease(m_positionSpinLock);
}

// The size of the output packets follows the speed reports of the KA6, which are rounded, so over minutes the output can take more or fewer
// samples than the input brings. An ASIO program hands over exactly as many as it gets, so each sample too many makes the output later for
// good, until it is written too late. Compare the real numbers, and take such a drift back one sample at a time.
_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::Ka6CheckDrift(ULONG samples)
{
    const auto &    properties = m_audioIsochronousEngine->GetAudioStreamPropertySet();
    const LONGLONG  perTransfer = static_cast<LONGLONG>(properties.AudioProperty.SampleRate) * properties.ClassicFramesPerIrp; // in 1/1000
    constexpr ULONG c_window = 1024;
    LONG            correction = 0;

    WdfSpinLockAcquire(m_positionSpinLock);
    m_ka6OutSamples += samples;
    ++m_ka6OutTransfers;
    if (Ka6IsSteady())
    {
        m_ka6DriftSum += (m_ka6OutSamples - m_ka6InSamples) * 1000 - (m_ka6OutTransfers - m_ka6InTransfers) * perTransfer;
        if (++m_ka6DriftCount == c_window)
        {
            const LONGLONG average = m_ka6DriftSum / c_window;
            m_ka6DriftSum = 0;
            m_ka6DriftCount = 0;
            ++m_ka6DriftWindows;
            if (m_ka6DriftWindows == 2)
            {
                m_ka6DriftStart = average; // the first second is left out, as the stream is still settling
            }
            else if (m_ka6DriftWindows > 2)
            {
                const LONGLONG drift = average - m_ka6DriftStart;
                m_deviceContext->Ka6DriftNow = static_cast<LONG>(drift);
                correction = (drift >= 750) ? -1 : ((drift <= -750) ? 1 : 0);
            }
        }
    }
    WdfSpinLockRelease(m_positionSpinLock);

    if (correction != 0)
    {
        m_compensateSamples += correction;
        InterlockedAdd(&m_deviceContext->Ka6DriftFixed, -correction);
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::AddCompensateSamples(
    LONG nonFeedbackSamples
)
{
    m_compensateSamples += nonFeedbackSamples;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
bool StreamObject::IsTerminateStream()
{
    return InterlockedCompareExchange(&m_isTerminateStream, 0, 0) ? true : false;
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void StreamObject::SetTerminateStream()
{
    InterlockedExchange(&m_isTerminateStream, (ULONG) true);
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::IsMixingEngineThreadReady()
{
    PAGED_CODE();

    return InterlockedCompareExchange(&m_isMixingEngineThreadReady, 0, 0) ? true : false;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::SetMixingEngineThreadReady()
{
    PAGED_CODE();

    InterlockedExchange(&m_isMixingEngineThreadReady, (ULONG) true);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ULONG StreamObject::CalculateDropoutThresholdTime()
{
    // 2 * 1000 microseconds, margin of 500 microseconds.
    return (ULONG)((m_audioIsochronousEngine->GetAudioStreamPropertySet().ClassicFramesPerIrp * 2 * 1000) - 500);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::MixingEngineThreadFunction(
    PDEVICE_CONTEXT deviceContext,
    WorkerThread *  thisThread
)
{
    PAGED_CODE();

    MixingEngineThread * mixingEngineThread = (MixingEngineThread *)thisThread;
    StreamObject *       streamObject = mixingEngineThread->GetStreamObject();

    ASSERT(streamObject != nullptr);
    ASSERT(streamObject->m_deviceContext != nullptr);
    ASSERT(streamObject->m_deviceContext == deviceContext);
    UNREFERENCED_PARAMETER(deviceContext); // release build

    streamObject->MixingEngineThreadMain();
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::CheckInputDelay(MIXING_STATE & mix)
{
    PAGED_CODE();

    const LONG elapsedUs = static_cast<LONG>(static_cast<LONGLONG>(mix.NowUs) - m_inputIsoRequestCompletionTime.LastTimeUs);

    if ((mix.Asio != nullptr) && mix.Asio->IsRecBufferReady() && mix.Asio->IsRecHeaderRegistered() && (mix.AsioNotifyCount > 1))
    {
        const ULONG thresholdUs = CalculateDropoutThresholdTime();
        if (elapsedUs > static_cast<LONG>(thresholdUs))
        {
            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "dropout detected. Long elapsed time after IN DPC, cur %dus, threshold %uus.", elapsedUs, thresholdUs);
            mix.Asio->SetRecDeviceStatus(DeviceStatuses::OverloadDetected);
            m_deviceContext->ErrorStatistics->LogErrorOccurrence(ErrorStatus::DropoutDetectedInDPC, static_cast<ULONG>(elapsedUs - thresholdUs));
        }
    }

    // Reflect the overload detected in CompleteRequest() (DISPATCH_LEVEL).
    const bool overloadDetectedInDpc = (InterlockedExchange(&m_overloadDetected, FALSE) != FALSE);
    if (overloadDetectedInDpc && (mix.Asio != nullptr) && mix.Asio->IsRecHeaderRegistered())
    {
        mix.Asio->SetRecDeviceStatus(DeviceStatuses::OverloadDetected);
    }
}

// Looks into the transfer that is being received now, and into the next one if this one is done but not reported yet.
_Use_decl_annotations_
PAGED_CODE_SEG
LONGLONG StreamObject::FindEarlyInput(MIXING_STATE & mix)
{
    PAGED_CODE();

    const LONGLONG   transfer = mix.InCompletedPacket / mix.InputPacketsPerIrp;
    TransferObject * running = m_inputTransferObject[transfer % mix.NumIrp];

    if (++mix.EarlyStatsAge % 16 == 0)
    {
        // For the statistics only, so not on every wake-up. Skip the reading if the transfer finished meanwhile.
        const ULONG    arrived = (running != nullptr) ? running->Ka6CountArrivedPackets() : MAXULONG;
        const LONGLONG sinceUs = static_cast<LONGLONG>(USBAudioAcxDriverStreamGetCurrentTimeUs(m_deviceContext, nullptr)) - static_cast<LONGLONG>(m_inputIsoRequestCompletionTime.LastTimeUs);
        LONGLONG       inAfter = 0;
        LONGLONG       outAfter = 0;
        GetCompletedPacket(inAfter, outAfter);
        if ((arrived < KA6_EARLY_COLUMNS) && (inAfter == mix.InCompletedPacket) && (sinceUs >= 0))
        {
            ++m_deviceContext->Ka6EarlyInput[min(sinceUs / 125, KA6_EARLY_ROWS - 1)][arrived];
        }
    }

    const ULONGLONG runningStart = m_inputIsoRequestCompletionTime.LastQPCPosition; // a transfer starts when the one before it ends
    const ULONG     early = (running != nullptr) ? running->Ka6TakeEarlyPackets(mix.TakeLastPacket, runningStart) : 0;
    LONGLONG        earlyPacket = mix.InCompletedPacket + early;
    if (early == mix.InputPacketsPerIrp)
    {
        TransferObject * next = m_inputTransferObject[(transfer + 1) % mix.NumIrp];
        earlyPacket += (next != nullptr) ? next->Ka6TakeEarlyPackets(mix.TakeLastPacket, runningStart + m_deviceContext->Ka6QpcPerMs) : 0;
    }
    return earlyPacket;
}

// How far the application has got, and whether it took too long.
_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::FollowAsio(MIXING_STATE & mix)
{
    PAGED_CODE();

    mix.PlayReadyPosition = 0;

    if (mix.EarlyInput && mix.HandleAsio)
    {
        m_deviceContext->Ka6InputBehind = static_cast<LONG>(mix.InCompletedPacket - m_inputProcessedPacket);
        if (mix.EarlyPacket > mix.InCompletedPacket)
        {
            m_ka6LastEarlyUs = mix.NowUs;
        }
        else if ((m_ka6LastEarlyUs != 0) && (mix.NowUs > m_ka6LastEarlyUs + 1000000))
        {
            // After a long stall the application can stay behind for good. Only a restart puts it back in step.
            m_ka6LastEarlyUs = 0;
            InterlockedIncrement(&m_deviceContext->Ka6EarlyRestarts);
            mix.Asio->SetRecDeviceStatus(DeviceStatuses::ResetRequired);
        }
    }

    if ((mix.Asio != nullptr) && mix.Asio->IsInitialized())
    {
        m_asioReadyPosition = 0LL;
        m_outputAsioBufferedPosition = 0LL;
        m_inputAsioBufferedPosition = 0LL;
    }

    if ((mix.Asio == nullptr) || !mix.Asio->IsRecBufferReady())
    {
        return;
    }

    m_asioReadyPosition += mix.Asio->UpdateReadyPosition();

    const ULONG period = mix.Asio->GetBufferPeriod();
    if (!mix.Asio->IsUserSpaceThreadOutputReady())
    {
        mix.PlayReadyPosition = m_asioReadyPosition + period;
        return;
    }

    mix.PlayReadyPosition = m_asioReadyPosition + (period * 2);
    if (!mix.OutputReadyInThisPeriod)
    {
        mix.OutputReadyInThisPeriod = true;
        mix.ClientProcessingTimeUs = m_asioElapsedTimeUs;

        const LONG thresholdUs = static_cast<LONG>(period * 1000000 / m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate) + 1500;
        if (mix.ClientProcessingTimeUs > thresholdUs)
        {
            mix.Asio->SetRecDeviceStatus(DeviceStatuses::OverloadDetected);
            m_deviceContext->ErrorStatistics->LogErrorOccurrence(ErrorStatus::DropoutDetectedLongClientProcessingTime, mix.ClientProcessingTimeUs - thresholdUs);
        }
    }
}

// Cuts a packet that reaches past the application's block. The rest is kept for the next wake-up.
_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::SplitAtAsioBlock(BUFFER_PROPERTY & buffer, BUFFER_PROPERTY & remainder, LONGLONG remainingBytes)
{
    PAGED_CODE();

    if (remainingBytes < static_cast<LONGLONG>(buffer.Length))
    {
        remainder.Irp = buffer.Irp;
        remainder.Packet = buffer.Packet;
        remainder.Length = buffer.Length - static_cast<ULONG>(remainingBytes);
        remainder.Buffer = buffer.Buffer;
        remainder.TransferObject = buffer.TransferObject;
        remainder.Offset = static_cast<ULONG>(remainingBytes);
        buffer.Length = static_cast<ULONG>(remainingBytes);
    }
    else
    {
        remainder.Buffer = nullptr;
    }
}

// Lists the input packets to read in this round, up to the end of the application's block.
_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::CollectInput(MIXING_STATE & mix)
{
    PAGED_CODE();

    const ULONG bytesPerBlock = m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.BytesPerBlock;
    const ULONG offsetFrame = m_audioIsochronousEngine->GetUsbLatency().InputOffsetFrame;
    const bool  startsWithRemainder = CreateCompletedInputPacketList(m_inputBuffers, &mix.InRemainder, mix.InputPacketsPerIrp, mix.NumIrp);

    while ((mix.InCount < (mix.InputPacketsPerIrp * mix.NumIrp)) && !IsInputPacketAtEstimatedPosition(offsetFrame))
    {
        BUFFER_PROPERTY & buffer = m_inputBuffers[mix.InCount];

        if (mix.HandleAsio)
        {
            // The ready position comes from the ASIO client, so it can be far ahead of the buffered position. 64 bits can't wrap.
            const LONGLONG remainingSamples = (m_asioReadyPosition + mix.Asio->GetBufferPeriod()) - m_inputAsioBufferedPosition;
            if (remainingSamples <= 0)
            {
                break;
            }
            SplitAtAsioBlock(buffer, mix.InRemainder, remainingSamples * static_cast<LONGLONG>(bytesPerBlock));
            m_inputAsioBufferedPosition += buffer.Length / bytesPerBlock;
        }
        else
        {
            mix.InRemainder.Buffer = nullptr;
        }

        if ((mix.InCount != 0) || !startsWithRemainder)
        {
            IncrementInputProcessedPacket();
        }
        ++mix.InCount;

        if (mix.InRemainder.Buffer != nullptr)
        {
            break;
        }
    }
}

// True when enough output has been written for now.
_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::IsOutputFarEnough(MIXING_STATE & mix)
{
    PAGED_CODE();

    const UAC_USB_LATENCY & latency = m_audioIsochronousEngine->GetUsbLatency();
    const ULONG             uneven = Ka6UnevenPackets(m_audioIsochronousEngine->GetAudioStreamPropertySet().AudioProperty.SampleRate, m_deviceContext->Ka6SendInUse.LeadEighths);

    if (m_deviceContext->Ka6SendInUse.WindowsLead != 0)
    {
        // Aim for the lead from the real position each time. Counting blocks would keep any lag from the start or a stall for good.
        const ULONG lead = mix.InputLag + latency.InputOffsetFrame + latency.OutputOffsetFrame + uneven;
        return m_outputProcessedPacket >= m_inputProcessedPacket + static_cast<LONGLONG>(lead);
    }

    if (!mix.SafetyOffsetApplied)
    {
        const ULONG safetyOffsetFrame = ((mix.Asio != nullptr) ? 0 : mix.OutputPacketsPerIrp) + latency.OutputOffsetFrame + uneven;

        mix.SafetyOffsetApplied = (mix.OutTotal << (mix.OutputInterval - 1)) >= (mix.InputLag + latency.InputOffsetFrame + safetyOffsetFrame);
        return mix.SafetyOffsetApplied;
    }

    // Without an application to run ahead for, stay in step with the input.
    ULONGLONG in = mix.InCount;
    ULONGLONG out = mix.OutCount;
    if (mix.InputInterval > mix.OutputInterval)
    {
        in <<= (mix.InputInterval - mix.OutputInterval);
    }
    else
    {
        out <<= (mix.OutputInterval - mix.InputInterval);
    }
    return !mix.HandleAsio && (out >= in);
}

// Lists the output packets to write in this round. Returns true if it stopped because the application has nothing more to send.
_Use_decl_annotations_
PAGED_CODE_SEG
bool StreamObject::CollectOutput(MIXING_STATE & mix)
{
    PAGED_CODE();

    const ULONG bytesPerBlock = m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.BytesPerBlock;
    const ULONG limit = (mix.NumIrp - 1) * mix.OutputPacketsPerIrp;

    // The second condition keeps the output from going round once and reaching the position that is being sent.
    while ((mix.OutCount < limit) && !IsOutputFarEnough(mix) && !IsOutputPacketOverlapWithEstimatePosition(limit, mix.InputInterval, mix.OutputInterval))
    {
        const bool        isRemainder = CreateCompletedOutputPacketList(m_outputBuffers, &mix.OutRemainder, mix.OutCount, mix.OutputPacketsPerIrp, mix.NumIrp);
        BUFFER_PROPERTY & buffer = m_outputBuffers[mix.OutCount];

        if (mix.HandleAsio)
        {
            const LONGLONG remainingBytes = (mix.PlayReadyPosition - m_outputAsioBufferedPosition) * static_cast<LONGLONG>(bytesPerBlock);
            if (remainingBytes <= 0)
            {
                return true;
            }
            SplitAtAsioBlock(buffer, mix.OutRemainder, remainingBytes);
            m_outputAsioBufferedPosition += buffer.Length / bytesPerBlock;
        }
        else
        {
            mix.OutRemainder.Buffer = nullptr;
        }

        if ((mix.OutCount != 0) || !isRemainder)
        {
            IncrementOutputProcessedPacket();
        }
        ++mix.OutCount;
        ++mix.OutTotal;

        if (mix.OutRemainder.Buffer != nullptr)
        {
            break;
        }
    }
    return false;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::CheckStall(MIXING_STATE & mix)
{
    PAGED_CODE();

    if (mix.InCount == 0)
    {
        const auto & properties = m_audioIsochronousEngine->GetAudioStreamPropertySet();
        const LONG   periodUs = static_cast<LONG>(mix.NowUs - mix.LastInputUs);
        const LONG   limitUs = static_cast<LONG>((properties.ClassicFramesPerIrp * mix.NumIrp + properties.InternalParameters.FirstPacketLatency) * 1000);

        if ((mix.LastInputUs != 0) && (periodUs > limitUs))
        {
            // The thread was held up for so long that the application's blocks no longer match. Go on, and let the application start again.
            InterlockedIncrement(&m_deviceContext->Ka6MixerStalls);
            if (mix.HandleAsio && mix.Asio->IsRecHeaderRegistered())
            {
                mix.Asio->SetRecDeviceStatus(DeviceStatuses::ResetRequired);
            }
        }
        else if (GetStreamStatuses() == c_ioStreaming)
        {
            return;
        }
    }
    mix.LastInputUs = mix.NowUs;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::CheckOutputLead(MIXING_STATE & mix)
{
    PAGED_CODE();

    const UAC_USB_LATENCY & latency = m_audioIsochronousEngine->GetUsbLatency();
    const ULONG             most = (mix.NumIrp - 2) * mix.OutputPacketsPerIrp;
    const LONG              minimum = static_cast<LONG>((latency.OutputOffsetFrame >= most) ? (most - 1) : latency.OutputOffsetFrame);
    const LONG              lead = static_cast<LONG>(m_outputProcessedPacket - m_inputProcessedPacket) - static_cast<LONG>(latency.InputOffsetFrame) - static_cast<LONG>(mix.InputLag);

    if ((lead < minimum) && (mix.Asio != nullptr) && mix.Asio->IsRecHeaderRegistered())
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "dropout detected. Safety offset %d, minimum offset frame %d", lead, minimum);
        mix.Asio->SetRecDeviceStatus(DeviceStatuses::OverloadDetected);
        m_deviceContext->ErrorStatistics->LogErrorOccurrence(ErrorStatus::DropoutDetectedSafetyOffset, 0);
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::ReadInput(MIXING_STATE & mix)
{
    PAGED_CODE();

    const auto &     input = m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty;
    RtPacketObject * rtPackets = m_audioIsochronousEngine->GetRtPacketObject();
    const ULONG      devices = (rtPackets != nullptr) ? m_audioIsochronousEngine->GetNumOfInputDevices() : 0;

    for (ULONG i = 0; i < mix.InCount; ++i)
    {
        const BUFFER_PROPERTY & buffer = m_inputBuffers[i];

        if (mix.EarlyInput && (buffer.Offset == 0) && TransferObject::Ka6StartsWithMark(buffer.Buffer, buffer.Length))
        {
            InterlockedIncrement(&m_deviceContext->Ka6EarlyWrong); // must never happen: a mark would be heard
        }
        if (mix.HandleAsio)
        {
            mix.Asio->CopyToAsioFromInputData(buffer.Buffer + buffer.Offset, buffer.Length, input.BytesPerBlock, input.BytesPerSample);
        }
    }

    m_audioIsochronousEngine->AcquireStreamEngineWaitLock();
    for (ULONG deviceIndex = 0; deviceIndex < devices; ++deviceIndex)
    {
        CStreamEngine * streamEngine = m_audioIsochronousEngine->GetCaptureStreamEngine(deviceIndex);
        if ((streamEngine == nullptr) || (streamEngine->GetCurrentState() != AcxStreamStateRun))
        {
            continue;
        }
        for (ULONG i = 0; i < mix.InCount; ++i)
        {
            const BUFFER_PROPERTY & buffer = m_inputBuffers[i];
            rtPackets->CopyToRtPacketFromInputData(deviceIndex, buffer.Buffer + buffer.Offset, buffer.Length, buffer.TotalProcessedBytesSoFar, buffer.TransferObject, input.BytesPerSample, input.UsbChannels);
        }
    }
    m_audioIsochronousEngine->ReleaseStreamEngineWaitLock();
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::RecordWrite(MIXING_STATE & mix)
{
    PAGED_CODE();

    // A second opinion on being late: how much input has arrived by now, on the same bus.
    LONGLONG inNow = 0;
    LONGLONG outNow = 0;
    GetCompletedPacket(inNow, outNow);

    TransferObject * inTransfer = m_inputTransferObject[(inNow / mix.InputPacketsPerIrp) % mix.NumIrp];
    const ULONG      arrived = (inTransfer != nullptr) ? inTransfer->Ka6CountArrivedPackets() : MAXULONG;
    const ULONG      startFrame = m_outputBuffers[0].TransferObject->GetStartFrameInThisIrp();
    const LONGLONG   written = m_outputProcessedPacket - mix.OutCount;
    LONG             startsLaterMs = 0;
    if (inTransfer != nullptr)
    {
        startsLaterMs = static_cast<LONG>(startFrame - inTransfer->GetStartFrameInThisIrp()) - static_cast<LONG>(written / mix.OutputPacketsPerIrp - inNow / mix.InputPacketsPerIrp);
    }
    Ka6RecordWrite(m_deviceContext, startFrame, m_outputBuffers[0].Packet, mix.WaitedForApp, mix.SinceLastUs, static_cast<LONG>(written - inNow - ((arrived == MAXULONG) ? 0 : arrived)), startsLaterMs);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::WriteOutput(MIXING_STATE & mix)
{
    PAGED_CODE();

    const auto &     output = m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty;
    RtPacketObject * rtPackets = m_audioIsochronousEngine->GetRtPacketObject();
    const bool       isSteady = (mix.Status == c_ioSteady);
    const ULONG      devices = (isSteady && (rtPackets != nullptr)) ? m_audioIsochronousEngine->GetNumOfOutputDevices() : 0;

    // Each packet is finished before the next one is started, as the first one is due first.
    m_audioIsochronousEngine->AcquireStreamEngineWaitLock();
    for (ULONG i = 0; i < mix.OutCount; ++i)
    {
        const BUFFER_PROPERTY & buffer = m_outputBuffers[i];
        const ULONG             wholeBlocks = buffer.Length / output.BytesPerBlock * output.BytesPerBlock;
        PUCHAR                  mixBuffer = Ka6GetMixBuffer(m_deviceContext, buffer.Buffer + buffer.Offset, buffer.Length);

        RtlZeroMemory(mixBuffer, wholeBlocks);
        if (mix.HandleAsio && !NT_SUCCESS(mix.Asio->CopyFromAsioToOutputData(mixBuffer, buffer.Length, output.BytesPerBlock, output.BytesPerSample)))
        {
            RtlZeroMemory(mixBuffer, wholeBlocks);
        }
        for (ULONG deviceIndex = 0; deviceIndex < devices; ++deviceIndex)
        {
            CStreamEngine * streamEngine = m_audioIsochronousEngine->GetRenderStreamEngine(deviceIndex);
            if ((streamEngine != nullptr) && (streamEngine->GetCurrentState() == AcxStreamStateRun))
            {
                rtPackets->CopyFromRtPacketToOutputData(deviceIndex, mixBuffer, buffer.Length, buffer.TotalProcessedBytesSoFar, buffer.TransferObject, output.BytesPerSample, output.UsbChannels);
            }
        }
        Ka6FinishOutput(m_deviceContext, mixBuffer, buffer.Length, output.BytesPerBlock, output.BytesPerSample);
        if ((i == 0) && isSteady)
        {
            RecordWrite(mix);
        }
    }
    m_audioIsochronousEngine->ReleaseStreamEngineWaitLock();
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::NotifyAsio(MIXING_STATE & mix)
{
    PAGED_CODE();

    if ((mix.Asio == nullptr) || !mix.Asio->IsRecBufferReady())
    {
        return;
    }
    LONG measuredPeriodUs = mix.AsioMeasuredPeriodUs;
    if (mix.Asio->EvaluatePositionAndNotifyIfNeeded(mix.NowUs, mix.LastAsioNotifyUs, mix.AsioNotifyCount, mix.AsioMeasuredPeriodUs, mix.ClientProcessingTimeUs, measuredPeriodUs))
    {
        m_asioElapsedTimeUs = 0;
        mix.AsioMeasuredPeriodUs = measuredPeriodUs;
        mix.LastAsioNotifyUs = mix.NowUs;
        mix.OutputReadyInThisPeriod = false;
        ++mix.AsioNotifyCount;
    }
}

// One wake-up of the mixing thread. The caller holds the ASIO wait lock.
_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::Mix(MIXING_STATE & mix)
{
    PAGED_CODE();

    bool isProcessIo = false;

    mix.Status = GetStreamStatuses(isProcessIo);
    mix.Asio = m_audioIsochronousEngine->GetAsioBufferObject(); // stays valid while the lock is held
    mix.EarlyPacket = 0;
    mix.InCount = 0;
    mix.OutCount = 0;

    IncrementWakeUpCount();
    mix.NowUs = USBAudioAcxDriverStreamGetCurrentTimeUs(m_deviceContext, nullptr);
    SaveWakeUpTimePCUs(mix.NowUs);
    mix.SinceLastUs = static_cast<ULONG>(GetWakeUpDiffPCUs());

    CheckInputDelay(mix);

    const bool isSteady = (mix.Status == c_ioSteady);
    const bool useEarlyInput = mix.EarlyInput && isSteady;
    ULONG      usbBusTimeDiff = 0;
    if (!useEarlyInput)
    {
        // This reads a register of the USB controller, which takes longer than all the mixing. Early input does not need it.
        usbBusTimeDiff = EstimateUSBBusTime(GetCurrentFrame(m_deviceContext), mix.SinceLastUs);
    }
    UpdateElapsedTimeUs(mix.SinceLastUs);

    LONGLONG outCompletedPacket = 0;
    GetCompletedPacket(mix.InCompletedPacket, outCompletedPacket);
    if (useEarlyInput)
    {
        mix.EarlyPacket = FindEarlyInput(mix);
    }

    mix.HandleAsio = isSteady && (mix.Asio != nullptr) && mix.Asio->IsRecBufferReady() && (m_recoverActive == 0) && (m_outputRequireZeroFill == 0) && !IsFirstWakeUp();
    FollowAsio(mix);

    // The result is m_inputEstimatedPacket.
    DeterminePacket(mix.InCompletedPacket, usbBusTimeDiff, mix.InputPacketsPerIrp, mix.InputPacketsPerMs);
    if (mix.EarlyPacket != 0)
    {
        // What has arrived is known, so nothing has to be guessed from the clock.
        m_inputEstimatedPacket = max(mix.EarlyPacket, m_inputProcessedPacket);
    }

    bool waitForApp = false;
    if (isProcessIo)
    {
        CollectInput(mix);
        waitForApp = CollectOutput(mix);
    }

    CheckStall(mix);
    CheckOutputLead(mix);
    if (isSteady && (mix.InCount != 0))
    {
        ReadInput(mix);
    }
    if (mix.OutCount != 0)
    {
        WriteOutput(mix);
    }
    mix.WaitedForApp = waitForApp;
    NotifyAsio(mix);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void StreamObject::MixingEngineThreadMain()
{
    const auto & properties = m_audioIsochronousEngine->GetAudioStreamPropertySet();
    MIXING_STATE mix{};

    PAGED_CODE();

    mix.InputInterval = m_audioIsochronousEngine->GetInputInterfaceAndPipe().PipeInfo.Interval;
    mix.OutputInterval = m_audioIsochronousEngine->GetOutputInterfaceAndPipe().PipeInfo.Interval;
    mix.InputPacketsPerMs = m_deviceContext->FramesPerMs >> (mix.InputInterval - 1);
    mix.InputPacketsPerIrp = properties.ClassicFramesPerIrp * mix.InputPacketsPerMs;
    mix.OutputPacketsPerIrp = properties.ClassicFramesPerIrp * (m_deviceContext->FramesPerMs >> (mix.OutputInterval - 1));
    mix.NumIrp = properties.InternalParameters.MaxIrpNumber;
    mix.EarlyInput = (m_deviceContext->Ka6SendInUse.EarlyInput != 0) && (mix.InputPacketsPerIrp == 8) && (mix.NumIrp >= 5);
    mix.TakeLastPacket = (m_deviceContext->Ka6SendInUse.EarlyInput == 2);
    mix.InputLag = mix.EarlyInput ? Ka6EarlyGap(m_deviceContext->Ka6SendInUse.EarlyInput) : mix.OutputPacketsPerIrp;

    for (;;)
    {
        PKEVENT outputReadyEvent = nullptr;

        m_audioIsochronousEngine->AcquireAsioWaitLock();
        if (m_audioIsochronousEngine->GetAsioBufferObject() != nullptr)
        {
            outputReadyEvent = m_audioIsochronousEngine->GetAsioBufferObject()->GetOutputReadyEvent();
            if (outputReadyEvent != nullptr)
            {
                ObReferenceObject(outputReadyEvent);
                m_mixingEngineThread->SetOutputReadyEvent(outputReadyEvent);
            }
        }
        m_audioIsochronousEngine->ReleaseAsioWaitLock();

        const NTSTATUS wakeupReason = Wait();

        if (outputReadyEvent != nullptr)
        {
            m_mixingEngineThread->SetOutputReadyEvent(nullptr);
            ObDereferenceObject(outputReadyEvent);
        }

        if (!NT_SUCCESS(wakeupReason) || (wakeupReason == STATUS_WAIT_0) || IsTerminateStream())
        {
            break;
        }

        if (!IsMixingEngineThreadReady())
        {
            // Ignore overloads detected in the DPC before the mixing engine thread is ready.
            InterlockedExchange(&m_overloadDetected, FALSE);
            continue;
        }

        m_audioIsochronousEngine->AcquireAsioWaitLock();
        Mix(mix);
        m_audioIsochronousEngine->ReleaseAsioWaitLock();

        if (mix.EarlyInput)
        {
            Ka6MarkReadInput(mix.InCompletedPacket, mix.InputPacketsPerIrp, mix.InRemainder.Buffer != nullptr);
        }
        if (m_audioIsochronousEngine->GetRtPacketObject() != nullptr)
        {
            m_audioIsochronousEngine->AcquireStreamEngineWaitLock();
            m_audioIsochronousEngine->GetRtPacketObject()->Ka6SendNotifications();
            m_audioIsochronousEngine->ReleaseStreamEngineWaitLock();
        }
    }
}
