// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// Implement a class to handle the mixing engine thread processing.

#include "Driver.h"
#include "Device.h"
#include "Public.h"
#include "Common.h"
#include "MixingEngineThread.h"
#include "TransferObject.h"

#ifndef __INTELLISENSE__
#include "MixingEngineThread.tmh"
#endif

_Use_decl_annotations_
PAGED_CODE_SEG
MixingEngineThread *
MixingEngineThread::CreateMixingEngineThread(
    PDEVICE_CONTEXT deviceContext,
    StreamObject *  streamObject,
    ULONG           newTimerResolution
)
{
    PAGED_CODE();

    return new (POOL_FLAG_NON_PAGED, DRIVER_TAG) MixingEngineThread(deviceContext, streamObject, newTimerResolution);
}

_Use_decl_annotations_
PAGED_CODE_SEG
MixingEngineThread::MixingEngineThread(
    PDEVICE_CONTEXT deviceContext,
    StreamObject *  streamObject,
    ULONG           newTimerResolution
)
    : WorkerThread(deviceContext), m_streamObject(streamObject), m_newTimerResolution(newTimerResolution)
{
    PAGED_CODE();
}

_Use_decl_annotations_
PAGED_CODE_SEG
MixingEngineThread::~MixingEngineThread()
{
    PAGED_CODE();

    Terminate();
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
MixingEngineThread::CreateThread(WORKER_THREAD_FUNCTION mixingEngineThreadFunction, KPRIORITY priority, LONG wakeUpIntervalUs, ULONG classicFramesPerIrp)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    m_wakeUpIntervalUs = wakeUpIntervalUs;
    m_classicFramesPerIrp = classicFramesPerIrp;

    status = WorkerThread::CreateThread(mixingEngineThreadFunction, priority);

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void MixingEngineThread::ThreadMain()
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    PEX_TIMER exTimer = nullptr;
    ULONG     defaultTimerResolution = ExSetTimerResolution(0, FALSE);
    m_currentTimerResolution = defaultTimerResolution;

    auto threadMainScope = wil::scope_exit([&]() {
        if (exTimer != nullptr)
        {
            EXT_DELETE_PARAMETERS deleteParameters;

            ExInitializeDeleteTimerParameters(&deleteParameters);
            deleteParameters.DeleteCallback = nullptr;
            deleteParameters.DeleteContext = nullptr;

            // Cancel the timer if it is still set, then delete it.
            ExDeleteTimer(exTimer, TRUE, FALSE, &deleteParameters);
            exTimer = nullptr;
            m_waitEvents[toInt(MixingEngineWaitEventsNumber::TimerEvent)] = nullptr;
        }
        if (m_currentTimerResolution != defaultTimerResolution)
        {
            ExSetTimerResolution(defaultTimerResolution, TRUE);
            m_currentTimerResolution = defaultTimerResolution;
        }
    });

    if (m_newTimerResolution < defaultTimerResolution)
    {
        m_currentTimerResolution = m_newTimerResolution;
        ExSetTimerResolution(m_currentTimerResolution, TRUE);
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "Timer resolution was changed, old %d, new %d", defaultTimerResolution, m_currentTimerResolution);
    }
    else
    {
        m_currentTimerResolution = defaultTimerResolution;
    }

    exTimer = ExAllocateTimer(nullptr, nullptr, EX_TIMER_HIGH_RESOLUTION);
    // Exit before signaling the ready event so that CreateThread detects the thread termination and fails.
    if (exTimer == nullptr)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "ExAllocateTimer failed.");
        return;
    }

    m_waitEvents[toInt(MixingEngineWaitEventsNumber::TimerEvent)] = exTimer;
    m_waitEvents[toInt(MixingEngineWaitEventsNumber::OutputReadyEvent)] = nullptr;
    m_waitEventsCount = toInt(MixingEngineWaitEventsNumber::NumOfWaitEventsWithoutOutputReady);

    KeSetEvent(&m_threadReadyEvent, EVENT_INCREMENT, FALSE);

    status = KeWaitForMultipleObjects(ARRAYSIZE(m_startEvents), m_startEvents, WaitAny, Executive, KernelMode, FALSE, nullptr, nullptr);
    if (!NT_SUCCESS(status) || (status == STATUS_WAIT_0))
    {
        return;
    }

    // One shot, set again by Wait. A repeating timer was measured to expire only once per millisecond, however short its period. Setting it
    // each time gives one expiry per clock tick, 0.5 ms.
    Ka6SetTimer(static_cast<LONGLONG>(m_classicFramesPerIrp) * 1000);

    // ======================================================================
    ASSERT(m_workerThreadFunction != nullptr);
    m_workerThreadFunction(m_deviceContext, this);
}

_Use_decl_annotations_
PAGED_CODE_SEG
void MixingEngineThread::Ka6SetTimer(LONGLONG dueUs)
{
    EXT_SET_PARAMETERS parameters;

    PAGED_CODE();

    ExInitializeSetTimerParameters(&parameters);
    parameters.NoWakeTolerance = 10LL * 10LL;
    ExSetTimer(static_cast<PEX_TIMER>(m_waitEvents[toInt(MixingEngineWaitEventsNumber::TimerEvent)]), -dueUs * 10, 0, &parameters);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS MixingEngineThread::Wait()
{
    LARGE_INTEGER waitTimeout;
    waitTimeout.QuadPart = -100 * 1000 * 10; // 100ms

    PAGED_CODE();

    NTSTATUS wakeUpReason = STATUS_SUCCESS;
    wakeUpReason = KeWaitForMultipleObjects(
        m_waitEventsCount,
        m_waitEvents,
        WaitAny,
        Executive,
        KernelMode,
        FALSE,
        &waitTimeout,
        m_waitBlock
    );
    if ((wakeUpReason == STATUS_WAIT_0 + toInt(MixingEngineWaitEventsNumber::TimerEvent)) || (wakeUpReason == STATUS_TIMEOUT))
    {
        Ka6SetTimer(m_wakeUpIntervalUs);
    }

    return wakeUpReason;
}

#if defined(_M_X64)
extern "C" unsigned char _tpause(unsigned int, unsigned __int64); // built into the compiler, but missing in the headers of the driver kit
#endif

static ULONGLONG Ka6NowUs()
{
    LARGE_INTEGER   frequency{};
    const ULONGLONG now = static_cast<ULONGLONG>(KeQueryPerformanceCounter(&frequency).QuadPart);
    return (now / frequency.QuadPart) * 1000000 + (now % frequency.QuadPart) * 1000000 / frequency.QuadPart;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool MixingEngineThread::Ka6PrepareWatch()
{
    constexpr ULONG c_fewestCores = ARRAYSIZE(m_ka6RecentCores);
    ULONG           length = 0;
    ULONG           coreCount = 0;
    UCHAR           fastest = 0;

    PAGED_CODE();

    m_ka6FastCores = 0;
    if (KeQueryLogicalProcessorRelationship(nullptr, RelationProcessorCore, nullptr, &length) != STATUS_INFO_LENGTH_MISMATCH)
    {
        return false;
    }
    auto * const cores = static_cast<UCHAR *>(ExAllocatePool2(POOL_FLAG_PAGED, length, DRIVER_TAG));
    if (cores == nullptr)
    {
        return false;
    }
    if (NT_SUCCESS(KeQueryLogicalProcessorRelationship(nullptr, RelationProcessorCore, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(cores), &length)))
    {
        const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX * core = nullptr;
        for (ULONG offset = 0; offset < length; offset += core->Size)
        {
            core = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(cores + offset);
            const GROUP_AFFINITY & processors = core->Processor.GroupMask[0];
            if ((processors.Group != 0) || (core->Processor.EfficiencyClass < fastest))
            {
                continue;
            }
            if (core->Processor.EfficiencyClass > fastest)
            {
                fastest = core->Processor.EfficiencyClass;
                m_ka6FastCores = 0;
                coreCount = 0;
            }
            m_ka6FastCores |= processors.Mask;
            ++coreCount;
        }
    }
    ExFreePoolWithTag(cores, DRIVER_TAG);

#if defined(_M_X64)
    int features[4]{};
    __cpuidex(features, 0, 0);
    if (features[0] >= 7)
    {
        __cpuidex(features, 7, 0);
        m_ka6HasShortPause = (features[2] & (1 << 5)) != 0; // WAITPKG
    }
#endif
    return coreCount >= c_fewestCores;
}

// The thread has the highest priority, so whatever is tied to its core has to wait. Never stay on one for long, and leave out the last few:
// when all are busy, Windows would keep choosing the same two.
_Use_decl_annotations_
PAGED_CODE_SEG
void MixingEngineThread::Ka6ChangeCore()
{
    constexpr ULONGLONG c_stayUs = 4000;
    const ULONGLONG     nowUs = Ka6NowUs();
    PROCESSOR_NUMBER    current{};
    GROUP_AFFINITY      others{};

    PAGED_CODE();

    if ((m_ka6ChangeCoreUs != 0) && (nowUs < m_ka6ChangeCoreUs))
    {
        return;
    }
    KeGetCurrentProcessorNumberEx(&current);
    if (current.Group == 0)
    {
        m_ka6RecentCores[m_ka6CoreChanges++ % ARRAYSIZE(m_ka6RecentCores)] = static_cast<KAFFINITY>(1) << current.Number;
    }
    others.Mask = m_ka6FastCores;
    for (ULONG age = 1; age <= min(m_ka6CoreChanges, ARRAYSIZE(m_ka6RecentCores)); ++age)
    {
        const KAFFINITY left = others.Mask & ~m_ka6RecentCores[(m_ka6CoreChanges - age) % ARRAYSIZE(m_ka6RecentCores)];
        if (left == 0)
        {
            break; // with few cores, use the one that was left longest ago
        }
        others.Mask = left;
    }
    KeSetSystemGroupAffinityThread(&others, (m_ka6ChangeCoreUs == 0) ? &m_ka6OldAffinity : nullptr); // Windows picks an idle one if it can
    m_ka6ChangeCoreUs = nowUs + c_stayUs;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void MixingEngineThread::Ka6EndWatch()
{
    PAGED_CODE();

    if (m_ka6ChangeCoreUs != 0)
    {
        KeRevertToUserGroupAffinityThread(&m_ka6OldAffinity);
        m_ka6ChangeCoreUs = 0;
    }
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool MixingEngineThread::Ka6IsSignaled() const
{
    PAGED_CODE();

    for (ULONG i = 0; i < m_waitEventsCount; ++i)
    {
        // The timer is only for when the thread sleeps.
        if ((i != static_cast<ULONG>(toInt(MixingEngineWaitEventsNumber::TimerEvent))) && (KeReadStateEvent(static_cast<PKEVENT>(m_waitEvents[i])) != 0))
        {
            return true;
        }
    }
    return false;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool MixingEngineThread::Ka6Watch(TransferObject * transfer, ULONG packet, ULONG limitUs)
{
    PAGED_CODE();

    Ka6ChangeCore();
    const ULONGLONG endUs = Ka6NowUs() + limitUs;
    while (!Ka6IsSignaled())
    {
        if (transfer->Ka6IsInputWaiting(packet))
        {
            return true;
        }
        if (Ka6NowUs() >= endUs)
        {
            return false;
        }
#if defined(_M_X64)
        if (m_ka6HasShortPause)
        {
            constexpr ULONGLONG c_pauseTicks = 16000; // about 4 us
            _tpause(1, __rdtsc() + c_pauseTicks);     // saves power
            continue;
        }
#endif
        KeStallExecutionProcessor(4);
    }
    return false;
}

_Use_decl_annotations_
PAGED_CODE_SEG
StreamObject *
MixingEngineThread::GetStreamObject() const noexcept
{
    PAGED_CODE();

    return m_streamObject;
}

_Use_decl_annotations_
PAGED_CODE_SEG
void MixingEngineThread::SetOutputReadyEvent(
    PKEVENT outputReadyEvent
)
{
    PAGED_CODE();

    if (outputReadyEvent != nullptr)
    {
        m_waitEvents[toInt(MixingEngineWaitEventsNumber::OutputReadyEvent)] = outputReadyEvent;
        m_waitEventsCount = toInt(MixingEngineWaitEventsNumber::NumOfWaitEvents);
    }
    else
    {
        m_waitEvents[toInt(MixingEngineWaitEventsNumber::OutputReadyEvent)] = nullptr;
        m_waitEventsCount = toInt(MixingEngineWaitEventsNumber::NumOfWaitEventsWithoutOutputReady);
    }
}
