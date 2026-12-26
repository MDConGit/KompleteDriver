// Licensed under the MIT License
// The system performance test of the control panel. It does not touch the device.

#include "PerformanceTest.h"
#include <avrt.h>
#include <algorithm>
#include <mutex>
#include <thread>

#pragma comment(lib, "avrt.lib")

namespace
{
std::mutex  s_Lock; // for the results
TestResults s_Results;
std::thread s_Thread;
HANDLE      s_Stop{};

void Add(ULONG worstUs)
{
    std::lock_guard<std::mutex> lock(s_Lock);
    s_Results.NowUs = worstUs;
    s_Results.WorstUs = std::max(s_Results.WorstUs, worstUs);
    if (s_Results.Count == c_TestHistory)
    {
        std::move(s_Results.History + 1, s_Results.History + c_TestHistory, s_Results.History);
        --s_Results.Count;
    }
    s_Results.History[s_Results.Count++] = worstUs;
}

void Measure(HANDLE timer)
{
    DWORD  task = 0;
    HANDLE priority = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    if (priority)
    {
        AvSetMmThreadPriority(priority, AVRT_PRIORITY_CRITICAL);
    }
    LARGE_INTEGER frequency, set, woken;
    QueryPerformanceFrequency(&frequency);
    const HANDLE handles[] = {s_Stop, timer};
    LONGLONG     worst = 0;
    ULONGLONG    since = GetTickCount64();
    for (;;)
    {
        const LARGE_INTEGER due{.QuadPart = -10000}; // 1 ms
        QueryPerformanceCounter(&set);
        if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) || (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0 + 1))
        {
            break;
        }
        QueryPerformanceCounter(&woken);
        worst = std::max(worst, (woken.QuadPart - set.QuadPart) * 1000000 / frequency.QuadPart - 1000);
        if (GetTickCount64() - since >= c_TestResultMs)
        {
            Add(static_cast<ULONG>(worst));
            worst = 0;
            since = GetTickCount64();
        }
    }
    if (priority)
    {
        AvRevertMmThreadCharacteristics(priority);
    }
    CloseHandle(timer);
}
} // namespace

bool StartTest()
{
    StopTest();
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    s_Stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!timer || !s_Stop)
    {
        if (timer)
        {
            CloseHandle(timer);
        }
        StopTest();
        return false;
    }
    s_Results = {};
    s_Results.Running = true;
    s_Thread = std::thread(Measure, timer);
    return true;
}

void StopTest()
{
    if (s_Thread.joinable())
    {
        SetEvent(s_Stop);
        s_Thread.join();
    }
    if (s_Stop)
    {
        CloseHandle(s_Stop);
        s_Stop = nullptr;
    }
    s_Results.Running = false;
}

TestResults GetTestResults()
{
    std::lock_guard<std::mutex> lock(s_Lock);
    return s_Results;
}
