// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// The facts about each supported audio interface, read from its USB descriptors.
// tools/check-layout.py compares them with a copy of those descriptors.

#pragma once

#include "USBAudio.h"

struct STREAM_LAYOUT
{
    UCHAR  InterfaceNumber;
    UCHAR  EndpointAddress;
    UCHAR  ChannelNames; // String index of the first channel's name
    UCHAR  TerminalID;
    USHORT TerminalType;
};

struct DEVICE_LAYOUT
{
    USHORT VendorId;
    USHORT ProductId;

    // Sample rates, among those in c_SampleRateList.
    ULONG MinSampleRate;
    ULONG MaxSampleRate;

    // Streams. Input and output have the same format, and each stereo pair is a Windows device.
    UCHAR  AlternateSetting;
    UCHAR  Channels;
    UCHAR  StereoPairs;
    ULONG  BytesPerSample;
    ULONG  ValidBitsPerSample;
    USHORT MaxPacketSize;
    ULONG  PacketsPerSecond;

    STREAM_LAYOUT Output;
    STREAM_LAYOUT Input;

    // Speed reports, on the output interface. One comes every 2^(FeedbackInterval - 1) microframes.
    UCHAR  FeedbackEndpoint;
    USHORT FeedbackPacketSize;
    UCHAR  FeedbackInterval;

    // Control interface, which also reports changes on an interrupt endpoint.
    UCHAR ControlInterface;
    UCHAR InterruptEndpoint;
    UCHAR InterruptInterval;

    // Clocks. External is S/PDIF.
    UCHAR ClockSourceInternal;
    UCHAR ClockSourceExternal;
    UCHAR ClockSelector;
    UCHAR ClockSelectorPinInternal;
    UCHAR ClockSelectorPinExternal;
};

constexpr DEVICE_LAYOUT DeviceLayouts[] = {
    // Komplete Audio 6 Mk1
    {
        0x17cc,                                       // VendorId
        0x1001,                                       // ProductId
        44100,                                        // MinSampleRate
        96000,                                        // MaxSampleRate
        1,                                            // AlternateSetting
        6,                                            // Channels
        3,                                            // StereoPairs
        4,                                            // BytesPerSample
        24,                                           // ValidBitsPerSample
        360,                                          // MaxPacketSize
        8000,                                         // PacketsPerSecond
        {1, 0x01, 0x10, 0x14, NS_USBAudio0200::SPEAKER},    // Output
        {2, 0x82, 0x1c, 0x01, NS_USBAudio0200::MICROPHONE}, // Input
        0x81,                                         // FeedbackEndpoint
        4,                                            // FeedbackPacketSize
        4,                                            // FeedbackInterval
        0,                                            // ControlInterface
        0x84,                                         // InterruptEndpoint
        1,                                            // InterruptInterval
        0x28,                                         // ClockSourceInternal
        0x29,                                         // ClockSourceExternal
        0x2a,                                         // ClockSelector
        1,                                            // ClockSelectorPinInternal
        2,                                            // ClockSelectorPinExternal
    },
};

// The device in use. With a second device in the table, this has to be chosen when the device starts.
constexpr const DEVICE_LAYOUT & Layout = DeviceLayouts[0];
