// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// One Windows stream: a program, or the Windows mixer, playing to or recording from a stereo pair.

#include "Driver.h"
#include "Device.h"
#include "USBAudio.h"
#include "StreamEngine.h"
#include "Common.h"
#include "CircuitHelper.h"
#include "AudioIsochronousEngine.h"

#ifndef __INTELLISENSE__
#include "StreamEngine.tmh"
#endif

//
//  Global variables
//

//
//  Local function prototypes
//
EXTERN_C_START
EXTERN_C_END

_Use_decl_annotations_
PAGED_CODE_SEG
CStreamEngine::CStreamEngine(
    bool                     isInput,
    AudioIsochronousEngine * audioIsochronousEngine,
    ACXSTREAM                stream,
    ACXDATAFORMAT            streamFormat,
    ULONG                    deviceIndex,
    ULONG                    channel,
    ULONG                    channels
)
    : m_input(isInput), m_audioIsochronousEngine(audioIsochronousEngine), m_stream(stream), m_streamFormat(streamFormat), m_deviceIndex(deviceIndex), m_channel(channel), m_channels(channels)
{
    PAGED_CODE();

    m_audioIsochronousEngine->AddRef();

    // The packet position of this stream's endpoint is reset when the stream registers its packets
    // (RtPacketObject::SetRtPackets). Another stream may still be running on the endpoint here.
}

_Use_decl_annotations_
PAGED_CODE_SEG
CStreamEngine::~CStreamEngine()
{
    PAGED_CODE();

    m_audioIsochronousEngine->Release();
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::AllocateRtPackets(
    ULONG           PacketCount,
    ULONG           PacketSize,
    PACX_RTPACKET * Packets
)
{
    NTSTATUS      status = STATUS_SUCCESS;
    PACX_RTPACKET packets = nullptr;
    PVOID         packetBuffer = nullptr;
    ULONG         i;
    ULONG         packetAllocSizeInPages = 0;
    ULONG         packetAllocSizeInBytes = 0;
    ULONG         firstPacketOffset = 0;
    size_t        packetsSize = 0;

    PAGED_CODE();

    if (PacketCount > MAX_PACKET_COUNT)
    {
        ASSERT(FALSE);
        status = STATUS_INVALID_PARAMETER;
        goto exit;
    }

    status = RtlSizeTMult(PacketCount, sizeof(ACX_RTPACKET), &packetsSize);
    if (!NT_SUCCESS(status))
    {
        ASSERT(FALSE);
        goto exit;
    }

    packets = (PACX_RTPACKET) new (POOL_FLAG_NON_PAGED, DRIVER_TAG) ACX_RTPACKET[PacketCount];
    if (!packets)
    {
        status = STATUS_NO_MEMORY;
        ASSERT(FALSE);
        goto exit;
    }

    //
    // We need to allocate page-aligned buffers, to ensure no kernel memory leaks
    // to user space. Round up the packet size to page aligned, then calculate
    // the first packet's buffer offset so packet 0 ends on a page boundary and
    // packet 1 begins on a page boundary.
    //
    status = RtlULongAdd(PacketSize, PAGE_SIZE - 1, &packetAllocSizeInPages);
    if (!NT_SUCCESS(status))
    {
        ASSERT(FALSE);
        goto exit;
    }
    packetAllocSizeInPages = packetAllocSizeInPages / PAGE_SIZE;
    packetAllocSizeInBytes = PAGE_SIZE * packetAllocSizeInPages;
    firstPacketOffset = packetAllocSizeInBytes - PacketSize;

    for (i = 0; i < PacketCount; ++i)
    {
        PMDL pMdl = nullptr;

        ACX_RTPACKET_INIT(&packets[i]);

        packetBuffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, packetAllocSizeInBytes, DRIVER_TAG);
        if (packetBuffer == nullptr)
        {
            status = STATUS_NO_MEMORY;
            goto exit;
        }

        pMdl = IoAllocateMdl(packetBuffer, packetAllocSizeInBytes, FALSE, TRUE, nullptr);
        if (pMdl == nullptr)
        {
            status = STATUS_NO_MEMORY;
            goto exit;
        }

        MmBuildMdlForNonPagedPool(pMdl);

        WDF_MEMORY_DESCRIPTOR_INIT_MDL(&(packets[i].RtPacketBuffer), pMdl, packetAllocSizeInBytes);

        packets[i].RtPacketSize = PacketSize;
        if (i == 0)
        {
            packets[i].RtPacketOffset = firstPacketOffset;
            m_packetTopAddresses[i] = ((UCHAR *)packetBuffer) + firstPacketOffset;
        }
        else
        {
            packets[i].RtPacketOffset = 0;
            m_packetTopAddresses[i] = packetBuffer;
        }
        m_packets[i] = packetBuffer;

        packetBuffer = nullptr;
    }

    status = m_audioIsochronousEngine->StreamSetRtPackets(m_input, m_deviceIndex, m_packetTopAddresses, PacketCount, PacketSize, m_channel, m_channels);
    IF_FAILED_JUMP(status, exit);

    *Packets = packets;
    packets = nullptr;

exit:
    if (packetBuffer)
    {
        ExFreePoolWithTag(packetBuffer, DRIVER_TAG);
    }
    if (packets)
    {
        FreeRtPackets(packets, PacketCount);
    }
    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
VOID CStreamEngine::FreeRtPackets(
    PACX_RTPACKET Packets,
    ULONG         PacketCount
)
{
    ULONG i;
    PVOID buffer;

    PAGED_CODE();

    m_audioIsochronousEngine->StreamUnsetRtPackets(m_input, m_deviceIndex, m_packetTopAddresses);

    for (i = 0; i < PacketCount; ++i)
    {
        if (Packets[i].RtPacketBuffer.u.MdlType.Mdl)
        {
            buffer = MmGetMdlVirtualAddress(Packets[i].RtPacketBuffer.u.MdlType.Mdl);
            IoFreeMdl(Packets[i].RtPacketBuffer.u.MdlType.Mdl);
            ExFreePool(buffer);
        }
    }

    delete[] Packets;
    Packets = nullptr;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::PrepareHardware()
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    auto prepareHardwareScope = wil::scope_exit([&]() {
        if (!NT_SUCCESS(status))
        {
            m_audioIsochronousEngine->StreamReleaseHardware(m_input, m_deviceIndex, this);
        }
    });

    if (m_currentState == AcxStreamStateStop)
    {
        m_currentState = AcxStreamStatePause;
    }
    RETURN_NTSTATUS_IF_TRUE_ACTION(m_currentState != AcxStreamStatePause, status = STATUS_INVALID_STATE_TRANSITION, status);

    status = m_audioIsochronousEngine->StreamPrepareHardware(m_input, m_deviceIndex, this);
    RETURN_NTSTATUS_IF_FAILED(status);

    //
    // Apply the stream data format to the device here, not in Run().
    //
    // - When the user changes the Default Format in the Sound control panel
    //   and presses Apply, only EvtAcxStreamPrepareHardware is called
    //   (EvtAcxStreamRun is not). Applying the format here updates the device
    //   at that point, and the other pins sharing the device are notified via
    //   AcxPinNotifyDataFormatChange.
    // - Some devices mute their output for several seconds after a sample
    //   rate change. Deferring the change to Run() would mute the beginning
    //   of playback.
    //
    // StreamSetDataFormat() does not reconfigure the shared device if the
    // requested format already matches the current device format; it only
    // updates the per-direction RT packet format. While ASIO owns the device,
    // a different format is rejected with STATUS_NOT_SUPPORTED. StreamRun()
    // verifies that the device format still matches this stream's format
    // before starting.
    //
    status = m_audioIsochronousEngine->StreamSetDataFormat(m_input, m_deviceIndex, m_streamFormat);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::ReleaseHardware()
{
    PAGED_CODE();

    m_audioIsochronousEngine->StreamResetCurrentPacket(m_input, m_deviceIndex);
    m_audioIsochronousEngine->StreamReleaseHardware(m_input, m_deviceIndex, this);
    m_currentState = AcxStreamStateStop;

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::Pause()
{
    NTSTATUS status = STATUS_UNSUCCESSFUL;

    PAGED_CODE();

    if (m_currentState == AcxStreamStatePause)
    {
        // Nothing to do.
        status = STATUS_SUCCESS;
        goto exit;
    }

    if (m_currentState != AcxStreamStateRun)
    {
        // Error out.
        status = STATUS_INVALID_STATE_TRANSITION;
        goto exit;
    }

    if (!m_input)
    {
        m_audioIsochronousEngine->Ka6StreamFade(m_deviceIndex, true);
    }

    m_currentState = AcxStreamStatePause;

    status = m_audioIsochronousEngine->StreamPause(m_input, m_deviceIndex);

exit:
    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::Run()
{
    NTSTATUS status = STATUS_UNSUCCESSFUL;

    PAGED_CODE();

    if (m_currentState == AcxStreamStateRun)
    {
        // Nothing to do.
        status = STATUS_SUCCESS;
        goto exit;
    }

    if (m_currentState != AcxStreamStatePause)
    {
        status = STATUS_INVALID_STATE_TRANSITION;
        goto exit;
    }

    if (!m_input)
    {
        m_audioIsochronousEngine->Ka6StreamFade(m_deviceIndex, false);
    }
    status = m_audioIsochronousEngine->StreamRun(m_input, m_deviceIndex, m_streamFormat);
    IF_FAILED_JUMP(status, exit);

    m_currentState = AcxStreamStateRun;
    status = STATUS_SUCCESS;

exit:
    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::GetPresentationPosition(
    PULONGLONG PositionInBlocks,
    PULONGLONG QPCPosition
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    if (m_currentState == AcxStreamStateRun)
    {
        status = m_audioIsochronousEngine->StreamGetPresentationPosition(m_input, m_deviceIndex, PositionInBlocks, QPCPosition);
    }
    else
    {
        *PositionInBlocks = 0;
        *QPCPosition = KeQueryPerformanceCounter(nullptr).QuadPart;
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::GetHWLatency(
    ULONG * FifoSize,
    ULONG * Delay
)
{
    PAGED_CODE();

    // Do not report the real delay here. Windows then refuses small blocks for the outputs: with the true 1.65 ms the smallest it
    // took was 2.2 ms instead of 1 ms, and every program fell back to 10 ms.
    *FifoSize = 128;
    *Delay = 0;

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::GetCurrentPacket(
    PULONG CurrentPacket
)
{
    PAGED_CODE();

    return m_audioIsochronousEngine->StreamGetCurrentPacket(m_input, m_deviceIndex, CurrentPacket);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::SetRenderPacket(
    ULONG Packet,
    ULONG Flags,
    ULONG EosPacketLength
)
{
    ULONG currentPacket = 0;

    PAGED_CODE();

    const NTSTATUS status = m_audioIsochronousEngine->StreamGetCurrentPacket(m_input, m_deviceIndex, &currentPacket);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    m_audioIsochronousEngine->Ka6StreamSetWrittenPacket(m_deviceIndex, Packet, Flags, EosPacketLength);

    // Not logged as errors: Windows expects these answers.
    if (Packet <= currentPacket)
    {
        return STATUS_DATA_LATE_ERROR;
    }
    if (Packet > currentPacket + 1)
    {
        return STATUS_DATA_OVERRUN;
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
CStreamEngine::GetCapturePacket(
    ULONG *     LastCapturePacket,
    ULONGLONG * QPCPacketStart,
    BOOLEAN *   MoreData
)
{
    PAGED_CODE();

    *MoreData = FALSE;

    return m_audioIsochronousEngine->StreamGetCapturePacket(m_deviceIndex, LastCapturePacket, QPCPacketStart);
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
ACXSTREAM
CStreamEngine::GetACXStream()
{
    return m_stream;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ACX_STREAM_STATE
CStreamEngine::GetCurrentState()
{
    PAGED_CODE();
    return m_currentState;
}

// The functions Windows calls. Each one passes the call on to the stream's object.

NONPAGED_CODE_SEG
VOID EvtStreamDestroy(
    _In_ WDFOBJECT Object
)
{
    PSTREAMENGINE_CONTEXT context = GetStreamEngineContext(Object);

    delete context->StreamEngine;
    context->StreamEngine = nullptr;
}

PAGED_CODE_SEG
NTSTATUS EvtStreamGetHwLatency(
    _In_ ACXSTREAM Stream,
    _Out_ ULONG * FifoSize,
    _Out_ ULONG * Delay
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->GetHWLatency(FifoSize, Delay);
}

PAGED_CODE_SEG
NTSTATUS EvtStreamAllocateRtPackets(
    _In_ ACXSTREAM Stream,
    _In_ ULONG PacketCount,
    _In_ ULONG PacketSize,
    _Out_ PACX_RTPACKET * Packets
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->AllocateRtPackets(PacketCount, PacketSize, Packets);
}

PAGED_CODE_SEG
VOID EvtStreamFreeRtPackets(
    _In_ ACXSTREAM Stream,
    _In_ PACX_RTPACKET Packets,
    _In_ ULONG PacketCount
)
{
    PAGED_CODE();

    GetStreamEngineContext(Stream)->StreamEngine->FreeRtPackets(Packets, PacketCount);
}

PAGED_CODE_SEG
NTSTATUS EvtStreamPrepareHardware(
    _In_ ACXSTREAM Stream
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->PrepareHardware();
}

PAGED_CODE_SEG
NTSTATUS EvtStreamReleaseHardware(
    _In_ ACXSTREAM Stream
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->ReleaseHardware();
}

PAGED_CODE_SEG
NTSTATUS EvtStreamRun(
    _In_ ACXSTREAM Stream
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->Run();
}

PAGED_CODE_SEG
NTSTATUS EvtStreamPause(
    _In_ ACXSTREAM Stream
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->Pause();
}

PAGED_CODE_SEG
NTSTATUS EvtStreamGetCurrentPacket(
    _In_ ACXSTREAM Stream,
    _Out_ PULONG CurrentPacket
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->GetCurrentPacket(CurrentPacket);
}

PAGED_CODE_SEG
NTSTATUS EvtStreamGetPresentationPosition(
    _In_ ACXSTREAM Stream,
    _Out_ PULONGLONG PositionInBlocks,
    _Out_ PULONGLONG QPCPosition
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->GetPresentationPosition(PositionInBlocks, QPCPosition);
}

PAGED_CODE_SEG
NTSTATUS EvtStreamSetRenderPacket(
    _In_ ACXSTREAM Stream,
    _In_ ULONG Packet,
    _In_ ULONG Flags,
    _In_ ULONG EosPacketLength
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->SetRenderPacket(Packet, Flags, EosPacketLength);
}

PAGED_CODE_SEG
NTSTATUS EvtStreamGetCapturePacket(
    _In_ ACXSTREAM Stream,
    _Out_ ULONG * LastCapturePacket,
    _Out_ ULONGLONG * QPCPacketStart,
    _Out_ BOOLEAN * MoreData
)
{
    PAGED_CODE();

    return GetStreamEngineContext(Stream)->StreamEngine->GetCapturePacket(LastCapturePacket, QPCPacketStart, MoreData);
}
