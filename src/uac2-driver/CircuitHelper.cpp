// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// This module contains helper functions for circuits.
#include <initguid.h>
#include "Private.h"
#include "Public.h"
#include "CircuitHelper.h"
#include "Ka6_User.h"
#include "DeviceLayout.h"

#ifndef __INTELLISENSE__
#include "CircuitHelper.tmh"
#endif

const ULONG c_SampleRateList[] = {
    11025, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000
};
const ULONG c_SampleRateCount = SIZEOF_ARRAY(c_SampleRateList);

#define HNSTIME_PER_MILLISECOND 10000

struct KA6_BLOCK_CONSTRAINTS
{
    KSAUDIO_PACKETSIZE_CONSTRAINTS2              Raw; // holds the constraint for the raw mode
    KSAUDIO_PACKETSIZE_PROCESSINGMODE_CONSTRAINT Default;
};

PAGED_CODE_SEG
NTSTATUS AllocateFormat(
    _In_ KSDATAFORMAT_WAVEFORMATEXTENSIBLE * WaveFormat,
    _In_ ACXCIRCUIT                          Circuit,
    _In_ WDFDEVICE                           Device,
    _Out_ ACXDATAFORMAT *                    Format
)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    ACX_DATAFORMAT_CONFIG formatCfg;

    PAGED_CODE();

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Circuit;
    ACX_DATAFORMAT_CONFIG_INIT_KS(&formatCfg, WaveFormat);

    return AcxDataFormatCreate(Device, &attributes, &formatCfg, Format);
}

PAGED_CODE_SEG
ULONG GetSampleRateMask(
    _In_ ULONG SampleRate
)
{
    PAGED_CODE();

    ULONG sampleRateMask = 0;
    for (ULONG frameRateListIndex = 0; frameRateListIndex < c_SampleRateCount; ++frameRateListIndex)
    {
        if (SampleRate == c_SampleRateList[frameRateListIndex])
        {
            sampleRateMask = 1UL << frameRateListIndex;
            break;
        }
    }

    return sampleRateMask;
}

PAGED_CODE_SEG
void Ka6BuildWaveFormat(
    _In_ ULONG                                sampleRate,
    _In_ ULONG                                channels,
    _Out_ KSDATAFORMAT_WAVEFORMATEXTENSIBLE & waveFormat
)
{
    const ULONG blockAlign = channels * Layout.BytesPerSample;

    PAGED_CODE();

    waveFormat = {};
    waveFormat.DataFormat.FormatSize = sizeof(waveFormat);
    waveFormat.DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    waveFormat.DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    waveFormat.DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    waveFormat.DataFormat.SampleSize = blockAlign;
    waveFormat.WaveFormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    waveFormat.WaveFormatExt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    waveFormat.WaveFormatExt.Format.nChannels = static_cast<WORD>(channels);
    waveFormat.WaveFormatExt.Format.nSamplesPerSec = sampleRate;
    waveFormat.WaveFormatExt.Format.nAvgBytesPerSec = blockAlign * sampleRate;
    waveFormat.WaveFormatExt.Format.nBlockAlign = static_cast<WORD>(blockAlign);
    waveFormat.WaveFormatExt.Format.wBitsPerSample = static_cast<WORD>(Layout.BytesPerSample * 8);
    waveFormat.WaveFormatExt.Samples.wValidBitsPerSample = static_cast<WORD>(Layout.ValidBitsPerSample);
    waveFormat.WaveFormatExt.dwChannelMask = (channels == 2) ? KSAUDIO_SPEAKER_STEREO : KSAUDIO_SPEAKER_5POINT1;
    waveFormat.WaveFormatExt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
}

PAGED_CODE_SEG
NTSTATUS Ka6NotifySampleRate(
    _In_ ACXPIN Pin,
    _In_ ULONG  SampleRate
)
{
    ACXDATAFORMAT                listFormat = nullptr;
    ACXDATAFORMAT                newFormat = nullptr;
    ACX_DATAFORMAT_LIST_ITERATOR iterator;

    PAGED_CODE();

    ACXDATAFORMATLIST formatList = AcxPinGetRawDataFormatList(Pin);
    RETURN_NTSTATUS_IF_TRUE(formatList == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    // A pin has one format for each sample rate.
    ACX_DATAFORMAT_LIST_ITERATOR_INIT(&iterator);
    AcxDataFormatListBeginIteration(formatList, &iterator);
    while ((newFormat == nullptr) && NT_SUCCESS(AcxDataFormatListRetrieveNextFormat(formatList, &iterator, &listFormat)))
    {
        if (AcxDataFormatGetSampleRate(listFormat) == SampleRate)
        {
            newFormat = listFormat;
        }
    }
    AcxDataFormatListEndIteration(formatList, &iterator);

    if (newFormat == nullptr)
    {
        // Not expected. The default format is only a hint, so do not fail the caller.
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_CIRCUIT, "%!FUNC! no format for %u Hz", SampleRate);
        return STATUS_SUCCESS;
    }
    RETURN_NTSTATUS_IF_FAILED(AcxDataFormatListAssignDefaultDataFormat(formatList, newFormat));

    return AcxPinNotifyDataFormatChange(Pin);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS Ka6AdvertiseBlocks(
    ACXCIRCUIT Circuit,
    ULONG      WindowsBuffering
)
{
    PAGED_CODE();

    // The safer settings send in bursts that are too far apart for 1 ms blocks: a test tone broke up with them.
    const ULONG           smallest = ((WindowsBuffering == KA6_WINDOWS_BUFFERING_LEAD) ? 1 : 2) * HNSTIME_PER_MILLISECOND;
    KA6_BLOCK_CONSTRAINTS constraints{};

    constraints.Raw.MinPacketPeriodInHns = smallest;
    constraints.Raw.PacketSizeFileAlignment = FILE_LONG_ALIGNMENT;
    constraints.Raw.MaxPacketSizeInBytes = 0; // no limit
    constraints.Raw.NumProcessingModeConstraints = 2;
    constraints.Raw.ProcessingModeConstraints[0].ProcessingMode = AUDIO_SIGNALPROCESSINGMODE_RAW;
    constraints.Raw.ProcessingModeConstraints[0].ProcessingPacketDurationInHns = smallest;
    constraints.Default.ProcessingMode = AUDIO_SIGNALPROCESSINGMODE_DEFAULT;
    constraints.Default.ProcessingPacketDurationInHns = smallest;

    // Windows reads this from the circuit's audio interface.
    UNICODE_STRING circuitLink{};
    UNICODE_STRING audioLink{};
    WdfStringGetUnicodeString(AcxCircuitGetSymbolicLinkName(Circuit), &circuitLink);
    RETURN_NTSTATUS_IF_TRUE((circuitLink.Length == 0) || (circuitLink.Buffer == nullptr), STATUS_INVALID_DEVICE_STATE);
    RETURN_NTSTATUS_IF_FAILED(IoGetDeviceInterfaceAlias(&circuitLink, &KSCATEGORY_AUDIO, &audioLink));

    const NTSTATUS status = IoSetDeviceInterfacePropertyData(&audioLink, &DEVPKEY_KsAudio_PacketSize_Constraints2, LOCALE_NEUTRAL, PLUGPLAY_PROPERTY_PERSISTENT, DEVPROP_TYPE_BINARY, sizeof(constraints), &constraints);
    RtlFreeUnicodeString(&audioLink);

    return status;
}

