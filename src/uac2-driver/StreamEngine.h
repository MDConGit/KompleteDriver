// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

#ifndef _STREAMENGINE_H_
#define _STREAMENGINE_H_

#include <windef.h>
#include "Public.h"
#include "Private.h"
#include "device.h"

#define MAX_PACKET_COUNT  2

class AudioIsochronousEngine;

EXTERN_C_START

NONPAGED_CODE_SEG
VOID EvtStreamDestroy(
    _In_ WDFOBJECT Object
);

PAGED_CODE_SEG
NTSTATUS EvtStreamGetHwLatency(
    _In_ ACXSTREAM Stream,
    _Out_ ULONG * FifoSize,
    _Out_ ULONG * Delay
);

PAGED_CODE_SEG
NTSTATUS EvtStreamAllocateRtPackets(
    _In_ ACXSTREAM Stream,
    _In_ ULONG PacketCount,
    _In_ ULONG PacketSize,
    _Out_ PACX_RTPACKET * Packets
);

PAGED_CODE_SEG
VOID EvtStreamFreeRtPackets(
    _In_ ACXSTREAM Stream,
    _In_ PACX_RTPACKET Packets,
    _In_ ULONG PacketCount
);

PAGED_CODE_SEG
NTSTATUS EvtStreamPrepareHardware(
    _In_ ACXSTREAM Stream
);

PAGED_CODE_SEG
NTSTATUS EvtStreamReleaseHardware(
    _In_ ACXSTREAM Stream
);

PAGED_CODE_SEG
NTSTATUS EvtStreamRun(
    _In_ ACXSTREAM Stream
);

PAGED_CODE_SEG
NTSTATUS EvtStreamPause(
    _In_ ACXSTREAM Stream
);

PAGED_CODE_SEG
NTSTATUS EvtStreamGetCurrentPacket(
    _In_ ACXSTREAM Stream,
    _Out_ PULONG CurrentPacket
);

PAGED_CODE_SEG
NTSTATUS EvtStreamGetPresentationPosition(
    _In_ ACXSTREAM Stream,
    _Out_ PULONGLONG PositionInBlocks,
    _Out_ PULONGLONG QPCPosition
);

PAGED_CODE_SEG
NTSTATUS EvtStreamSetRenderPacket(
    _In_ ACXSTREAM Stream,
    _In_ ULONG Packet,
    _In_ ULONG Flags,
    _In_ ULONG EosPacketLength
);

PAGED_CODE_SEG
NTSTATUS EvtStreamGetCapturePacket(
    _In_ ACXSTREAM Stream,
    _Out_ ULONG * LastCapturePacket,
    _Out_ ULONGLONG * QPCPacketStart,
    _Out_ BOOLEAN * MoreData
);

EXTERN_C_END

class CStreamEngine
{
  public:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    AllocateRtPackets(
        _In_ ULONG            PacketCount,
        _In_ ULONG            PacketSize,
        _Out_ PACX_RTPACKET * Packets
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    VOID
    FreeRtPackets(
        _Frees_ptr_ _Pre_readable_size_(PacketCount * sizeof(ACX_RTPACKET)) PACX_RTPACKET Packets,
        _In_ ULONG                                                                        PacketCount
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    PrepareHardware();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    ReleaseHardware();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    Run();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    Pause();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetPresentationPosition(
        _Out_ PULONGLONG PositionInBlocks,
        _Out_ PULONGLONG QPCPosition
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetCurrentPacket(
        _Out_ PULONG CurrentPacket
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetHWLatency(
        _Out_ ULONG * FifoSize,
        _Out_ ULONG * Delay
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    CStreamEngine(
        _In_ bool                     isInput,
        _In_ AudioIsochronousEngine * audioIsochronousEngine,
        _In_ ACXSTREAM                stream,
        _In_ ACXDATAFORMAT            streamFormat,
        _In_ ULONG                    deviceIndex,
        _In_ ULONG                    channel, // the first one
        _In_ ULONG                    channels
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    SetRenderPacket(
        _In_ ULONG Packet,
        _In_ ULONG Flags,
        _In_ ULONG EosPacketLength
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetCapturePacket(
        _Out_ ULONG *     LastCapturePacket,
        _Out_ ULONGLONG * QPCPacketStart,
        _Out_ BOOLEAN *   MoreData
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ~CStreamEngine();

    __drv_maxIRQL(PASSIVE_LEVEL)
    NONPAGED_CODE_SEG
    ACXSTREAM
    GetACXStream();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ACX_STREAM_STATE
    GetCurrentState();

  private:
    const bool               m_input;
    AudioIsochronousEngine * m_audioIsochronousEngine;
    PVOID                    m_packets[MAX_PACKET_COUNT]{};
    PVOID                    m_packetTopAddresses[MAX_PACKET_COUNT]{};
    ACX_STREAM_STATE         m_currentState{AcxStreamStateStop};
    ACXSTREAM                m_stream;
    ACXDATAFORMAT            m_streamFormat;
    const ULONG              m_deviceIndex;
    const ULONG              m_channel;
    const ULONG              m_channels;
};

#endif // #ifndef _STREAMENGINE_H_
