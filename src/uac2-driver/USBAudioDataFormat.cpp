// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================
// ASIO is a trademark and software of Steinberg Media Technologies GmbH

/*++

Module Name:

    USBAudioDataFormat.cpp

Abstract:

    Implement classes that manage USB Audio 2.0 Audio Data Format Types I and III.

Environment:

    Kernel-mode Driver Framework

--*/

#include "Driver.h"
#include "Device.h"
#include "Public.h"
#include "Private.h"
#include "Common.h"
#include "DeviceControl.h"
#include "ErrorStatistics.h"
#include "USBAudioDataFormat.h"
#include "CircuitHelper.h"

#ifndef __INTELLISENSE__
#include "USBAudioDataFormat.tmh"
#endif

static const DWORD g_ChannelMaskArray[] = {
    KSAUDIO_SPEAKER_DIRECTOUT,
    KSAUDIO_SPEAKER_MONO,
    KSAUDIO_SPEAKER_STEREO,
    KSAUDIO_SPEAKER_3POINT0,
    KSAUDIO_SPEAKER_SURROUND,
    KSAUDIO_SPEAKER_5POINT0,
    KSAUDIO_SPEAKER_5POINT1,
    KSAUDIO_SPEAKER_7POINT0,
    KSAUDIO_SPEAKER_7POINT1,
};

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormat::USBAudioDataFormat()
{
    PAGED_CODE();
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormat::USBAudioDataFormat(
    UCHAR formatType,
    UCHAR formats[4],
    UCHAR subslotSize,
    UCHAR bitResolution
)
    : m_formatType(formatType),
      m_format(ConvertBmFormats(formats)),
      m_subslotSize(subslotSize),
      m_bitResolution(bitResolution)
{
    PAGED_CODE();
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormat::~USBAudioDataFormat()
{
    PAGED_CODE();
}

_Use_decl_annotations_
PAGED_CODE_SEG
UCHAR
USBAudioDataFormat::GetBytesPerSample()
{
    PAGED_CODE();

    return m_subslotSize;
}

_Use_decl_annotations_
PAGED_CODE_SEG
UCHAR
USBAudioDataFormat::GetValidBits()
{
    PAGED_CODE();

    return m_bitResolution;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
USBAudioDataFormat::GetFormatType()
{
    PAGED_CODE();

    return m_formatType;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
USBAudioDataFormat::GetFormat()
{
    PAGED_CODE();

    return m_format;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool USBAudioDataFormat::IsEqualFormat(
    UCHAR formatType,
    UCHAR formats[4],
    UCHAR subslotSize,
    UCHAR bitResolution
)
{
    USBAudioDataFormat format(formatType, formats, subslotSize, bitResolution);

    PAGED_CODE();

    return *this == format;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool USBAudioDataFormat::operator==(_In_ USBAudioDataFormat const & rhs) const
{
    PAGED_CODE();

    return (m_formatType == rhs.m_formatType) && (m_format == rhs.m_format) && (m_subslotSize == rhs.m_subslotSize) && (m_bitResolution == rhs.m_bitResolution);
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool USBAudioDataFormat::operator<(_In_ USBAudioDataFormat const & rhs) const
{
    PAGED_CODE();

    if (m_formatType != rhs.m_formatType)
    {
        return m_formatType < rhs.m_formatType;
    }

    if (m_format != rhs.m_format)
    {
        return m_format < rhs.m_format;
    }

    if (m_subslotSize != rhs.m_subslotSize)
    {
        return m_subslotSize < rhs.m_subslotSize;
    }

    return m_bitResolution < rhs.m_bitResolution;
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormat *
USBAudioDataFormat::GetNext()
{
    PAGED_CODE();

    return (m_nextUSBAudioDataFormat);
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormat *
USBAudioDataFormat::SetNext(USBAudioDataFormat * nextUSBAudioDataFormat)
{
    PAGED_CODE();

    ASSERT(nextUSBAudioDataFormat != nullptr);
    ASSERT(nextUSBAudioDataFormat != this);

    // SetNext() is also used for sorted insertion into the middle of the list, so replacing an existing successor is permitted.
    m_nextUSBAudioDataFormat = nextUSBAudioDataFormat;

    return nextUSBAudioDataFormat;
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormat *
USBAudioDataFormat::Create(
    UCHAR formatType,
    UCHAR formats[4],
    UCHAR subslotSize,
    UCHAR bitResolution
)
{
    PAGED_CODE();

    USBAudioDataFormat * format = new (POOL_FLAG_NON_PAGED, DRIVER_TAG) USBAudioDataFormat(formatType, formats, subslotSize, bitResolution);

    return format;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
USBAudioDataFormat::ConvertBmFormats(
    UCHAR formats[4]
)
{
    PAGED_CODE();
    return (((ULONG)formats[3]) << 24) | (((ULONG)formats[2]) << 16) | (((ULONG)formats[1]) << 8) | (ULONG)formats[0];
}

PAGED_CODE_SEG
_Use_decl_annotations_
bool USBAudioDataFormat::IsSupportedFormat(
    _In_ ULONG formatType,
    _In_ ULONG format
)
{
    PAGED_CODE();

    return (formatType == NS_USBAudio0200::FORMAT_TYPE_I) && ((format & NS_USBAudio0200::PCM) != 0);
}

PAGED_CODE_SEG
_Use_decl_annotations_
UACSampleFormat USBAudioDataFormat::ConvertFormatToSampleFormat(
    _In_ ULONG /* formatType */,
    _In_ ULONG /* format */
)
{
    PAGED_CODE();

    return UACSampleFormat::UAC_SAMPLE_FORMAT_PCM; // the only one the KA6 has
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS USBAudioDataFormat::ConvertFormatToSampleFormat(
    UACSampleFormat sampleFormat,
    ULONG &         formatType,
    ULONG &         format
)
{
    PAGED_CODE();

    formatType = NS_USBAudio0200::FORMAT_TYPE_I;
    format = NS_USBAudio0200::PCM;

    return (sampleFormat == UACSampleFormat::UAC_SAMPLE_FORMAT_PCM) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

PAGED_CODE_SEG
_Use_decl_annotations_
UACSampleType
USBAudioDataFormat::ConverSampleFormatToSampleType(
    UACSampleFormat sampleFormat,
    ULONG           bytesPerSample,
    ULONG           validBitsPerSample
)
{
    UACSampleType sampleType = UACSampleType::UACSTLastEntry;

    PAGED_CODE();

    switch (sampleFormat)
    {
    case UACSampleFormat::UAC_SAMPLE_FORMAT_PCM:
        switch (bytesPerSample)
        {
        case 1:
            switch (validBitsPerSample)
            {
            case 8:
                sampleType = UACSampleType::UACSTInt16LSB;
                break;
            default:
                break;
            }
            break;
        case 2:
            switch (validBitsPerSample)
            {
            case 16:
                sampleType = UACSampleType::UACSTInt16LSB;
                break;
            default:
                break;
            }
            break;
        case 3:
            switch (validBitsPerSample)
            {
            case 24:
                sampleType = UACSampleType::UACSTInt24LSB;
                break;
            default:
                break;
            }
            break;
        case 4:
            //
            // The sample data is left-justified, so
            // UACSampleType::UACSTInt32LSB16, UACSampleType::UACSTInt32LSB20,
            // UACSampleType::UACSTInt32LSB20, UACSampleType::UACSTInt32LSB24
            // are not used.
            //
            sampleType = UACSampleType::UACSTInt32LSB;
            break;
        default:
            break;
        }
        break;
    default:
        sampleType = UACSampleType::UACSTLastEntry;
        break;
    }

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DESCRIPTOR, " - sampleFormat %u, bytesPerSample %u, validBitsPerSample %u, sampleType %d", toULong(sampleFormat), bytesPerSample, validBitsPerSample, toInt(sampleType));

    return sampleType;
}

PAGED_CODE_SEG
_Use_decl_annotations_
ULONG
USBAudioDataFormat::ConvertSampleTypeToBytesPerSample(
    UACSampleType sampleType
)
{
    ULONG bytesPerSample = 4;

    PAGED_CODE();

    switch (sampleType)
    {
    case UACSampleType::UACSTInt16LSB:
        bytesPerSample = 2;
        break;
    case UACSampleType::UACSTInt24LSB:
        bytesPerSample = 3;
        break;
    default:
    case UACSampleType::UACSTInt32LSB16:
    case UACSampleType::UACSTInt32LSB20:
    case UACSampleType::UACSTInt32LSB24:
    case UACSampleType::UACSTInt32LSB:
    case UACSampleType::UACSTFloat32LSB:
    case UACSampleType::UACSTLastEntry:
        bytesPerSample = 4;
        break;
    }

    return bytesPerSample;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS USBAudioDataFormat::BuildWaveFormatExtensible(
    WDFOBJECT                            parentObject,
    ULONG                                sampleRate,
    UCHAR                                channels,
    UCHAR                                bytesPerSample,
    UCHAR                                validBits,
    ULONG                                formatType,
    ULONG                                format,
    bool                                 isNoMask,
    PKSDATAFORMAT_WAVEFORMATEXTENSIBLE & ksDataFormatWaveFormatExtensible,
    WDFMEMORY &                          ksDataFormatWaveFormatExtensibleMemory
)
{
    NTSTATUS              status = STATUS_INVALID_PARAMETER;
    USHORT                size = 0;
    WDF_OBJECT_ATTRIBUTES attributes{};

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC!, %u, %u, %u, %u, %u, 0x%x", sampleRate, channels, bytesPerSample, validBits, formatType, format);

    ksDataFormatWaveFormatExtensible = nullptr;
    ksDataFormatWaveFormatExtensibleMemory = nullptr;

    auto configureDeviceScope = wil::scope_exit([&]() {
        if (!NT_SUCCESS(status) && (ksDataFormatWaveFormatExtensibleMemory != nullptr))
        {
            WdfObjectDelete(ksDataFormatWaveFormatExtensibleMemory);
            ksDataFormatWaveFormatExtensible = nullptr;
            ksDataFormatWaveFormatExtensibleMemory = nullptr;
        }
    });

    if (formatType == NS_USBAudio0200::FORMAT_TYPE_I)
    {
        size = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE);
    }
    else
    {
        status = STATUS_INVALID_PARAMETER;
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);

    attributes.ParentObject = parentObject;
    status = WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, size, &ksDataFormatWaveFormatExtensibleMemory, (PVOID *)&ksDataFormatWaveFormatExtensible);
    RETURN_NTSTATUS_IF_FAILED(status);

    RtlZeroMemory(ksDataFormatWaveFormatExtensible, size);

    const GUID * ksDataFormatSubType = ConvertAudioDataFormat(formatType, format);
    if (ksDataFormatSubType != nullptr)
    {
        if (formatType == NS_USBAudio0200::FORMAT_TYPE_I)
        {
            static_assert((sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) == 22);
            ksDataFormatWaveFormatExtensible->DataFormat.FormatSize = size;
            ksDataFormatWaveFormatExtensible->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
            ksDataFormatWaveFormatExtensible->DataFormat.SubFormat = *ksDataFormatSubType;
            ksDataFormatWaveFormatExtensible->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
            ksDataFormatWaveFormatExtensible->DataFormat.SampleSize = channels * bytesPerSample;
            ksDataFormatWaveFormatExtensible->WaveFormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
            ksDataFormatWaveFormatExtensible->WaveFormatExt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
            ksDataFormatWaveFormatExtensible->WaveFormatExt.Format.nChannels = static_cast<WORD>(channels);
            ksDataFormatWaveFormatExtensible->WaveFormatExt.Format.nSamplesPerSec = sampleRate;
            ksDataFormatWaveFormatExtensible->WaveFormatExt.Format.nAvgBytesPerSec = channels * bytesPerSample * sampleRate;
            ksDataFormatWaveFormatExtensible->WaveFormatExt.Format.nBlockAlign = static_cast<WORD>(channels * bytesPerSample);
            ksDataFormatWaveFormatExtensible->WaveFormatExt.Format.wBitsPerSample = static_cast<WORD>(bytesPerSample * 8);
            ksDataFormatWaveFormatExtensible->WaveFormatExt.Samples.wValidBitsPerSample = validBits;
            if (isNoMask)
            {
                ksDataFormatWaveFormatExtensible->WaveFormatExt.dwChannelMask = KSAUDIO_SPEAKER_DIRECTOUT;
            }
            else
            {
                if (channels < ARRAYSIZE(g_ChannelMaskArray))
                {
                    ksDataFormatWaveFormatExtensible->WaveFormatExt.dwChannelMask = g_ChannelMaskArray[channels];
                }
                else
                {
                    ksDataFormatWaveFormatExtensible->WaveFormatExt.dwChannelMask = SPEAKER_ALL;
                }
            }
            ksDataFormatWaveFormatExtensible->WaveFormatExt.SubFormat = *ksDataFormatSubType;
            status = STATUS_SUCCESS;
        }
    }

    return status;
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormatManager::USBAudioDataFormatManager()
{
    PAGED_CODE();
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormatManager::~USBAudioDataFormatManager()
{
    USBAudioDataFormat * usbAudioDataFormat = m_usbAudioDataFormat;

    PAGED_CODE();

    while (usbAudioDataFormat != nullptr)
    {
        USBAudioDataFormat * current = usbAudioDataFormat;
        usbAudioDataFormat = usbAudioDataFormat->GetNext();
        delete current;
    }
    m_usbAudioDataFormat = nullptr;
    m_numOfFormats = 0;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
USBAudioDataFormatManager::InsertUSBAudioDataFormat(
    UCHAR                 formatType,
    UCHAR                 formats[4],
    UCHAR                 subslotSize,
    UCHAR                 bitResolution,
    USBAudioDataFormat *& createdUsbAudioDataFormat
)
{
    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! %u, %u, %u, %u, %u, %u, %u", formatType, formats[0], formats[1], formats[2], formats[3], subslotSize, bitResolution);

    USBAudioDataFormat * usbAudioDataFormat = m_usbAudioDataFormat;

    createdUsbAudioDataFormat = nullptr;

    if (m_usbAudioDataFormat == nullptr)
    {
        m_usbAudioDataFormat = createdUsbAudioDataFormat = USBAudioDataFormat::Create(formatType, formats, subslotSize, bitResolution);
        RETURN_NTSTATUS_IF_TRUE(createdUsbAudioDataFormat == nullptr, STATUS_INSUFFICIENT_RESOURCES);
        m_numOfFormats++;

        return STATUS_SUCCESS;
    }
    else
    {
        USBAudioDataFormat * prevUsbAudioDataFormat = nullptr;
        usbAudioDataFormat = m_usbAudioDataFormat;

        while (usbAudioDataFormat != nullptr)
        {
            if (usbAudioDataFormat->IsEqualFormat(formatType, formats, subslotSize, bitResolution))
            {
                createdUsbAudioDataFormat = usbAudioDataFormat;
                return STATUS_SUCCESS;
            }
            if (USBAudioDataFormat(formatType, formats, subslotSize, bitResolution) < *usbAudioDataFormat)
            {
                createdUsbAudioDataFormat = USBAudioDataFormat::Create(formatType, formats, subslotSize, bitResolution);
                RETURN_NTSTATUS_IF_TRUE(createdUsbAudioDataFormat == nullptr, STATUS_INSUFFICIENT_RESOURCES);
                if (prevUsbAudioDataFormat != nullptr)
                {
                    ASSERT(usbAudioDataFormat == prevUsbAudioDataFormat->GetNext());
                    createdUsbAudioDataFormat->SetNext(usbAudioDataFormat);
                    prevUsbAudioDataFormat->SetNext(createdUsbAudioDataFormat);
                }
                else
                {
                    createdUsbAudioDataFormat->SetNext(m_usbAudioDataFormat);
                    m_usbAudioDataFormat = createdUsbAudioDataFormat;
                }
                m_numOfFormats++;
                return STATUS_SUCCESS;
            }
            prevUsbAudioDataFormat = usbAudioDataFormat;
            usbAudioDataFormat = usbAudioDataFormat->GetNext();
        }

        ASSERT(prevUsbAudioDataFormat != nullptr);

        createdUsbAudioDataFormat = USBAudioDataFormat::Create(formatType, formats, subslotSize, bitResolution);
        RETURN_NTSTATUS_IF_TRUE(createdUsbAudioDataFormat == nullptr, STATUS_INSUFFICIENT_RESOURCES);

        prevUsbAudioDataFormat->SetNext(createdUsbAudioDataFormat);
        m_numOfFormats++;
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
USBAudioDataFormatManager::SetUSBAudioDataFormat(
    UCHAR                 formatType,
    UCHAR                 formats[4],
    UCHAR                 subslotSize,
    UCHAR                 bitResolution,
    USBAudioDataFormat *& usbAudioDataFormat
)
{
    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! Entry, %u, %u, %u, %u, %u, %u, %u", formatType, formats[0], formats[1], formats[2], formats[3], subslotSize, bitResolution);

    ULONG format = USBAudioDataFormat::ConvertBmFormats(formats);

    for (ULONG formatMask = 0x01; formatMask != 0; formatMask <<= 1)
    {
        ULONG currentFormat = format & formatMask;
        if (currentFormat && USBAudioDataFormat::IsSupportedFormat(formatType, currentFormat))
        {
            UCHAR formatArray[4] = {
                currentFormat & 0xff, (currentFormat >> 8) & 0xff, (currentFormat >> 16) & 0xff, (currentFormat >> 24) & 0xff
            };
            usbAudioDataFormat = m_usbAudioDataFormat;

            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%u, %u, %u, %u, %u, %u", formatType, format, formatMask, currentFormat, subslotSize, bitResolution);

            RETURN_NTSTATUS_IF_FAILED(InsertUSBAudioDataFormat(formatType, formatArray, subslotSize, bitResolution, usbAudioDataFormat));
        }
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! Exit");

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioDataFormat *
USBAudioDataFormatManager::GetUSBAudioDataFormat(ULONG index)
{
    USBAudioDataFormat * usbAudioDataFormat = m_usbAudioDataFormat;

    PAGED_CODE();

    ASSERT(index < m_numOfFormats);
    if (index >= m_numOfFormats)
    {
        return nullptr;
    }

    for (ULONG i = 0; (i < index) && (usbAudioDataFormat != nullptr); i++)
    {
        usbAudioDataFormat = usbAudioDataFormat->GetNext();
    }

    return usbAudioDataFormat;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
USBAudioDataFormatManager::GetNumOfUSBAudioDataFormats()
{
    PAGED_CODE();

    return m_numOfFormats;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
USBAudioDataFormatManager::GetSupportedSampleFormats()
{
    ULONG                supportedSampleFormats = 0;
    USBAudioDataFormat * usbAudioDataFormat = m_usbAudioDataFormat;

    PAGED_CODE();

    while (usbAudioDataFormat != nullptr)
    {

        UACSampleFormat sampleFormat = USBAudioDataFormat::ConvertFormatToSampleFormat(usbAudioDataFormat->GetFormatType(), usbAudioDataFormat->GetFormat());

        supportedSampleFormats |= (1UL << toULong(sampleFormat));

        usbAudioDataFormat = usbAudioDataFormat->GetNext();
    }

    return supportedSampleFormats;
}

_Use_decl_annotations_
PAGED_CODE_SEG
UCHAR
USBAudioDataFormatManager::GetBytesPerSample(ULONG index)
{
    USBAudioDataFormat * usbAudioDataFormat = GetUSBAudioDataFormat(index);

    PAGED_CODE();

    ASSERT(usbAudioDataFormat != nullptr);

    if (usbAudioDataFormat != nullptr)
    {
        return usbAudioDataFormat->GetBytesPerSample();
    }
    return 0;
}

_Use_decl_annotations_
PAGED_CODE_SEG
UCHAR
USBAudioDataFormatManager::GetValidBits(ULONG index)
{
    USBAudioDataFormat * usbAudioDataFormat = GetUSBAudioDataFormat(index);

    PAGED_CODE();

    ASSERT(usbAudioDataFormat != nullptr);
    if (usbAudioDataFormat != nullptr)
    {
        return usbAudioDataFormat->GetValidBits();
    }
    return 0;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
USBAudioDataFormatManager::GetFormatType(ULONG index)
{
    USBAudioDataFormat * usbAudioDataFormat = GetUSBAudioDataFormat(index);

    PAGED_CODE();

    ASSERT(usbAudioDataFormat != nullptr);
    if (usbAudioDataFormat != nullptr)
    {
        return usbAudioDataFormat->GetFormatType();
    }
    return 0;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
USBAudioDataFormatManager::GetFormat(ULONG index)
{
    USBAudioDataFormat * usbAudioDataFormat = GetUSBAudioDataFormat(index);

    PAGED_CODE();

    ASSERT(usbAudioDataFormat != nullptr);
    if (usbAudioDataFormat != nullptr)
    {
        return usbAudioDataFormat->GetFormat();
    }
    return 0;
}
