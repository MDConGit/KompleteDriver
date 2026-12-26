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

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = deviceContext->Device;
    status = WdfWaitLockCreate(&attributes, &m_rtPacketLock);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfWaitLockCreate failed %!STATUS!", status);
        m_rtPacketLock = nullptr;
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
RtPacketObject::~RtPacketObject()
{
    PAGED_CODE();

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
        InterlockedExchange64((LONG64 *)&rtPacketInfo[deviceIndex].LastPacketStartQpcPosition, 0);
    }
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
void RtPacketObject::ResetInternal(
    bool isInput
)
{
    ULONG numOfDevices = 0;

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
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::Pause(
    bool pauseInput,
    bool pauseOutput
)
{
    PAGED_CODE();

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
    // The copying relies on whole frames.
    RETURN_NTSTATUS_IF_TRUE((numOfChannelsPerDevice == 0) || (rtPacketSize == 0) || ((rtPacketSize % (numOfChannelsPerDevice * Layout.BytesPerSample)) != 0), STATUS_INVALID_PARAMETER);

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

// Whether there is audio to move between a USB packet and Windows' packets. The caller holds m_rtPacketLock.
_Use_decl_annotations_
PAGED_CODE_SEG
bool RtPacketObject::Ka6CanCopy(const RT_PACKET_INFO * rtPacketInfo, const UCHAR * buffer, TransferObject * transferObject, ULONG usbBytesPerSample, ULONG usbChannels)
{
    PAGED_CODE();

    return (buffer != nullptr) && (transferObject != nullptr) && (transferObject->GetTransferredBytesInThisIrp() != 0) && (rtPacketInfo->RtPackets != nullptr) && (rtPacketInfo->RtPacketsCount != 0) &&
           (rtPacketInfo->RtPacketSize != 0) && !rtPacketInfo->Pause && (usbBytesPerSample == sizeof(LONG)) && (rtPacketInfo->Channels <= ARRAYSIZE(rtPacketInfo->Held)) && (rtPacketInfo->UsbChannel + rtPacketInfo->Channels <= usbChannels);
}

// Moves the position on. boundaryBytes is how far into the USB packet one of Windows' packets was finished, or 0.
_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::Ka6Advance(RT_PACKET_INFO * rtPacketInfo, TransferObject * transferObject, ULONG totalProcessedBytesSoFar, ULONG boundaryBytes, ULONG copiedBytes)
{
    PAGED_CODE();

    if (rtPacketInfo->LastPacketStartQpcPosition == 0)
    {
        InterlockedExchange64((LONG64 *)&rtPacketInfo->LastPacketStartQpcPosition, transferObject->CalculateEstimatedQPCPosition(0));
    }
    if (boundaryBytes != 0)
    {
        const ULONGLONG qpcPosition = transferObject->CalculateEstimatedQPCPosition(totalProcessedBytesSoFar + boundaryBytes);

        // Passing the incremented value to AcxRtStreamNotifyPacketComplete will overwrite the waveform being transferred.
        const ULONGLONG completedRtPacket = (ULONG)InterlockedIncrement((PLONG)&rtPacketInfo->RtPacketCurrentPacket) - 1;
        InterlockedExchange64((LONG64 *)&rtPacketInfo->LastPacketStartQpcPosition, qpcPosition);

        Ka6QueueNotification(rtPacketInfo, completedRtPacket, qpcPosition);
    }
    InterlockedAdd64((LONG64 *)&(rtPacketInfo->RtPacketPosition), copiedBytes);
}

// Adds one channel of Windows' audio to the output. Fades out while the audio is missing or the stream stops, and back in afterwards.
_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::Ka6AddSamples(LONG * out, ULONG outStep, const volatile LONG * in, ULONG inStep, ULONG frames, bool missing, bool silence, ULONG & gain, LONG & held)
{
    PAGED_CODE();

    auto add = [](LONG & sample, LONGLONG more) {
        sample = static_cast<LONG>(max(min(sample + more, 0x7fffffffLL), -0x80000000LL));
    };

    if (!silence && (gain == KA6_FADE_FRAMES))
    {
        for (ULONG frame = 0; frame < frames; ++frame, out += outStep, in += inStep)
        {
            held = *in;
            add(*out, held);
        }
        return;
    }
    for (ULONG frame = 0; frame < frames; ++frame, out += outStep, in += inStep)
    {
        if (!missing)
        {
            held = *in;
        }
        if (silence)
        {
            gain -= (gain != 0) ? 1 : 0;
        }
        else
        {
            gain += (gain < KA6_FADE_FRAMES) ? 1 : 0;
        }
        add(*out, static_cast<LONGLONG>(held) * gain / KA6_FADE_FRAMES);
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::CopyFromRtPacketToOutputData(
    ULONG            deviceIndex,
    PUCHAR           buffer,
    ULONG            length,
    ULONG            totalProcessedBytesSoFar,
    TransferObject * transferObject,
    ULONG            usbBytesPerSample,
    ULONG            usbChannels
)
{
    PAGED_CODE();

    if (deviceIndex >= m_numOfOutputDevices)
    {
        return;
    }
    RT_PACKET_INFO * rtPacketInfo = &(m_outputRtPacketInfo[deviceIndex]);

    WdfWaitLockAcquire(m_rtPacketLock, nullptr);
    if (Ka6CanCopy(rtPacketInfo, buffer, transferObject, usbBytesPerSample, usbChannels))
    {
        const ULONG usbBlock = usbBytesPerSample * usbChannels;
        const ULONG blockAlign = Layout.BytesPerSample * rtPacketInfo->Channels;
        const ULONG framesPerPacket = rtPacketInfo->RtPacketSize / blockAlign;
        const ULONG frames = length / usbBlock;
        const bool  stopping = rtPacketInfo->Stopping;
        ULONG       packet = static_cast<ULONG>(rtPacketInfo->RtPacketPosition / rtPacketInfo->RtPacketSize);
        ULONG       frameInPacket = static_cast<ULONG>(rtPacketInfo->RtPacketPosition % rtPacketInfo->RtPacketSize) / blockAlign;
        ULONG       boundaryBytes = 0;
        LONG        packetNow = static_cast<LONG>(rtPacketInfo->RtPacketCurrentPacket);

        for (ULONG done = 0; done < frames;)
        {
            if (frameInPacket == 0)
            {
                rtPacketInfo->Missing = Ka6IsMissing(rtPacketInfo, packetNow);
            }
            const ULONG           run = min(frames - done, framesPerPacket - frameInPacket);
            const volatile LONG * in = static_cast<const LONG *>(rtPacketInfo->RtPackets[packet % rtPacketInfo->RtPacketsCount]) + frameInPacket * rtPacketInfo->Channels;
            LONG *                out = reinterpret_cast<LONG *>(buffer + done * usbBlock) + rtPacketInfo->UsbChannel;
            const ULONG           gainBefore = rtPacketInfo->Gain;

            for (ULONG channel = 0; channel < rtPacketInfo->Channels; ++channel)
            {
                rtPacketInfo->Gain = gainBefore; // every channel fades alike
                Ka6AddSamples(out + channel, usbChannels, in + channel, rtPacketInfo->Channels, run, rtPacketInfo->Missing, rtPacketInfo->Missing || stopping, rtPacketInfo->Gain, rtPacketInfo->Held[channel]);
            }

            done += run;
            frameInPacket += run;
            if (frameInPacket == framesPerPacket)
            {
                boundaryBytes = done * usbBlock;
                frameInPacket = 0;
                ++packet;
                ++packetNow;
            }
        }
        Ka6Advance(rtPacketInfo, transferObject, totalProcessedBytesSoFar, boundaryBytes, frames * blockAlign);
    }
    WdfWaitLockRelease(m_rtPacketLock);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void RtPacketObject::CopyToRtPacketFromInputData(
    ULONG            deviceIndex,
    PUCHAR           buffer,
    ULONG            length,
    ULONG            totalProcessedBytesSoFar,
    TransferObject * transferObject,
    ULONG            usbBytesPerSample,
    ULONG            usbChannels
)
{
    PAGED_CODE();

    if (deviceIndex >= m_numOfInputDevices)
    {
        return;
    }
    RT_PACKET_INFO * rtPacketInfo = &(m_inputRtPacketInfo[deviceIndex]);

    WdfWaitLockAcquire(m_rtPacketLock, nullptr);
    if (Ka6CanCopy(rtPacketInfo, buffer, transferObject, usbBytesPerSample, usbChannels))
    {
        const ULONG usbBlock = usbBytesPerSample * usbChannels;
        const ULONG blockAlign = Layout.BytesPerSample * rtPacketInfo->Channels;
        const ULONG framesPerPacket = rtPacketInfo->RtPacketSize / blockAlign;
        const ULONG frames = length / usbBlock; // a trailing partial frame from the device is dropped
        ULONG       packet = static_cast<ULONG>(rtPacketInfo->RtPacketPosition / rtPacketInfo->RtPacketSize);
        ULONG       frameInPacket = static_cast<ULONG>(rtPacketInfo->RtPacketPosition % rtPacketInfo->RtPacketSize) / blockAlign;
        ULONG       boundaryBytes = 0;

        for (ULONG done = 0; done < frames;)
        {
            const ULONG  run = min(frames - done, framesPerPacket - frameInPacket);
            const LONG * in = reinterpret_cast<const LONG *>(buffer + done * usbBlock) + rtPacketInfo->UsbChannel;
            LONG *       out = static_cast<LONG *>(rtPacketInfo->RtPackets[packet % rtPacketInfo->RtPacketsCount]) + frameInPacket * rtPacketInfo->Channels;

            for (ULONG frame = 0; frame < run; ++frame, in += usbChannels, out += rtPacketInfo->Channels)
            {
                for (ULONG channel = 0; channel < rtPacketInfo->Channels; ++channel)
                {
                    out[channel] = in[channel];
                }
            }

            done += run;
            frameInPacket += run;
            if (frameInPacket == framesPerPacket)
            {
                boundaryBytes = done * usbBlock;
                frameInPacket = 0;
                ++packet;
            }
        }
        Ka6Advance(rtPacketInfo, transferObject, totalProcessedBytesSoFar, boundaryBytes, frames * blockAlign);
    }
    WdfWaitLockRelease(m_rtPacketLock);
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

    RETURN_NTSTATUS_IF_TRUE(deviceIndex >= (isInput ? m_numOfInputDevices : m_numOfOutputDevices), STATUS_INVALID_PARAMETER);

    if (isInput)
    {
        *currentPacket = (ULONG)InterlockedCompareExchange((LONG *)&m_inputRtPacketInfo[deviceIndex].RtPacketCurrentPacket, -1, -1);
    }
    else
    {
        *currentPacket = (ULONG)InterlockedCompareExchange((LONG *)&m_outputRtPacketInfo[deviceIndex].RtPacketCurrentPacket, -1, -1);
    }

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

    RETURN_NTSTATUS_IF_TRUE(deviceIndex >= m_numOfInputDevices, STATUS_INVALID_PARAMETER);

    *lastCapturePacket = (ULONG)InterlockedCompareExchange((LONG *)&m_inputRtPacketInfo[deviceIndex].RtPacketCurrentPacket, -1, -1) - 1;
    *qpcPacketStart = InterlockedCompareExchange64((LONG64 *)&m_inputRtPacketInfo[deviceIndex].LastPacketStartQpcPosition, -1, -1);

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
