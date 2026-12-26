// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// This module contains helper functions for endpoints.

PAGED_CODE_SEG
NTSTATUS AllocateFormat(
    _In_ KSDATAFORMAT_WAVEFORMATEXTENSIBLE * WaveFormat,
    _In_ ACXCIRCUIT                          Circuit,
    _In_ WDFDEVICE                           Device,
    _Out_ ACXDATAFORMAT *                    Format
);

PAGED_CODE_SEG
ULONG GetSampleRateMask(
    _In_ ULONG SampleRate
);

// The KA6's only format, 24-bit PCM in 4 bytes, for a stereo pair or all 6 channels.
PAGED_CODE_SEG
void Ka6BuildWaveFormat(
    _In_ ULONG                                sampleRate,
    _In_ ULONG                                channels,
    _Out_ KSDATAFORMAT_WAVEFORMATEXTENSIBLE & waveFormat
);

// Tells Windows that the device now runs at this rate.
PAGED_CODE_SEG
NTSTATUS Ka6NotifySampleRate(
    _In_ ACXPIN Pin,
    _In_ ULONG  SampleRate
);

// Tells Windows the smallest block its mixer may use with this WindowsBuffering setting. Streams that are already open keep theirs.
PAGED_CODE_SEG
NTSTATUS Ka6AdvertiseBlocks(
    _In_ ACXCIRCUIT Circuit,
    _In_ ULONG      WindowsBuffering
);
