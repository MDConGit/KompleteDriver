// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    RtPacketObject.h

Abstract:

    Define a class to handle RtPacket processing.

Environment:

    Kernel-mode Driver Framework

--*/

#ifndef _RTPACKETOBJECT_H_
#define _RTPACKETOBJECT_H_

#include <acx.h>

class ContiguousMemory;
class TransferObject;
class AudioIsochronousEngine;

class RtPacketObject
{
  public:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    RtPacketObject(
        _In_ PDEVICE_CONTEXT          deviceContext,
        _In_ AudioIsochronousEngine * audioIsochronousEngine
    );

    virtual __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ~RtPacketObject();

    __drv_maxIRQL(PASSIVE_LEVEL)
    NONPAGED_CODE_SEG
    void ResetInternal(
        _In_ bool  isInput,
        _In_ ULONG deviceIndex
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    NONPAGED_CODE_SEG
    void ResetInternal(
        _In_ bool isInput
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Pause(
        _In_ bool pauseInput,
        _In_ bool pauseOutput
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    NONPAGED_CODE_SEG
    void Resume(
        _In_ bool  isInput,
        _In_ ULONG deviceIndex
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void FeedOutputWriteBytes(
        _In_ ULONG ulByteCount
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    SetRtPackets(
        _In_ bool                                                                   isInput,
        _In_ ULONG                                                                  deviceIndex,
        _Inout_updates_(rtPacketsCount) _Inout_updates_bytes_(rtPacketSize) PVOID * rtPackets,
        _In_ ULONG                                                                  rtPacketsCount,
        _In_ ULONG                                                                  rtPacketSize,
        _In_ ULONG                                                                  channel,
        _In_ ULONG                                                                  numOfChannelsPerDevice
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void UnsetRtPackets(
        _In_ bool    Input,
        _In_ ULONG   deviceIndex,
        _In_ PVOID * rtPackets
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void
    CopyFromRtPacketToOutputData(
        _In_ ULONG                           deviceIndex,
        _Inout_updates_bytes_(length) PUCHAR buffer,
        _In_ ULONG                           length,
        _In_ ULONG                           totalProcessedBytesSoFar,
        _In_ TransferObject *                transferObject,
        _In_ ULONG                           usbBytesPerSample,
        _In_ ULONG                           usbChannels
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void
    CopyToRtPacketFromInputData(
        _In_ ULONG                      deviceIndex,
        _In_reads_bytes_(length) PUCHAR buffer,
        _In_ ULONG                      length,
        _In_ ULONG                      totalProcessedBytesSoFar,
        _In_ TransferObject *           transferObject,
        _In_ ULONG                      usbBytesPerSample,
        _In_ ULONG                      usbChannels
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetCurrentPacket(
        _In_ bool    isInput,
        _In_ ULONG   deviceIndex,
        _Out_ PULONG currentPacket
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    ResetCurrentPacket(
        _In_ bool  isInput,
        _In_ ULONG deviceIndex
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetCapturePacket(
        _In_ ULONG       deviceIndex,
        _Out_ PULONG     lastCapturePacket,
        _Out_ PULONGLONG qpcPacketStart
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetPresentationPosition(
        _In_ bool        isInput,
        _In_ ULONG       deviceIndex,
        _Out_ PULONGLONG positionInBlocks,
        _Out_ PULONGLONG qpcPosition
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    AssignDevices(
        _In_ ULONG numOfInputDevices,
        _In_ ULONG numOfOutputDevices
    );

    static __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    RtPacketObject * Create(
        _In_ PDEVICE_CONTEXT          deviceContext,
        _In_ AudioIsochronousEngine * audioIsochronousEngine
    );

    // Tells Windows which packets were finished since the last call. That can wake its mixer in our place, so call it when the
    // audio of this round is written. The caller holds the stream engine lock.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6SendNotifications();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6SetWrittenPacket(_In_ ULONG deviceIndex, _In_ ULONG packet, _In_ ULONG flags, _In_ ULONG endLength);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6SetStopping(_In_ ULONG deviceIndex, _In_ bool stopping);

  private:
    static constexpr ULONG KA6_MAX_NOTIFICATIONS = 8;
    static constexpr ULONG KA6_FADE_FRAMES = 96;

    typedef struct _RT_PACKET_INFO
    {
        PVOID *   RtPackets{nullptr}; // This is retained regardless of Run/Stop.
        ULONG     RtPacketsCount{0};  // This is retained regardless of Run/Stop.
        ULONG     RtPacketSize{0};    // This is retained regardless of Run/Stop.
        ULONGLONG RtPacketPosition{0ULL};
        ULONG     RtPacketCurrentPacket{0};
        ULONGLONG LastPacketStartQpcPosition{0ULL};
        ULONG     UsbChannel{0}; // stereo 2nd stream will be 2
        ULONG     Channels{0};   // Number of channels in Acx Audio
        bool      Pause{false};
        ULONG     Notifications{0};
        // Output only. Windows says which packets it has written. One that is not there when it is due holds old audio.
        volatile LONG LastWritten{-1}; // -1: it has not said anything yet, so nothing can be missing
        bool      Missing{false};      // the packet being read now
        volatile bool Stopping{false}; // fade out and stay silent
        ULONG     Gain{0};
        LONG      Held[2]{};
        ULONGLONG NotifyPacket[KA6_MAX_NOTIFICATIONS]{};
        ULONGLONG NotifyQpc[KA6_MAX_NOTIFICATIONS]{};
    } RT_PACKET_INFO;

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool Ka6IsMissing(_In_ const RT_PACKET_INFO * rtPacketInfo, _In_ LONG packet) const;

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool Ka6IsRepeated(_In_ const RT_PACKET_INFO * rtPacketInfo, _In_ LONG packet) const;

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    static void Ka6QueueNotification(_Inout_ RT_PACKET_INFO * rtPacketInfo, _In_ ULONGLONG packet, _In_ ULONGLONG qpcPosition);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    static bool Ka6CanCopy(_In_ const RT_PACKET_INFO * rtPacketInfo, _In_opt_ const UCHAR * buffer, _In_opt_ TransferObject * transferObject, _In_ ULONG usbBytesPerSample, _In_ ULONG usbChannels);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    static void Ka6Advance(_Inout_ RT_PACKET_INFO * rtPacketInfo, _In_ TransferObject * transferObject, _In_ ULONG totalProcessedBytesSoFar, _In_ ULONG boundaryBytes, _In_ ULONG copiedBytes);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    static void Ka6AddSamples(_Inout_ LONG * out, _In_ ULONG outStep, _In_ const volatile LONG * in, _In_ ULONG inStep, _In_ ULONG frames, _In_ bool missing, _In_ bool silence, _Inout_ ULONG & gain, _Inout_ LONG & held);

    const PDEVICE_CONTEXT    m_deviceContext;
    AudioIsochronousEngine * m_audioIsochronousEngine{nullptr};
    RT_PACKET_INFO *         m_inputRtPacketInfo{nullptr};
    RT_PACKET_INFO *         m_outputRtPacketInfo{nullptr};
    ULONG                    m_numOfInputDevices{0};
    ULONG                    m_numOfOutputDevices{0};
    WDFMEMORY                m_inputRtPacketInfoMemory{nullptr};
    WDFMEMORY                m_outputRtPacketInfoMemory{nullptr};


    WDFWAITLOCK m_rtPacketLock{nullptr};
};

#endif
