// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    USBAudio.h

Abstract:

    Defines structures and constants related to USB Audio.

Environment:

    Kernel-mode Driver Framework

References:
    Universal Serial Bus Device Class Definition for Audio Devices		Release 1.0
    Universal Serial Bus Device Class Definition for Audio Data Formats	Release 1.0
    Universal Serial Bus Device Class Definition for Audio Devices		Release 2.0
    Universal Serial Bus Device Class Definition for Audio Data Formats	Release 1.0
    Universal Serial Bus Device Class Definition for Terminal Types     Release 2.0

--*/

#ifndef _USBAUDIO_H_
#define _USBAUDIO_H_

// Defines according to USB Audio Release 2.0.
namespace NS_USBAudio0200
{

// "Universal Serial Bus Device Class Definition for Audio Devices [USB Audio Release 2.0]"
// A.3 Audio Function Protocol Codes
// Table A-3: Audio Function Protocol Codes
enum
{
    AF_VERSION_02_00 = 0x20
};

// A.14 Audio Class-Specific Request Codes
// Table A-14: Audio Class-Specific Request Codes
enum
{
    CUR = 0x01,
};

// A.17.1 Clock Source Control Selectors
// Table A-17: Clock Source Control Selectors
enum
{
    CS_SAM_FREQ_CONTROL = 0x01,
    CS_CLOCK_VALID_CONTROL = 0x02
};

// A.17.2 Clock Selector Control Selectors
// Table A-18: Clock Selector Control Selectors
enum
{
    CX_CLOCK_SELECTOR_CONTROL = 0x01
};

// A.17.7 Feature Unit Control Selectors
// Table A-23: Feature Unit Control Selectors
enum
{
    FU_MUTE_CONTROL = 0x01,
};

#pragma pack(push, 1)
typedef struct INTERRUPT_DATA_MESSAGE_FORMAT
{
    UCHAR  bInfo;
    UCHAR  bAttribute;
    USHORT wValue;
    USHORT wIndex;
} INTERRUPT_DATA_MESSAGE_FORMAT, *PINTERRUPT_DATA_MESSAGE_FORMAT;

#pragma pack(pop)

// Table 2-2: Input Terminal Types
enum
{
    MICROPHONE = 0x0201,
};

// Table 2-3: Output Terminal Types
enum
{
    SPEAKER = 0x0301,
};

}; // namespace NS_USBAudio0200

//
// Interface Class
// Constants for Interface classes (bInterfaceClass).
//
enum
{
    USB_AUDIO_CLASS = 1, // deprecated
};

#endif
