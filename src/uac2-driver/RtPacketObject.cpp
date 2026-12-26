// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    RtPacketObject.cpp

Abstract:

    Implement a class to handle RtPacket processing.

Environment:

    Kernel-mode Driver Framework

--*/

#include "Driver.h"
#include "Device.h"
#include "Public.h"
#include "Common.h"
#include "DeviceLayout.h"
#include "RtPacketObject.h"
#include "ContiguousMemory.h"
#include "TransferObject.h"
#include "StreamEngine.h"
#include "AudioIsochronousEngine.h"

#ifndef __INTELLISENSE__
#include "RtPacketObject.tmh"
#endif

_Use_decl_annotations_
PAGED_CODE_SEG
RtPacketObject * RtPacketObject::Create(
    PDEVICE_CONTEXT          deviceContext,
    AudioIsochronousEngine * audioIsochronousEngine
)
{
    PAGED_CODE();

    RtPacketObject * rtPacketObject = new (POOL_FLAG_NON_PAGED, DRIVER_TAG) RtPacketObject(deviceContext, audioIsochronousEngine);

    if ((rtPacketObject != nullptr) && (rtPacketObject->m_rtPacketLock == nullptr))
    {
        // The wait lock failed to initialize (see RtPacketObject::RtPacketObject); the object is unusable.
        delete rtPacketObject;
        rtPacketObject = nullptr;
    }

    return rtPacketObject;
}

_Use_decl_annotations_
PAGED_CODE_SEG
RtPacketObject::RtPacketObject(
    PDEVICE_CONTEXT          deviceContext,
    AudioIsochronousEngine * audioIsochronousEngine
)
    : m_deviceContext(deviceContext), m_audioIsochronousEngine(audioIsochronousEngine)

{
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS              status;

    PAGED_CODE();
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry");

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = deviceContext->Device;
    status = WdfWaitLockCreate(&attributes, &m_rtPacketLock);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfWaitLockCreate failed %!STATUS!", status);
        m_rtPacketLock = nullptr;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit");
}

_Use_decl_annotations_
PAGED_CODE_SEG
RtPacketObject::~RtPacketObject()
{
    PAGED_CODE();
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry");

    if (m_inputRtPacketInfoMemory != nullptr)
    {
        WdfObjectDelete(m_inputRtPacketInfoMemory);
        m_inputRtPacketInfoMemory = nullptr;
    }

    if (m_outputRtPacketInfoMemory != nullptr)
    {
        WdfObjectDelete(m_outputRtPacketInfoMemory);
        m_outputRtPacketInfoMemory = nullptr;
    }
    m_inputRtPacketInfo = m_outputRtPacketInfo = nullptr;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit");
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void RtPacketObject::ResetInternal(
    bool  isInput,
    ULONG deviceIndex
)
{
    RT_PACKET_INFO * rtPacketInfo = nullptr;
    ULONG            numOfDevices = 0;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry");

    if (isInput)
    {
        rtPacketInfo = m_inputRtPacketInfo;
        numOfDevices = m_numOfInputDevices;
    }
    else
    {
        rtPacketInfo = m_outputRtPacketInfo;
        numOfDevices = m_numOfOutputDevices;
    }

    if (deviceIndex < numOfDevices)
    {
        InterlockedExchange64((LONG64 *)&rtPacketInfo[deviceIndex].RtPacketEstimatedPosition, 0);
        InterlockedExchange64((LONG64 *)&rtPacketInfo[deviceIndex].LastPacketStartQpcPosition, 0);
        TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - index, estimatedQPCPosition, lastPacketStartQpcPosition, %d, %llu, %llu", deviceIndex, rtPacketInfo[deviceIndex].RtPacketEstimatedPosition, rtPacketInfo[deviceIndex].LastPacketStartQpcPosition);
    }
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit");
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void RtPacketObject::ResetInternal(
    bool isInput
)
{
    ULONG numOfDevices = 0;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry");

    if (isInput)
    {
        numOfDevices = m_numOfInputDevices;
    }
    else
    {
        numOfDevices = m_numOfOutputDevices;
    }

    for (ULONG deviceIndex = 0; deviceIndex < numOfDevices; deviceIndex++)
    {
        ResetInternal(isInput, deviceIndex);
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit");
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::Pause(
    bool pauseInput,
    bool pauseOutput
)
{
    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry");

    auto pause = [](RT_PACKET_INFO *& rtPacketInfo, ULONG numOfDevices) noexcept -> void {
        if ((rtPacketInfo == nullptr) || (numOfDevices == 0))
        {
            return;
        }
        for (ULONG deviceIndex = 0; deviceIndex < numOfDevices; deviceIndex++)
        {
            rtPacketInfo[deviceIndex].Pause = true;
            for (ULONG packet = 0; packet < rtPacketInfo[deviceIndex].RtPacketsCount; packet++)
            {
                if ((rtPacketInfo[deviceIndex].RtPackets[packet] != nullptr) && (rtPacketInfo[deviceIndex].RtPacketSize != 0))
                {
                    RtlZeroMemory(rtPacketInfo[deviceIndex].RtPackets[packet], rtPacketInfo[deviceIndex].RtPacketSize);
                }
            }
        }
    };

    WdfWaitLockAcquire(m_rtPacketLock, nullptr);

    if (pauseInput)
    {
        pause(m_inputRtPacketInfo, m_numOfInputDevices);
    }
    if (pauseOutput)
    {
        pause(m_outputRtPacketInfo, m_numOfOutputDevices);
    }

    WdfWaitLockRelease(m_rtPacketLock);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit");
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void RtPacketObject::Resume(
    bool  isInput,
    ULONG deviceIndex
)
{
    RT_PACKET_INFO * rtPacketInfo = nullptr;
    ULONG            numOfDevices = 0;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry");

    if (isInput)
    {
        rtPacketInfo = m_inputRtPacketInfo;
        numOfDevices = m_numOfInputDevices;
    }
    else
    {
        rtPacketInfo = m_outputRtPacketInfo;
        numOfDevices = m_numOfOutputDevices;
    }

    if (deviceIndex < numOfDevices)
    {
        rtPacketInfo[deviceIndex].Pause = false;
    }
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit");
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void RtPacketObject::FeedOutputWriteBytes(
    ULONG /* ulByteCount */
)
{
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
RtPacketObject::SetRtPackets(
    bool    isInput,
    ULONG   deviceIndex,
    PVOID * rtPackets,
    ULONG   rtPacketsCount,
    ULONG   rtPacketSize,
    ULONG   channel,
    ULONG   numOfChannelsPerDevice
)
{
    NTSTATUS         status = STATUS_SUCCESS;
    RT_PACKET_INFO * rtPacketInfo = nullptr;
    ULONG            numOfDevices = 0;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry, %s, rtPacketsCount = %d, rtPacketSize = %d", isInput ? "Input" : "Output", rtPacketsCount, rtPacketSize);

    if (isInput)
    {
        rtPacketInfo = m_inputRtPacketInfo;
        numOfDevices = m_numOfInputDevices;
    }
    else
    {
        rtPacketInfo = m_outputRtPacketInfo;
        numOfDevices = m_numOfOutputDevices;
    }

    RETURN_NTSTATUS_IF_TRUE(deviceIndex >= numOfDevices, STATUS_INVALID_PARAMETER);

    WdfWaitLockAcquire(m_rtPacketLock, nullptr);

    if (rtPacketInfo[deviceIndex].RtPackets != nullptr)
    {
        WdfWaitLockRelease(m_rtPacketLock);
        RETURN_NTSTATUS_IF_TRUE(TRUE, STATUS_INVALID_DEVICE_STATE);
    }

    rtPacketInfo[deviceIndex].RtPackets = rtPackets;
    rtPacketInfo[deviceIndex].RtPacketsCount = rtPacketsCount;
    rtPacketInfo[deviceIndex].RtPacketSize = rtPacketSize;
    rtPacketInfo[deviceIndex].Notifications = 0;
    rtPacketInfo[deviceIndex].Missing = false;
    rtPacketInfo[deviceIndex].Gain = 0;
    rtPacketInfo[deviceIndex].Stopping = false;
    RtlZeroMemory(rtPacketInfo[deviceIndex].Held, sizeof(rtPacketInfo[deviceIndex].Held));
    rtPacketInfo[deviceIndex].UsbChannel = channel;
    rtPacketInfo[deviceIndex].Channels = numOfChannelsPerDevice;

    // The new owner starts from the first packet. This is done here, once the slot is claimed, and not
    // when a stream is created, so that a stream created while another one holds the slot can't move
    // the running stream's packet position.
    ResetInternal(isInput, deviceIndex);
    ResetCurrentPacket(isInput, deviceIndex);

    WdfWaitLockRelease(m_rtPacketLock);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DRIVER, "%!FUNC! Exit %!STATUS!", status);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::UnsetRtPackets(
    bool    isInput,
    ULONG   deviceIndex,
    PVOID * rtPackets
)
{
    RT_PACKET_INFO * rtPacketInfo = nullptr;
    ULONG            numOfDevices = 0;

    PAGED_CODE();

    if (isInput)
    {
        rtPacketInfo = m_inputRtPacketInfo;
        numOfDevices = m_numOfInputDevices;
    }
    else
    {
        rtPacketInfo = m_outputRtPacketInfo;
        numOfDevices = m_numOfOutputDevices;
    }

    if (deviceIndex < numOfDevices)
    {
        // Clear the slot only if it holds this stream's packets. A stream whose registration failed,
        // because another stream already holds the slot, must not detach that stream's packets.
        WdfWaitLockAcquire(m_rtPacketLock, nullptr);
        if (rtPacketInfo[deviceIndex].RtPackets == rtPackets)
        {
            rtPacketInfo[deviceIndex].RtPackets = nullptr;
            rtPacketInfo[deviceIndex].RtPacketsCount = 0;
            rtPacketInfo[deviceIndex].RtPacketSize = 0;
            rtPacketInfo[deviceIndex].Notifications = 0;
        }
        WdfWaitLockRelease(m_rtPacketLock);
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::Ka6SetWrittenPacket(ULONG deviceIndex, ULONG packet, ULONG flags, ULONG endLength)
{
    PAGED_CODE();

    InterlockedOr(&m_deviceContext->Ka6BlockFlags, static_cast<LONG>(flags));
    if (endLength != 0)
    {
        InterlockedExchange(&m_deviceContext->Ka6BlockEndLength, static_cast<LONG>(endLength));
    }

    if (deviceIndex < m_numOfOutputDevices)
    {
        InterlockedExchange(&m_outputRtPacketInfo[deviceIndex].LastWritten, static_cast<LONG>(packet));
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::Ka6SetStopping(ULONG deviceIndex, bool stopping)
{
    PAGED_CODE();

    if (deviceIndex < m_numOfOutputDevices)
    {
        m_outputRtPacketInfo[deviceIndex].Stopping = stopping;
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool RtPacketObject::Ka6IsMissing(const RT_PACKET_INFO * rtPacketInfo, LONG packet) const
{
    PAGED_CODE();

    const LONG written = rtPacketInfo->LastWritten;
    if ((written < 0) || (packet - written <= 0))
    {
        return Ka6IsRepeated(rtPacketInfo, packet);
    }
    if (!rtPacketInfo->Stopping) // nothing more is due then
    {
        InterlockedIncrement(&m_deviceContext->Ka6WindowsLate);
    }
    return true;
}

// When a program's sound ends within a small block, Windows' mixer was seen to hand over that last, partly filled block again and again until the
// program closed its stream, although its own loopback copy was silent. That buzzes. Such a block equals the one before it and ends in
// silence. A steady tone can repeat exactly too, but it does not stop at zero for two frames at the end of every block.
_Use_decl_annotations_
PAGED_CODE_SEG
bool RtPacketObject::Ka6IsRepeated(const RT_PACKET_INFO * rtPacketInfo, LONG packet) const
{
    PAGED_CODE();

    const ULONG size = rtPacketInfo->RtPacketSize;
    const ULONG tail = 2 * rtPacketInfo->Channels;
    if ((rtPacketInfo->RtPacketsCount != 2) || (packet <= 0) || (size < tail * sizeof(LONG)))
    {
        return false;
    }
    const UCHAR * block = static_cast<const UCHAR *>(rtPacketInfo->RtPackets[packet % 2]);
    const UCHAR * before = static_cast<const UCHAR *>(rtPacketInfo->RtPackets[(packet + 1) % 2]);
    const LONG *  end = reinterpret_cast<const LONG *>(block + size) - tail;
    for (ULONG i = 0; i < tail; ++i)
    {
        if (end[i] != 0)
        {
            return false;
        }
    }
    if (RtlCompareMemory(block, before, size) != size)
    {
        return false;
    }
    for (ULONG i = 0; i < size / sizeof(LONG); ++i)
    {
        if (reinterpret_cast<const LONG *>(block)[i] != 0)
        {
            InterlockedIncrement(&m_deviceContext->Ka6RepeatedBlocks);
            return true;
        }
    }
    return false; // plain silence
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::Ka6QueueNotification(RT_PACKET_INFO * rtPacketInfo, ULONGLONG packet, ULONGLONG qpcPosition)
{
    PAGED_CODE();

    if (rtPacketInfo->Notifications == ARRAYSIZE(rtPacketInfo->NotifyPacket))
    {
        // Only after a long stall. The oldest one is of no use any more.
        for (ULONG i = 1; i < rtPacketInfo->Notifications; ++i)
        {
            rtPacketInfo->NotifyPacket[i - 1] = rtPacketInfo->NotifyPacket[i];
            rtPacketInfo->NotifyQpc[i - 1] = rtPacketInfo->NotifyQpc[i];
        }
        --rtPacketInfo->Notifications;
    }
    rtPacketInfo->NotifyPacket[rtPacketInfo->Notifications] = packet;
    rtPacketInfo->NotifyQpc[rtPacketInfo->Notifications] = qpcPosition;
    ++rtPacketInfo->Notifications;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::Ka6SendNotifications()
{
    PAGED_CODE();

    for (ULONG index = 0; index < m_numOfInputDevices + m_numOfOutputDevices; ++index)
    {
        const bool       isInput = index < m_numOfInputDevices;
        const ULONG      deviceIndex = isInput ? index : (index - m_numOfInputDevices);
        RT_PACKET_INFO * rtPacketInfo = isInput ? &m_inputRtPacketInfo[deviceIndex] : &m_outputRtPacketInfo[deviceIndex];

        // Only this thread queues them, so a look without the lock is enough to skip the devices that have none, which is nearly always.
        if (rtPacketInfo->Notifications == 0)
        {
            continue;
        }
        ULONGLONG        packets[KA6_MAX_NOTIFICATIONS]{};
        ULONGLONG        qpcs[KA6_MAX_NOTIFICATIONS]{};

        WdfWaitLockAcquire(m_rtPacketLock, nullptr);
        const ULONG count = rtPacketInfo->Notifications;
        for (ULONG i = 0; i < count; ++i)
        {
            packets[i] = rtPacketInfo->NotifyPacket[i];
            qpcs[i] = rtPacketInfo->NotifyQpc[i];
        }
        rtPacketInfo->Notifications = 0;
        WdfWaitLockRelease(m_rtPacketLock);

        CStreamEngine * streamEngine = isInput ? static_cast<CStreamEngine *>(m_audioIsochronousEngine->GetCaptureStreamEngine(deviceIndex)) : static_cast<CStreamEngine *>(m_audioIsochronousEngine->GetRenderStreamEngine(deviceIndex));
        if ((count == 0) || (streamEngine == nullptr) || (streamEngine->GetCurrentState() != AcxStreamStateRun) || (streamEngine->GetACXStream() == nullptr))
        {
            continue;
        }
        for (ULONG i = 0; i < count; ++i)
        {
            (void)AcxRtStreamNotifyPacketComplete(streamEngine->GetACXStream(), packets[i], qpcs[i]);
        }
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
RtPacketObject::CopyFromRtPacketToOutputData(
    ULONG            deviceIndex,
    PUCHAR           buffer,
    ULONG            length,
    ULONG            totalProcessedBytesSoFar,
    TransferObject * transferObject,
    ULONG            usbBytesPerSample,
    ULONG /* usbValidBitsPerSample */,
    ULONG usbChannels
)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG    bytesCopiedSrcData = 0;
    ULONG    bytesCopiedSrcDataUpToBoundary = 0;
    ULONG    bytesCopiedDstData = 0;
    ULONG    bytesCopiedUpToBoundary = 0;

    PAGED_CODE();

    RETURN_NTSTATUS_IF_TRUE_ACTION(deviceIndex >= m_numOfOutputDevices, status = STATUS_INVALID_PARAMETER, status);

    RT_PACKET_INFO * rtPacketInfo = &(m_outputRtPacketInfo[deviceIndex]);

    WdfWaitLockAcquire(m_rtPacketLock, nullptr);

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Entry, RtPacketPosition, rtPacketSize, rtPacketsCount = %llu, %u, %u", rtPacketInfo->RtPacketPosition, rtPacketInfo->RtPacketSize, rtPacketInfo->RtPacketsCount);

    ASSERT(buffer != nullptr);
    ASSERT(length != 0);
    ASSERT(transferObject != nullptr);
    ASSERT(m_deviceContext != nullptr);
    ASSERT(m_audioIsochronousEngine->GetRenderStreamEngine(deviceIndex) != nullptr);
    ASSERT(transferObject->GetTransferredBytesInThisIrp() != 0);
    ASSERT(((rtPacketInfo->RtPackets == nullptr) && (rtPacketInfo->RtPacketsCount == 0) && (rtPacketInfo->RtPacketSize == 0)) || ((rtPacketInfo->RtPackets != nullptr) && (rtPacketInfo->RtPacketsCount != 0) && (rtPacketInfo->RtPacketSize != 0)));

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - TransferredBytesInThisIrp = %u", transferObject->GetTransferredBytesInThisIrp());
    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - m_outputRtPacketInfo[deviceIndex].rtPacketSize = %u", rtPacketInfo->RtPacketSize);

    IF_TRUE_ACTION_JUMP(buffer == nullptr, status = STATUS_INVALID_PARAMETER, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP(length == 0, status = STATUS_INVALID_PARAMETER, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP(transferObject == nullptr, status = STATUS_INVALID_PARAMETER, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP(m_deviceContext == nullptr, status = STATUS_UNSUCCESSFUL, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP(m_audioIsochronousEngine->GetRenderStreamEngine(deviceIndex) == nullptr, status = STATUS_UNSUCCESSFUL, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP(transferObject->GetTransferredBytesInThisIrp() == 0, status = STATUS_UNSUCCESSFUL, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP((rtPacketInfo->RtPackets == nullptr) || (rtPacketInfo->RtPacketsCount == 0), status = STATUS_SUCCESS, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP(rtPacketInfo->RtPacketSize == 0, status = STATUS_UNSUCCESSFUL, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP(rtPacketInfo->Pause, status = STATUS_SUCCESS, CopyFromRtPacketToOutputData_Exit);
    IF_TRUE_ACTION_JUMP((usbBytesPerSample != sizeof(LONG)) || (usbChannels == 0), status = STATUS_UNSUCCESSFUL, CopyFromRtPacketToOutputData_Exit);

    bool fedRtPacket = false;

    //
    // Every channel advances by the same number of whole USB frames, so RtPacketPosition stays frame aligned.
    //
    ULONG frames = length / (usbBytesPerSample * usbChannels);

    // A call never holds more than one packet boundary: a USB packet is 1/8 ms and Windows' packets are at least 1 ms.
    const ULONG blockAlign = Layout.BytesPerSample * rtPacketInfo->Channels;
    const ULONG positionInPacket = static_cast<ULONG>(rtPacketInfo->RtPacketPosition % rtPacketInfo->RtPacketSize);
    const LONG  packetNow = static_cast<LONG>(rtPacketInfo->RtPacketCurrentPacket);
    if (positionInPacket == 0)
    {
        rtPacketInfo->Missing = Ka6IsMissing(rtPacketInfo, packetNow);
    }
    const bool  missingNow = rtPacketInfo->Missing;
    const bool  stopping = rtPacketInfo->Stopping;
    const bool  crosses = positionInPacket + frames * blockAlign > rtPacketInfo->RtPacketSize;
    const bool  missingNext = crosses && Ka6IsMissing(rtPacketInfo, packetNow + 1);
    const ULONG gainBefore = rtPacketInfo->Gain;

    for (ULONG acxCh = 0; acxCh < rtPacketInfo->Channels; acxCh++)
    {
        bool  missing = missingNow;
        ULONG gain = gainBefore;
        LONG  held = (acxCh < ARRAYSIZE(rtPacketInfo->Held)) ? rtPacketInfo->Held[acxCh] : 0;
        bool  copySamples = ((acxCh + rtPacketInfo->UsbChannel) < m_audioIsochronousEngine->GetAudioStreamPropertySet().OutputProperty.UsbChannels);
        ULONG rtPacketIndex = (rtPacketInfo->RtPacketPosition / rtPacketInfo->RtPacketSize) % rtPacketInfo->RtPacketsCount;
        ULONG srcIndexInRtPacket = rtPacketInfo->RtPacketPosition % rtPacketInfo->RtPacketSize + acxCh * Layout.BytesPerSample;
        PBYTE srcData = (PBYTE)rtPacketInfo->RtPackets[rtPacketIndex];
        PBYTE dstData = (PBYTE)buffer;

        TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - acxCh, rtPacketIndex, srcIndexInRtPacket, %u, %u, %u", acxCh, rtPacketIndex, srcIndexInRtPacket);
        TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - dstData, buffer, length = %p, %p, %u", dstData, buffer, length);

        ULONG dstIndex = (acxCh + rtPacketInfo->UsbChannel) * usbBytesPerSample;
        for (ULONG frame = 0; frame < frames; frame++)
        {
            // TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - srcIndexInRtPacket, dstIndex = %u, %u", srcIndexInRtPacket, dstIndex);
            const bool inBounds = ((dstIndex + Layout.BytesPerSample) <= length) && ((srcIndexInRtPacket + Layout.BytesPerSample) <= rtPacketInfo->RtPacketSize);

            if (copySamples && inBounds)
            {
                PUCHAR          outSample = (PUCHAR)(dstData + dstIndex);
                volatile BYTE * wdmSample = (volatile BYTE *)(srcData + srcIndexInRtPacket);
                if (!missing)
                {
                    held = *((volatile LONG *)wdmSample);
                }
                if (missing || stopping)
                {
                    gain -= (gain != 0) ? 1 : 0;
                }
                else
                {
                    gain += (gain < KA6_FADE_FRAMES) ? 1 : 0;
                }
                const LONGLONG  windowsSample = (gain == KA6_FADE_FRAMES) ? held : (static_cast<LONGLONG>(held) * gain / KA6_FADE_FRAMES);
                LONGLONG        thisSample = (LONGLONG) * ((LONG *)outSample) + windowsSample;

                if (thisSample > 0x7fffffffLL)
                {
                    outSample[0] = 0xff;
                    outSample[1] = 0xff;
                    outSample[2] = 0xff;
                    outSample[3] = 0x7f;
                }
                else if (thisSample < -0x80000000LL)
                {
                    outSample[0] = 0x00;
                    outSample[1] = 0x00;
                    outSample[2] = 0x00;
                    outSample[3] = 0x80;
                }
                else
                {
                    outSample[0] = ((PUCHAR)(&thisSample))[0];
                    outSample[1] = ((PUCHAR)(&thisSample))[1];
                    outSample[2] = ((PUCHAR)(&thisSample))[2];
                    outSample[3] = ((PUCHAR)(&thisSample))[3];
                }
            }
            dstIndex += (usbBytesPerSample * usbChannels);
            srcIndexInRtPacket += Layout.BytesPerSample * rtPacketInfo->Channels;
            bytesCopiedDstData += Layout.BytesPerSample;
            bytesCopiedSrcData += Layout.BytesPerSample;
            if (srcIndexInRtPacket >= rtPacketInfo->RtPacketSize)
            {
                // {
                // 	CHAR outputString[100] = "";
                // 	sprintf_s(outputString, sizeof(outputString), "DumpByteArray rtPackets[%d]", rtPacketIndex);
                // 	DumpByteArray(outputString, (UCHAR*)rtPacketInfo->RtPackets[rtPacketIndex], rtPacketInfo->RtPacketSize);
                // }
                bytesCopiedUpToBoundary = totalProcessedBytesSoFar + bytesCopiedDstData;
                bytesCopiedSrcDataUpToBoundary = bytesCopiedSrcData;
                fedRtPacket = true;
                missing = missingNext;
                srcIndexInRtPacket = acxCh * Layout.BytesPerSample;
                rtPacketIndex++;
                rtPacketIndex %= rtPacketInfo->RtPacketsCount;
                srcData = ((PBYTE)rtPacketInfo->RtPackets[rtPacketIndex]);
                TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - acxCh, rtPacketIndex, srcIndexInRtPacket, %u, %u, %u", acxCh, rtPacketIndex, srcIndexInRtPacket);
            }
        }
        if (acxCh < ARRAYSIZE(rtPacketInfo->Held))
        {
            rtPacketInfo->Held[acxCh] = held;
        }
        rtPacketInfo->Gain = gain;
    }

    if (crosses)
    {
        rtPacketInfo->Missing = missingNext;
    }

    if (rtPacketInfo->LastPacketStartQpcPosition == 0)
    {
        ULONGLONG estimatedQPCPosition = transferObject->CalculateEstimatedQPCPosition(0);
        InterlockedExchange64((LONG64 *)&rtPacketInfo->LastPacketStartQpcPosition, estimatedQPCPosition);
    }

    if (fedRtPacket)
    {
        // Calculate the time when filling is completed in RtPacket.
        // The ratio used in the calculation is based on the amount of data transferred within this URB. For output, use DST.
        ULONGLONG estimatedQPCPosition = transferObject->CalculateEstimatedQPCPosition(bytesCopiedUpToBoundary);
        InterlockedExchange64((LONG64 *)&rtPacketInfo->RtPacketEstimatedPosition, rtPacketInfo->RtPacketPosition + bytesCopiedSrcDataUpToBoundary);

        // Passing the incremented value to AcxRtStreamNotifyPacketComplete will overwrite the waveform being transferred.
        ULONGLONG completedRtPacket = (ULONG)InterlockedIncrement((PLONG)&rtPacketInfo->RtPacketCurrentPacket) - 1;
        InterlockedExchange64((LONG64 *)&rtPacketInfo->LastPacketStartQpcPosition, estimatedQPCPosition);

        TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - index, completedRtPacket, estimatedQPCPosition, qpcPosition, PeriodQPCPosition, bytesCopiedUpToBoundary, TransferredBytesInThisIrp, RtPacketEstimatedPosition, bytesCopiedSrcDataUpToBoundary, %d, %llu, %llu, %llu, %llu, %u, %u, %llu, %u", transferObject->GetIndex(), completedRtPacket, estimatedQPCPosition, transferObject->GetQPCPosition(), transferObject->GetPeriodQPCPosition(), bytesCopiedUpToBoundary, transferObject->GetTransferredBytesInThisIrp(), rtPacketInfo->RtPacketEstimatedPosition, bytesCopiedSrcDataUpToBoundary);

        Ka6QueueNotification(rtPacketInfo, completedRtPacket, estimatedQPCPosition);
    }
    InterlockedAdd64((LONG64 *)&(rtPacketInfo->RtPacketPosition), bytesCopiedSrcData);

CopyFromRtPacketToOutputData_Exit:
    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Exit, RtPacketPosition, bytesCopiedSrcData, bytesCopiedUpToBoundary = %llu, %u, %u", rtPacketInfo->RtPacketPosition, bytesCopiedSrcData, bytesCopiedUpToBoundary);

    WdfWaitLockRelease(m_rtPacketLock);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
RtPacketObject::CopyToRtPacketFromInputData(
    ULONG            deviceIndex,
    PUCHAR           buffer,
    ULONG            length,
    ULONG            totalProcessedBytesSoFar,
    TransferObject * transferObject,
    ULONG            usbBytesPerSample,
    ULONG /* usbValidBitsPerSample */,
    ULONG usbChannels
)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG    bytesCopiedSrcData = 0;
    ULONG    bytesCopiedDstData = 0;
    ULONG    bytesCopiedDstDataUpToBoundary = 0;
    ULONG    bytesCopiedUpToBoundary = 0;

    PAGED_CODE();

    RETURN_NTSTATUS_IF_TRUE_ACTION(deviceIndex >= m_numOfInputDevices, status = STATUS_INVALID_PARAMETER, status);

    RT_PACKET_INFO * rtPacketInfo = &(m_inputRtPacketInfo[deviceIndex]);

    WdfWaitLockAcquire(m_rtPacketLock, nullptr);

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Entry, RtPacketPosition, rtPacketSize, rtPacketsCount = %llu, %u, %u", rtPacketInfo->RtPacketPosition, rtPacketInfo->RtPacketSize, rtPacketInfo->RtPacketsCount);

    ASSERT(buffer != nullptr);
    ASSERT(length != 0);
    ASSERT(transferObject != nullptr);
    ASSERT(m_deviceContext != nullptr);
    ASSERT(m_audioIsochronousEngine->GetCaptureStreamEngine(deviceIndex) != nullptr);
    ASSERT(transferObject->GetTransferredBytesInThisIrp() != 0);
    ASSERT(((rtPacketInfo->RtPackets == nullptr) && (rtPacketInfo->RtPacketsCount == 0) && (rtPacketInfo->RtPacketSize == 0)) || ((rtPacketInfo->RtPackets != nullptr) && (rtPacketInfo->RtPacketsCount != 0) && (rtPacketInfo->RtPacketSize != 0)));

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - TransferredBytesInThisIrp = %u", transferObject->GetTransferredBytesInThisIrp());
    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - m_inputRtPacketInfo[deviceIndex].rtPacketSize = %u", rtPacketInfo->RtPacketSize);

    IF_TRUE_ACTION_JUMP(buffer == nullptr, status = STATUS_INVALID_PARAMETER, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP(length == 0, status = STATUS_INVALID_PARAMETER, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP(transferObject == nullptr, status = STATUS_INVALID_PARAMETER, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP(m_deviceContext == nullptr, status = STATUS_UNSUCCESSFUL, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP(m_audioIsochronousEngine->GetCaptureStreamEngine(deviceIndex) == nullptr, status = STATUS_UNSUCCESSFUL, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP(transferObject->GetTransferredBytesInThisIrp() == 0, status = STATUS_UNSUCCESSFUL, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP((rtPacketInfo->RtPackets == nullptr) || (rtPacketInfo->RtPacketsCount == 0), status = STATUS_SUCCESS, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP(rtPacketInfo->RtPacketSize == 0, status = STATUS_UNSUCCESSFUL, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP(rtPacketInfo->Pause, status = STATUS_SUCCESS, CopyToRtPacketFromInputData_Exit);
    IF_TRUE_ACTION_JUMP((usbBytesPerSample != sizeof(LONG)) || (usbChannels == 0), status = STATUS_UNSUCCESSFUL, CopyToRtPacketFromInputData_Exit);

    bool filledRtPacket = false;

    //
    // Every channel advances by the same number of whole USB frames, so RtPacketPosition stays frame aligned.
    // A trailing partial frame from the device is dropped.
    //
    ULONG frames = length / (usbBytesPerSample * usbChannels);

    for (ULONG acxCh = 0; acxCh < rtPacketInfo->Channels; acxCh++)
    {
        bool  copySamples = ((acxCh + rtPacketInfo->UsbChannel) < m_audioIsochronousEngine->GetAudioStreamPropertySet().InputProperty.UsbChannels);
        ULONG rtPacketIndex = (rtPacketInfo->RtPacketPosition / rtPacketInfo->RtPacketSize) % rtPacketInfo->RtPacketsCount;
        ULONG dstIndexInRtPacket = rtPacketInfo->RtPacketPosition % rtPacketInfo->RtPacketSize + acxCh * Layout.BytesPerSample;
        PBYTE srcData = (PBYTE)buffer;
        PBYTE dstData = (PBYTE)rtPacketInfo->RtPackets[rtPacketIndex];

        TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - acxCh, rtPacketIndex, dstIndexInRtPacket, %u, %u, %u", acxCh, rtPacketIndex, dstIndexInRtPacket);
        TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - srcData, buffer, length = %p, %p, %u", srcData, buffer, length);

        ULONG srcIndex = (acxCh + rtPacketInfo->UsbChannel) * usbBytesPerSample;
        for (ULONG frame = 0; frame < frames; frame++)
        {
            // TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - dstIndexInRtPacket, dstIndex = %u, %u", dstIndexInRtPacket, srcIndex);
            const bool dstInBounds = (dstIndexInRtPacket + Layout.BytesPerSample) <= rtPacketInfo->RtPacketSize;
            const bool srcInBounds = (srcIndex + Layout.BytesPerSample) <= length;

            if (!dstInBounds)
            {
                // Skip a sample that would cross the end of the RT packet.
            }
            else if (copySamples && srcInBounds)
            {
                *((LONG *)(dstData + dstIndexInRtPacket)) = *((LONG *)(srcData + srcIndex));
            }
            else
            {
                *((LONG *)(dstData + dstIndexInRtPacket)) = 0;
            }
            srcIndex += (usbBytesPerSample * usbChannels);
            dstIndexInRtPacket += Layout.BytesPerSample * rtPacketInfo->Channels;
            bytesCopiedDstData += Layout.BytesPerSample;
            bytesCopiedSrcData += Layout.BytesPerSample;
            if (dstIndexInRtPacket >= rtPacketInfo->RtPacketSize)
            {
                bytesCopiedUpToBoundary = totalProcessedBytesSoFar + bytesCopiedSrcData;
                bytesCopiedDstDataUpToBoundary = bytesCopiedDstData;
                filledRtPacket = true;
                dstIndexInRtPacket = acxCh * Layout.BytesPerSample;
                rtPacketIndex++;
                rtPacketIndex %= rtPacketInfo->RtPacketsCount;
                dstData = ((PBYTE)rtPacketInfo->RtPackets[rtPacketIndex]);
                TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - acxCh, rtPacketIndex, dstIndexInRtPacket, %u, %u, %u", acxCh, rtPacketIndex, dstIndexInRtPacket);
            }
        }
    }

    if (rtPacketInfo->LastPacketStartQpcPosition == 0)
    {
        ULONGLONG estimatedQPCPosition = transferObject->CalculateEstimatedQPCPosition(0);
        InterlockedExchange64((LONG64 *)&rtPacketInfo->LastPacketStartQpcPosition, estimatedQPCPosition);
    }

    if (filledRtPacket)
    { // Calculate the time when filling is completed in RtPacket.
        // The ratio used in the calculation is based on the amount of data transferred within this URB. For input, use SRC.
        ULONGLONG estimatedQPCPosition = transferObject->CalculateEstimatedQPCPosition(bytesCopiedUpToBoundary);
        InterlockedExchange64((LONG64 *)&rtPacketInfo->RtPacketEstimatedPosition, rtPacketInfo->RtPacketPosition + bytesCopiedDstDataUpToBoundary);

        ULONGLONG completedRtPacket = (ULONG)InterlockedIncrement((PLONG)&rtPacketInfo->RtPacketCurrentPacket) - 1;
        InterlockedExchange64((LONG64 *)&rtPacketInfo->LastPacketStartQpcPosition, estimatedQPCPosition);

        TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - index, completedRtPacket, estimatedQPCPosition, qpcPosition, PeriodQPCPosition, bytesCopiedUpToBoundary, TransferredBytesInThisIrp, RtPacketEstimatedPosition, bytesCopiedDstDataUpToBoundary, %d, %llu, %llu, %llu, %llu, %u, %u, %llu, %u", transferObject->GetIndex(), completedRtPacket, estimatedQPCPosition, transferObject->GetQPCPosition(), transferObject->GetPeriodQPCPosition(), bytesCopiedUpToBoundary, transferObject->GetTransferredBytesInThisIrp(), rtPacketInfo->RtPacketEstimatedPosition, bytesCopiedDstDataUpToBoundary);

        Ka6QueueNotification(rtPacketInfo, completedRtPacket, estimatedQPCPosition);
    }
    InterlockedAdd64((LONG64 *)&(rtPacketInfo->RtPacketPosition), bytesCopiedDstData);

CopyToRtPacketFromInputData_Exit:
    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Exit, RtPacketPosition, bytesCopiedUpToBoundary, bytesCopiedDstData = %llu, %u, %u", rtPacketInfo->RtPacketPosition, bytesCopiedUpToBoundary, bytesCopiedDstData);

    WdfWaitLockRelease(m_rtPacketLock);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
RtPacketObject::GetCurrentPacket(
    bool   isInput,
    ULONG  deviceIndex,
    PULONG currentPacket
)
{

    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Entry");

    RETURN_NTSTATUS_IF_TRUE(deviceIndex >= (isInput ? m_numOfInputDevices : m_numOfOutputDevices), STATUS_INVALID_PARAMETER);

    if (isInput)
    {
        *currentPacket = (ULONG)InterlockedCompareExchange((LONG *)&m_inputRtPacketInfo[deviceIndex].RtPacketCurrentPacket, -1, -1);
    }
    else
    {
        *currentPacket = (ULONG)InterlockedCompareExchange((LONG *)&m_outputRtPacketInfo[deviceIndex].RtPacketCurrentPacket, -1, -1);

        // {
        // 	ULONG rtPacketIndex = 0;
        // 	CHAR outputString[100] = "";
        // 	sprintf_s(outputString, sizeof(outputString), "DumpByteArray SetRenderPacket rtPackets[%d]", rtPacketIndex);
        // 	DumpByteArray(outputString, (UCHAR*)m_outputRtPacketInfo[deviceIndex].rtPackets[rtPacketIndex], m_outputRtPacketInfo[deviceIndex].rtPacketSize);
        // }

        // {
        // 	ULONG rtPacketIndex = 1;
        // 	CHAR outputString[100] = "";
        // 	sprintf_s(outputString, sizeof(outputString), "DumpByteArray SetRenderPacket rtPackets[%d]", rtPacketIndex);
        // 	DumpByteArray(outputString, (UCHAR*)m_outputRtPacketInfo[deviceIndex].rtPackets[rtPacketIndex], m_outputRtPacketInfo[deviceIndex].rtPacketSize);
        // }
    }

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - deviceIndex, *currentPacket = %u, %u", deviceIndex, *currentPacket);
    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Exit");

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
RtPacketObject::ResetCurrentPacket(
    bool  isInput,
    ULONG deviceIndex
)
{

    NTSTATUS         status = STATUS_SUCCESS;
    RT_PACKET_INFO * rtPacketInfo = nullptr;
    ULONG            numOfDevices = 0;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry");

    if (isInput)
    {
        rtPacketInfo = m_inputRtPacketInfo;
        numOfDevices = m_numOfInputDevices;
    }
    else
    {
        rtPacketInfo = m_outputRtPacketInfo;
        numOfDevices = m_numOfOutputDevices;
    }
    RETURN_NTSTATUS_IF_TRUE(deviceIndex >= numOfDevices, STATUS_INVALID_PARAMETER);

    InterlockedExchange((PLONG)&rtPacketInfo[deviceIndex].RtPacketCurrentPacket, 0);
    InterlockedExchange(&rtPacketInfo[deviceIndex].LastWritten, -1);
    InterlockedExchange64((LONG64 *)&rtPacketInfo[deviceIndex].RtPacketPosition, 0);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Exit");

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
RtPacketObject::GetCapturePacket(
    ULONG      deviceIndex,
    PULONG     lastCapturePacket,
    PULONGLONG qpcPacketStart
)
{

    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Entry");

    RETURN_NTSTATUS_IF_TRUE(deviceIndex >= m_numOfInputDevices, STATUS_INVALID_PARAMETER);

    *lastCapturePacket = (ULONG)InterlockedCompareExchange((LONG *)&m_inputRtPacketInfo[deviceIndex].RtPacketCurrentPacket, -1, -1) - 1;
    *qpcPacketStart = InterlockedCompareExchange64((LONG64 *)&m_inputRtPacketInfo[deviceIndex].LastPacketStartQpcPosition, -1, -1);

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Exit");

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
RtPacketObject::GetPresentationPosition(
    bool       isInput,
    ULONG      deviceIndex,
    PULONGLONG positionInBlocks,
    PULONGLONG qpcPosition
)
{
    NTSTATUS         status = STATUS_SUCCESS;
    ULONGLONG        qpcPositionNow = KeQueryPerformanceCounter(nullptr).QuadPart;
    RT_PACKET_INFO * rtPacketInfo = nullptr;
    ULONG            numOfDevices;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Entry");

    if (isInput)
    {
        rtPacketInfo = m_inputRtPacketInfo;
        numOfDevices = m_numOfInputDevices;
    }
    else
    {
        rtPacketInfo = m_outputRtPacketInfo;
        numOfDevices = m_numOfOutputDevices;
    }

    RETURN_NTSTATUS_IF_TRUE(deviceIndex >= numOfDevices, STATUS_INVALID_PARAMETER);

    ULONG     blockAlign = (Layout.BytesPerSample * rtPacketInfo[deviceIndex].Channels);
    ULONGLONG rtPacketPosition = InterlockedCompareExchange64((LONG64 *)&rtPacketInfo[deviceIndex].RtPacketPosition, -1, -1);
    ULONGLONG lastPacketStartQpcPosition = InterlockedCompareExchange64((LONG64 *)&rtPacketInfo[deviceIndex].LastPacketStartQpcPosition, -1, -1);

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - channels, %u", rtPacketInfo[deviceIndex].Channels);

    RETURN_NTSTATUS_IF_TRUE(blockAlign == 0, STATUS_UNSUCCESSFUL);

    if (lastPacketStartQpcPosition != 0ULL)
    {
        *positionInBlocks = rtPacketPosition / blockAlign;
    }
    else
    {
        *positionInBlocks = 0ULL;
    }
    *qpcPosition = qpcPositionNow;

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, " - *qpcPosition, *positionInBlocks, rtPacketPosition, blockAlign = %llu, %llu, %llu, %u", *qpcPosition, *positionInBlocks, rtPacketPosition, blockAlign);

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DEVICE, "%!FUNC! Exit");

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
RtPacketObject::AssignDevices(
    ULONG numOfInputDevices,
    ULONG numOfOutputDevices
)
{
    NTSTATUS              status = STATUS_SUCCESS;
    RT_PACKET_INFO *      inputRtPacketInfo = nullptr;
    RT_PACKET_INFO *      outputRtPacketInfo = nullptr;
    WDFMEMORY             inputRtPacketInfoMemory = nullptr;
    WDFMEMORY             outputRtPacketInfoMemory = nullptr;
    WDF_OBJECT_ATTRIBUTES attributes;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%!FUNC! Entry");

    auto assignDevicesScope = wil::scope_exit([&]() {
        if (inputRtPacketInfoMemory != nullptr)
        {
            WdfObjectDelete(inputRtPacketInfoMemory);
            inputRtPacketInfoMemory = nullptr;
            inputRtPacketInfo = nullptr;
        }

        if (outputRtPacketInfoMemory != nullptr)
        {
            WdfObjectDelete(outputRtPacketInfoMemory);
            outputRtPacketInfoMemory = nullptr;
            outputRtPacketInfo = nullptr;
        }
    });

    if (numOfInputDevices != 0)
    {
        WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
        attributes.ParentObject = m_deviceContext->Device;

        RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, sizeof(RT_PACKET_INFO) * numOfInputDevices, &inputRtPacketInfoMemory, (PVOID *)&inputRtPacketInfo));
        RtlZeroMemory(inputRtPacketInfo, sizeof(RT_PACKET_INFO) * numOfInputDevices);
    }

    if (numOfOutputDevices != 0)
    {
        WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
        attributes.ParentObject = m_deviceContext->Device;

        RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, sizeof(RT_PACKET_INFO) * numOfOutputDevices, &outputRtPacketInfoMemory, (PVOID *)&outputRtPacketInfo));
        RtlZeroMemory(outputRtPacketInfo, sizeof(RT_PACKET_INFO) * numOfOutputDevices);
    }

    m_inputRtPacketInfo = inputRtPacketInfo;
    m_outputRtPacketInfo = outputRtPacketInfo;

    m_inputRtPacketInfoMemory = inputRtPacketInfoMemory;
    m_outputRtPacketInfoMemory = outputRtPacketInfoMemory;

    inputRtPacketInfo = outputRtPacketInfo = nullptr;
    inputRtPacketInfoMemory = outputRtPacketInfoMemory = nullptr;

    if ((m_numOfInputDevices == 0) && (numOfInputDevices != 0))
    {
        m_numOfInputDevices = numOfInputDevices;
    }

    if ((m_numOfOutputDevices == 0) && (numOfOutputDevices != 0))
    {
        m_numOfOutputDevices = numOfOutputDevices;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DRIVER, "%!FUNC! Exit %!STATUS!", status);

    return status;
}
