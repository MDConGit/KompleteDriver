// Licensed under the MIT License
// Measures how late Windows wakes a thread like the one of an audio program: the time that a buffer has to cover.

#pragma once

#include <windows.h>

constexpr int   c_TestHistory = 60;     // results kept for the graph
constexpr DWORD c_TestResultMs = 250;   // each is the worst of this long

struct TestResults
{
    bool  Running{};
    ULONG NowUs{};
    ULONG WorstUs{};
    int   Count{};
    ULONG History[c_TestHistory]{}; // oldest first
};

bool        StartTest(); // forgets the last results
void        StopTest();
TestResults GetTestResults();
