// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    print_.cpp

Abstract:

    TBD

Environment:

    TBD

--*/

#include "framework.h"
#include "print_.h"

extern "C" void message_print_(const TCHAR * pTextForPrint, ...)
{
    va_list args;
    va_start(args, pTextForPrint);

    TCHAR message[MAX_DEBUG_MESSAGE_LENGTH];

    // _TRUNCATE: overly long messages are truncated instead of invoking the invalid parameter handler.
    _vsntprintf_s(message, MAX_DEBUG_MESSAGE_LENGTH, _TRUNCATE, pTextForPrint, args);
    OutputDebugString(message);

    va_end(args);
}
