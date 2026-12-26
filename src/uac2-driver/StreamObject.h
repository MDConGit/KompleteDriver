// Copyright (c) Yamaha Corporation.
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    StreamObject.h

Abstract:

    Define a class to manage USB streaming.

Environment:

    Kernel-mode Driver Framework

--*/

#ifndef _STREAMOBJECT_H_
#define _STREAMOBJECT_H_

#include "MixingEngineThread.h"

class AudioIsochronousEngine;

enum class StreamStatuses
{
    NotStable = 0,
    InputStable = 1 << 0,                                                                     // 0x01
    OutputStable = 1 << 1,                                                                    // 0x02
    InputStreaming = 1 << 2,                                                                  // 0x04
    OutputStreaming = 1 << 3,                                                                 // 0x08
    IoStable = (static_cast<ULONG>(InputStable) | static_cast<ULONG>(OutputStable)),          // 0x03
    IoStreaming = (static_cast<ULONG>(InputStreaming) | static_cast<ULONG>(OutputStreaming)), // 0x0c
    IoSteady = (static_cast<ULONG>(IoStable) | static_cast<ULONG>(IoStreaming))               // 0x0f
};

constexpr int toInt(StreamStatuses statuses)
{
    return static_cast<int>(statuses);
}

typedef struct BUFFER_PROPERTY_
{
    ULONG Irp;
    ULONG Packet;
    PUCHAR Buffer;
    ULONG            Offset; // Usually 0, but when an ASIO buffer boundary is reached, the number of bytes up to the boundary is filled in.
    ULONG            Length;
    ULONG            TotalProcessedBytesSoFar;
    TransferObject * TransferObject;
} BUFFER_PROPERTY, *PBUFFER_PROPERTY;

// What the mixing thread knows. The first part is fixed, the second is kept from one wake-up to the next and the third is about this one.
struct MIXING_STATE
{
    ULONG InputInterval;
    ULONG OutputInterval;
    ULONG InputPacketsPerMs;
    ULONG InputPacketsPerIrp;
    ULONG OutputPacketsPerIrp;
    ULONG NumIrp;
    ULONG InputLag; // how far the input position is behind the bus
    bool  EarlyInput;
    bool  TakeLastPacket;

    BUFFER_PROPERTY InRemainder;
    BUFFER_PROPERTY OutRemainder;
    ULONGLONG       OutTotal;
    ULONGLONG       LastInputUs;
    ULONGLONG       LastAsioNotifyUs;
    ULONGLONG       AsioNotifyCount;
    LONG            AsioMeasuredPeriodUs;
    LONG            ClientProcessingTimeUs;
    ULONG           EarlyStatsAge;
    bool            SafetyOffsetApplied;
    bool            OutputReadyInThisPeriod;
    bool            WaitedForApp; // the last wake-up had no output from the application left to send

    StreamStatuses     Status;
    AsioBufferObject * Asio;
    ULONGLONG          NowUs;
    LONGLONG           InCompletedPacket;
    LONGLONG           EarlyPacket; // the input that has arrived, or 0 if that is not known
    LONGLONG           PlayReadyPosition;
    ULONG              SinceLastUs;
    ULONG              InCount;
    ULONG              OutCount;
    bool               HandleAsio;
};

class StreamObject
{
  public:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    StreamObject(
        _In_ PDEVICE_CONTEXT          deviceContext,
        _In_ AudioIsochronousEngine * audioIsochronousEngine,
        _In_ const StreamStatuses     ioStable,
        _In_ const StreamStatuses     ioStreaming,
        _In_ const StreamStatuses     ioSteady,
        _In_ const ULONG              maxIrpNumber
    );

    virtual __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ~StreamObject();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    LONG AddRef();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    LONG Release();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void IncrementPendingRequests();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void DecrementPendingRequests();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS WaitForPendingRequests();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void ResetNextMeasureFrames(
        _In_ LONG inputMeasureFrames,
        _In_ LONG outputMeasureFrames
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    NONPAGED_CODE_SEG
    void SetStartIsoFrame(
        _In_ ULONG currentFrame,
        _In_ LONG  outputFrameDelay
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    NONPAGED_CODE_SEG
    void SetIsoFrameDelay(
        _In_ ULONG firstPacketLatency
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void SetTransferObject(
        _In_ LONG             index,
        _In_ IsoDirection     direction,
        _In_ TransferObject * transferObject
    );

    // Marks the input transfers that have been read and queued again, so that newly arriving packets show.
    PAGED_CODE_SEG
    void Ka6MarkReadInput(
        _In_ LONGLONG inCompletedPacket,
        _In_ ULONG    packetsPerIrp,
        _In_ bool     lastPacketPartlyRead
    );

    // Marks one input transfer, unless the device may be filling it soon or already.
    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void Ka6MarkIfIdle(
        _In_ LONGLONG transferNumber,
        _In_ ULONG    packetsPerIrp
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    TransferObject * GetTransferObject(
        _In_ LONG         index,
        _In_ IsoDirection direction
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    ULONG
    GetStartFrame(
        _In_ IsoDirection direction,
        _In_ ULONG        numPackets
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    CancelRequestAll();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void ResetIsoRequestCompletionTime();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void CompleteRequest(
        _In_ const IsoDirection direction,
        _In_ const ULONGLONG    currentTimeUs,
        _In_ const ULONGLONG    qpcPosition,
        _Out_ ULONGLONG &       periodUs,
        _Out_ ULONGLONG &       periodQPC
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    _Success_(return == TRUE)
    bool CalculateSampleRate(
        _In_ const bool        isInput,
        _In_ const ULONG       bytesPerBlock,
        _In_ const ULONG       packetsPerSec,
        _In_ const ULONG       length,
        _Out_ volatile ULONG & measuredSampleRate
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    ULONG
    CalculateTransferSizeAndSetURB(
        _In_ const LONG  index,
        _In_ PURB        urb,
        _In_ const ULONG numPackets,
        _In_ LONG *      asyncPacketsCount,
        _In_ LONG *      syncPacketsCount
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS CreateMixingEngineThread(
        _In_ KPRIORITY priority,
        _In_ LONG      wakeUpIntervalUs
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void
    TerminateMixingEngineThread();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    Ka6WakeWhenBothDone();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void
    SaveStartPCUs();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void UpdateCompletedPacket(
        _In_ bool  isInput,
        _In_ ULONG index,
        _In_ ULONG numberOfPackets
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool CheckInputStability(
        _In_ ULONG index,
        _In_ ULONG numberOfPacketsInThisIrp,
        _In_ ULONG transferredBytesInThisIrp,
        _In_ ULONG invalidPacket
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void UpdatePositionsIn(
        _In_ ULONG length
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    ULONG UpdatePositionsFeedback(
        _In_ TransferObject * transferObject,
        _In_ ULONG            feedbackSum,
        _In_ ULONG            validFeedback
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void SetOutputStable();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void SetInputStreaming();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void SetOutputStreaming(
        _In_ ULONG index
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool IsIoSteady();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void SetFeedbackStable();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool IsFeedbackStable();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool Ka6IsSteady() const;

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void Ka6CountInput(
        _In_ ULONG samples
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void Ka6CheckDrift(
        _In_ ULONG samples
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void AddCompensateSamples(
        _In_ LONG nonFeedbackSamples
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool
    IsTerminateStream();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void SetTerminateStream();

    // Counts transfers that failed without a good one in between. True: too many.
    __drv_maxIRQL(DISPATCH_LEVEL)
    bool Ka6CountFailure()
    {
        return InterlockedIncrement(&m_ka6FailuresInRow) > c_Ka6MaximumFailures;
    }

    __drv_maxIRQL(DISPATCH_LEVEL)
    void Ka6ClearFailures()
    {
        InterlockedExchange(&m_ka6FailuresInRow, 0);
    }

    // The stream has lost a transfer and has to be started again.
    __drv_maxIRQL(DISPATCH_LEVEL)
    void Ka6SetFailed()
    {
        InterlockedExchange(&m_ka6IsFailed, TRUE);
    }

    __drv_maxIRQL(DISPATCH_LEVEL)
    bool Ka6IsFailed() const
    {
        return m_ka6IsFailed != FALSE;
    }

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool
    IsMixingEngineThreadReady();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void SetMixingEngineThreadReady();

    // Call with the ASIO wait lock held.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void ResetAsioPositions();

    static __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    StreamObject * Create(
        _In_ PDEVICE_CONTEXT          deviceContext,
        _In_ AudioIsochronousEngine * audioIsochronousEngine,
        _In_ const StreamStatuses     ioStable,
        _In_ const StreamStatuses     ioStreaming,
        _In_ const StreamStatuses     ioSteady,
        _In_ const ULONG              maxIrpNumber
    );

  private:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS Wait();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    StreamStatuses GetStreamStatuses(
        _Out_ bool & isProcessIo
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    NONPAGED_CODE_SEG
    StreamStatuses GetStreamStatuses();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void IncrementWakeUpCount();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool IsFirstWakeUp();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void
    SaveWakeUpTimePCUs(
        _In_ ULONGLONG currentTimePCUs
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ULONGLONG
    GetWakeUpDiffPCUs();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ULONG
    EstimateUSBBusTime(
        _In_ ULONG usbBusTimeCurrent,
        _In_ ULONG wakeupDiffPCUs
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void UpdateElapsedTimeUs(
        _In_ ULONG wakeUpDiffPCUs
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool IsOverrideIgnoreEstimation();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void GetCompletedPacket(
        _Out_ LONGLONG & inCompletedPacket,
        _Out_ LONGLONG & outCompletedPacket
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    NONPAGED_CODE_SEG
    void GetCompletedPacket(
        _In_ bool        isInput,
        _Out_ LONGLONG & completedPacket
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void DeterminePacket(
        _In_ const LONGLONG inCompletedPacket,
        _In_ const ULONG    usbBusTimeDiff,
        _In_ const ULONG    packetsPerIrp,
        _In_ const ULONG    packetsPerMs
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool
    CreateCompletedInputPacketList(
        _Out_writes_bytes_(packetsPerIrp * numIrp * sizeof(BUFFER_PROPERTY)) PBUFFER_PROPERTY inputBuffers,
        _In_ PBUFFER_PROPERTY                                                                 inputReminder,
        _In_ const ULONG                                                                      packetsPerIrp,
        _In_ const ULONG                                                                      numIrp
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool
    CreateCompletedOutputPacketList(
        _Out_writes_bytes_(packetsPerIrp * numIrp * sizeof(BUFFER_PROPERTY)) PBUFFER_PROPERTY outputBuffers,
        _In_ PBUFFER_PROPERTY                                                                 outputReminder,
        _In_ const ULONG                                                                      outputBuffersCount,
        _In_ const ULONG                                                                      packetsPerIrp,
        _In_ const ULONG                                                                      numIrp
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool
    IsInputPacketAtEstimatedPosition(
        _In_ ULONG inOffsetFrame
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool
    IsOutputPacketOverlapWithEstimatePosition(
        _In_ const ULONG outLimit,
        _In_ const ULONG inputInterval,
        _In_ const ULONG outputInterval
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void IncrementInputProcessedPacket();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void IncrementOutputProcessedPacket();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    ULONG CalculateDropoutThresholdTime();

    static __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void MixingEngineThreadFunction(
        _In_ PDEVICE_CONTEXT deviceContext,
        _In_ WorkerThread *  thisThread
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void CheckInputDelay(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    LONGLONG FindEarlyInput(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void FollowAsio(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void SplitAtAsioBlock(_Inout_ BUFFER_PROPERTY & buffer, _Inout_ BUFFER_PROPERTY & remainder, _In_ LONGLONG remainingBytes);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void CollectInput(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool IsOutputFarEnough(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool CollectOutput(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void CheckStall(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void CheckOutputLead(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void ReadInput(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void RecordWrite(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void WriteOutput(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void NotifyAsio(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Mix(_Inout_ MIXING_STATE & mix);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void MixingEngineThreadMain();

    const PDEVICE_CONTEXT    m_deviceContext;
    AudioIsochronousEngine * m_audioIsochronousEngine{nullptr};

    TransferObject *     m_inputTransferObject[UAC_MAX_IRP_NUMBER]{};
    TransferObject *     m_outputTransferObject[UAC_MAX_IRP_NUMBER]{};
    TransferObject *     m_transferObjectFeedback[UAC_MAX_IRP_NUMBER]{};
    MixingEngineThread * m_mixingEngineThread{nullptr};

    //
    // If StopIsoStream is invoked for error handling before any requests have been sent, a decrement operation will occur before any corresponding increment.
    // For this reason, the initial value of m_pendingRequests is set to 1.
    //
    LONG   m_pendingRequests{1};
    KEVENT m_noPendingRequestEvent{};
    LONG   m_pendingRequestsRundown{FALSE};

    volatile ULONG m_streamStatus{toInt(StreamStatuses::NotStable)};
    volatile LONG  m_overloadDetected{FALSE};
    volatile LONG  m_ka6FailuresInRow{0};
    volatile LONG  m_ka6IsFailed{FALSE};
    static constexpr LONG c_Ka6MaximumFailures = 64;
    bool           m_feedbackStable{false};

    LONG m_recoverActive{0};
    LONG m_requirePortReset{0};

    LONG m_isTerminateStream{(LONG) false};
    LONG m_isMixingEngineThreadReady{(LONG) false};

    LONGLONG m_inputWritePosition{0LL};
    LONGLONG m_inputSyncPosition{0LL};
    LONGLONG m_inputCompletedPosition{0LL};
    ULONG    m_inputNextIsoFrame{0};
    LONG     m_inputIsoFrameDelay{0};

    LONGLONG m_outputReadPosition{0LL};
    LONGLONG m_outputSyncPosition{0LL};
    ULONG    m_outputNextIsoFrame{0};
    LONG     m_outputIsoFrameDelay{0};
    LONG     m_outputRemainder{0};
    ULONG    m_ka6FirstPackets{0}; // counted at the start only, see Ka6FastStartSamples

    LONGLONG m_feedbackPosition{0LL};
    ULONG    m_feedbackRemainder{0};
    ULONG    m_lastFeedbackSize{0};
    ULONG    m_feedbackNextIsoFrame{0};
    ULONG    m_feedbackIsoFrameDelay{0};


    WDFSPINLOCK m_positionSpinLock{nullptr};

    LONG m_inputBytesLastOneSec{0};
    LONG m_inputProcessedFrames{0};
    LONG m_inputNextMeasureFrames{0};

    LONG m_outputBytesLastOneSec{0};
    LONG m_outputProcessedFrames{0};
    LONG m_outputNextMeasureFrames{0};

    LONG m_outputRequireZeroFill{0};


    // m_xxCompletedPacket is protected by SpinLock because it is operated within the DPC.

    WDFSPINLOCK m_packetSpinLock{nullptr};

    LONGLONG m_inputCompletedPacket{0LL};
    ULONGLONG m_ka6LastEarlyUs{0ULL}; // when input was last read early, 0 if not yet in this stream
    LONGLONG m_ka6NextToMark{0LL}; // number of the next input transfer to mark, used by the mixing thread only
    LONGLONG m_inputSyncPacket{0LL};
    LONGLONG m_inputEstimatedPacket{0LL};
    LONGLONG m_inputProcessedPacket{0LL};

    LONGLONG m_outputCompletedPacket{0LL};
    LONGLONG m_outputProcessedPacket{0LL};

    LONGLONG m_asioReadyPosition{0LL};
    LONGLONG m_threadWakeUpCount{0LL};

    LONGLONG m_outputAsioBufferedPosition{0LL};
    LONGLONG m_inputAsioBufferedPosition{0LL};

    typedef struct _ISO_REQUEST_COMPLETION_TIME
    {
        ULONGLONG LastTimeUs{0ULL};
        ULONGLONG LastPeriodUs{0ULL};
        ULONGLONG LastQPCPosition{0ULL};
        ULONGLONG LastPeriodQPCPosition{0ULL};
    } ISO_REQUEST_COMPLETION_TIME;

    ISO_REQUEST_COMPLETION_TIME m_inputIsoRequestCompletionTime;
    ISO_REQUEST_COMPLETION_TIME m_outputIsoRequestCompletionTime;
    ISO_REQUEST_COMPLETION_TIME m_feedbackIsoRequestCompletionTime;

    ULONGLONG m_startPCUs{0ULL};
    ULONGLONG m_elapsedPCUs{0ULL};
    ULONGLONG m_wakeUpDiffPCUs{0ULL};
    ULONGLONG m_lastWakePCUs{0ULL};

    ULONG m_usbBusTimeEstimated{0};
    ULONG m_usbBusTimePrev{0};

    ULONG m_syncElapsedTimeUs{0};
    ULONG m_asioElapsedTimeUs{0};

    LONG m_compensateSamples{0};

    // Samples and transfers so far, and what Ka6CheckDrift makes of them.
    LONGLONG m_ka6InSamples{0};
    LONGLONG m_ka6InTransfers{0};
    LONGLONG m_ka6OutSamples{0};
    LONGLONG m_ka6OutTransfers{0};
    LONGLONG m_ka6DriftSum{0};
    LONGLONG m_ka6DriftStart{0};
    ULONG    m_ka6DriftCount{0};
    ULONG    m_ka6DriftWindows{0};
    ULONG    m_ka6RateSeconds{0};

    ULONG m_inputLastProcessedIrpIndex{0};
    ULONG m_outputLastProcessedIrpIndex{0};

    BUFFER_PROPERTY m_inputBuffers[UAC_MAX_IRP_NUMBER * UAC_MAX_CLASSIC_FRAMES_PER_IRP * 8]{};
    BUFFER_PROPERTY m_outputBuffers[UAC_MAX_IRP_NUMBER * UAC_MAX_CLASSIC_FRAMES_PER_IRP * 8]{};

    LONG m_referenceCounter{0};

    const StreamStatuses c_ioStable;
    const StreamStatuses c_ioStreaming;
    const StreamStatuses c_ioSteady;
    const ULONG          c_maxIrpNumber;
};

#endif
