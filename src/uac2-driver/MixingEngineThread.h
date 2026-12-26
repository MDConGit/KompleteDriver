// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// Define a class to handle the mixing engine thread processing.

#ifndef _MIXINGENGINETHREAD_H_
#define _MIXINGENGINETHREAD_H_

#include <acx.h>
#include "WorkerThread.h"

class StreamObject;
class TransferObject;

enum class MixingEngineWaitEventsNumber
{
    KillEvent,
    WakeUpEvent,
    TimerEvent,
    OutputReadyEvent,
    NumOfWaitEvents = 4,
    NumOfWaitEventsWithoutOutputReady = 3
};

constexpr int toInt(MixingEngineWaitEventsNumber eventsNumber)
{
    return static_cast<int>(eventsNumber);
}

class MixingEngineThread : public WorkerThread
{
  public:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    MixingEngineThread(
        _In_ PDEVICE_CONTEXT deviceContext,
        _In_ StreamObject *  streamObject,
        _In_ ULONG           newTimerResolution
    );

    virtual __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ~MixingEngineThread();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    CreateThread(
        _In_ WORKER_THREAD_FUNCTION mixingEngineThreadFunction,
        _In_ KPRIORITY              priority,
        _In_ LONG                   wakeUpIntervalUs,
        _In_ ULONG                  classicFramesPerIrp
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS Wait();

    // Finds the fast cores. Returns false if there are too few to keep one busy with watching.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool Ka6PrepareWatch();

    // Watches for an input packet without sleeping. Returns false if something else needs attention or the time is up; then call Wait.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool Ka6Watch(_In_ TransferObject * transfer, _In_ ULONG packet, _In_ ULONG limitUs);

    // Lets the thread run on any core again.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6EndWatch();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    StreamObject * GetStreamObject() const noexcept;

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void SetOutputReadyEvent(
        _In_opt_ PKEVENT outputReadyEvent
    );

    static __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    MixingEngineThread * CreateMixingEngineThread(
        _In_ PDEVICE_CONTEXT deviceContext,
        _In_ StreamObject *  streamObject,
        _In_ ULONG           newTimerResolution
    );

  protected:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    virtual void ThreadMain();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6SetTimer(_In_ LONGLONG dueUs);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6ChangeCore();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool Ka6IsSignaled() const;

    StreamObject * m_streamObject{nullptr};
    const ULONG    m_newTimerResolution;
    ULONG          m_currentTimerResolution{0};
    LONG           m_wakeUpIntervalUs{0};
    KWAIT_BLOCK    m_waitBlock[toInt(MixingEngineWaitEventsNumber::NumOfWaitEvents)]{};
    PVOID          m_waitEvents[toInt(MixingEngineWaitEventsNumber::NumOfWaitEvents)] = {
        (PVOID)&m_threadKillEvent,
        (PVOID)&m_threadWakeUpEvent,
        nullptr,
        nullptr
    };
    ULONG m_waitEventsCount{0};
    ULONG m_classicFramesPerIrp{1};

    KAFFINITY      m_ka6FastCores{0};
    KAFFINITY      m_ka6RecentCores[4]{}; // the last ones used for watching
    ULONG          m_ka6CoreChanges{0};
    GROUP_AFFINITY m_ka6OldAffinity{};
    ULONGLONG      m_ka6ChangeCoreUs{0}; // when to move to another core. 0: not watching
    bool           m_ka6HasShortPause{false};
};

#endif
