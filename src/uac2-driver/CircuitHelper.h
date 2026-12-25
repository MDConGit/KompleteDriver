// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

  CircuitHelper.h

Abstract:

  This module contains helper functions for endpoints.

Environment:

  Kernel mode

--*/

// size_t
// __inline
// CODEC_ALIGN_SIZE_DOWN_CONSTANT(
//     IN size_t Length,
//     IN size_t AlignTo
//     )
#define CODEC_ALIGN_SIZE_DOWN_CONSTANT(Length, AlignTo) ((Length) & ~((AlignTo) - 1))


// size_t
// __inline
// CODEC_ALIGN_SIZE_UP_CONSTANT(
//     IN size_t Length,
//     IN size_t AlignTo
//     )
#define CODEC_ALIGN_SIZE_UP_CONSTANT(Length, AlignTo)   CODEC_ALIGN_SIZE_DOWN_CONSTANT((Length) + (AlignTo) - 1, (AlignTo))


//
// Enumeration visitor callback.
//
typedef NTSTATUS(EVT_KSATTRIBUTES_VISITOR)(
    _In_ PKSATTRIBUTE AttributeHeader,
    _In_ PVOID        Context,
    _Out_ BOOLEAN *   bContinue
);

typedef EVT_KSATTRIBUTES_VISITOR * PFN_KSATTRIBUTES_VISITOR;

typedef struct _DSP_DEVPROPERTY
{
    const DEVPROPKEY * PropertyKey;
    DEVPROPTYPE        Type;
    ULONG              BufferSize;
    __field_bcount_opt(BufferSize) PVOID Buffer;
} DSP_DEVPROPERTY, PDSP_DEVPROPERTY;

PAGED_CODE_SEG
NTSTATUS AllocateFormat(
    _In_ KSDATAFORMAT_WAVEFORMATEXTENSIBLE * WaveFormat,
    _In_ ACXCIRCUIT                          Circuit,
    _In_ WDFDEVICE                           Device,
    _Out_ ACXDATAFORMAT *                    Format
);

PAGED_CODE_SEG
NTSTATUS EvtJackRetrievePresence(
    _In_ ACXJACK  Jack,
    _In_ PBOOLEAN IsConnected
);

PAGED_CODE_SEG
ULONG GetSampleRateFromIndex(
    _In_ ULONG Index
);

PAGED_CODE_SEG
ULONG GetSampleRateMask(
    _In_ ULONG SampleRate
);

PAGED_CODE_SEG
const GUID * ConvertTerminalType(
    _In_ USHORT TerminalType
);

// The KA6's only format, 24-bit PCM in 4 bytes, for a stereo pair or all 6 channels.
PAGED_CODE_SEG
void Ka6BuildWaveFormat(
    _In_ ULONG                                sampleRate,
    _In_ ULONG                                channels,
    _Out_ KSDATAFORMAT_WAVEFORMATEXTENSIBLE & waveFormat
);

PAGED_CODE_SEG
NTSTATUS DuplicateAcxDataFormat(
    _In_ WDFDEVICE        Device,
    _In_ WDFOBJECT        ParentObject,
    _Out_ ACXDATAFORMAT & Destination,
    _In_ ACXDATAFORMAT    Source
);

PAGED_CODE_SEG
NTSTATUS SplitAcxDataFormatByDeviceChannels(
    _In_ WDFDEVICE        Device,
    _In_ ACXCIRCUIT       Circuit,
    _In_ ULONG            DeviceIndex,
    _Out_ ACXDATAFORMAT & Destination,
    _In_ ACXDATAFORMAT    Source
);

PAGED_CODE_SEG
NTSTATUS NotifyDataFormatChange(
    _In_ WDFDEVICE     Device,
    _In_ ACXCIRCUIT    Circuit,
    _In_ ACXPIN        Pin,
    _In_ ACXDATAFORMAT OriginalDataFormat
);

PAGED_CODE_SEG
const char * GetKsDataFormatSubTypeString(
    _In_ GUID ksDataFormatSubType
);

PAGED_CODE_SEG
void TraceAcxDataFormat(
    _In_ UCHAR         DebugPrintLevel,
    _In_ ACXDATAFORMAT DataFormat
);

PAGED_CODE_SEG
NTSTATUS AddPropertyToCircuitInterface(
    _In_ ACXCIRCUIT              Circuit,
    _In_ ULONG                   PropertyCount,
    _In_ const DSP_DEVPROPERTY * Properties
);

PAGED_CODE_SEG
WORD GetFormatTagFromAcxDataFormat(
    _In_ ACXDATAFORMAT DataFormat
);

PAGED_CODE_SEG
NTSTATUS ConvertWaveFormatExToWaveFormatExtensible(
    _In_ WDFDEVICE        Device,
    _In_ ACXCIRCUIT       Circuit,
    _In_ ACXDATAFORMAT    DataFormatEx,
    _Out_ ACXDATAFORMAT & DataFormatExtensible
);

// Tells Windows the smallest block its mixer may use with this WindowsBuffering setting. Streams that are already open keep theirs.
PAGED_CODE_SEG
NTSTATUS Ka6AdvertiseBlocks(
    _In_ ACXCIRCUIT Circuit,
    _In_ ULONG      WindowsBuffering
);
