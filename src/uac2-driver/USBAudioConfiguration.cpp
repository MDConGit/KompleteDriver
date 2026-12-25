// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    USBAudioConfiguration.cpp

Abstract:

    The Komplete Audio 6's audio layout, and the requests that set its clock and sample rate.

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
#include "USBAudioConfiguration.h"
#include "Ka6.h"

#ifndef __INTELLISENSE__
#include "USBAudioConfiguration.tmh"
#endif

static constexpr USHORT Ka6LanguageId = 0x0409; // US English

// ======================================================================

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioStreamInterfaceGroup::USBAudioStreamInterfaceGroup(
    PDEVICE_CONTEXT deviceContext
)
    : m_deviceContext(deviceContext)
{
    PAGED_CODE();
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioStreamInterfaceGroup::~USBAudioStreamInterfaceGroup()
{
    PAGED_CODE();
}

PAGED_CODE_SEG
static void Ka6FillStreamProperty(
    _In_ const STREAM_LAYOUT & layout,
    _In_ ULONG                     sampleRate,
    _Inout_ AUDIO_PROPERTY &       property
)
{
    PAGED_CODE();

    property.InterfaceNumber = layout.InterfaceNumber;
    property.AlternateSetting = Layout.AlternateSetting;
    property.EndpointNumber = layout.EndpointAddress;
    property.BytesPerBlock = Layout.Channels * Layout.BytesPerSample;
    property.MaxSamplesPerPacket = Layout.MaxPacketSize / (Layout.Channels * Layout.BytesPerSample);
    property.BytesPerSample = Layout.BytesPerSample;
    property.ValidBitsPerSample = Layout.ValidBitsPerSample;
    property.PacketsPerSec = Layout.PacketsPerSecond;
    property.SamplesPerPacket = sampleRate / Layout.PacketsPerSecond;
    property.UsbChannels = Layout.Channels;
    property.ChannelNames = layout.ChannelNames;
    property.IsoPacketSize = Layout.MaxPacketSize;
    property.CalcMaxSampleRate = (ULONG)Layout.PacketsPerSecond * Layout.MaxPacketSize / (Layout.Channels * Layout.BytesPerSample);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS USBAudioStreamInterfaceGroup::ActivateAudioInterface(
    AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
    ULONG                       desiredSampleRate,
    bool                        forceSetSampleRate
)
{
    ULONG sampleRate = 0;
    ULONG nearestSampleRate = desiredSampleRate;

    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! Entry");
    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DESCRIPTOR, " - desired sample rate %u", desiredSampleRate);

    RETURN_NTSTATUS_IF_FAILED(GetNearestSupportedSampleRate(audioStreamPropertySet, nearestSampleRate));
    RETURN_NTSTATUS_IF_TRUE(nearestSampleRate != desiredSampleRate, STATUS_INVALID_PARAMETER);


    RETURN_NTSTATUS_IF_FAILED(GetCurrentSampleFrequency(sampleRate));

    // An external clock sets the rate. Going on with a different one would play at the wrong speed.
    RETURN_NTSTATUS_IF_TRUE((sampleRate != desiredSampleRate) && !CanSetSampleFrequency(), STATUS_NOT_SUPPORTED);

    if (((sampleRate != desiredSampleRate) || forceSetSampleRate) && CanSetSampleFrequency())
    {
        // If this fails, the device keeps its old rate, and that is the one to use.
        NTSTATUS status = ControlRequestSetSampleFrequency(m_deviceContext, Layout.ControlInterface, m_targetClockSourceID, desiredSampleRate);
        if (NT_SUCCESS(status))
        {
            sampleRate = desiredSampleRate;
        }
        else
        {
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_DESCRIPTOR, " - could not set the sample rate to %u, using %u, %!STATUS!", desiredSampleRate, sampleRate, status);
        }
    }

    Ka6FillStreamProperty(Layout.Input, sampleRate, audioStreamPropertySet.InputProperty);
    Ka6FillStreamProperty(Layout.Output, sampleRate, audioStreamPropertySet.OutputProperty);

    audioStreamPropertySet.FeedbackProperty.FeedbackInterfaceNumber = Layout.Output.InterfaceNumber;
    audioStreamPropertySet.FeedbackProperty.FeedbackAlternateSetting = Layout.AlternateSetting;
    audioStreamPropertySet.FeedbackProperty.FeedbackEndpointNumber = Layout.FeedbackEndpoint;
    audioStreamPropertySet.FeedbackProperty.FeedbackInterval = Layout.FeedbackInterval;

    audioStreamPropertySet.AudioProperty.SampleRate = sampleRate;
    audioStreamPropertySet.AudioProperty.CurrentSampleFormat = UACSampleFormat::UAC_SAMPLE_FORMAT_PCM;
    audioStreamPropertySet.AudioProperty.SampleType = UACSampleType::UACSTInt32LSB; // The 24 bits are at the top

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! Exit, %u", sampleRate);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS USBAudioStreamInterfaceGroup::QueryRangeAttributeAll(
    AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet
)
{
    UCHAR pin = 0;

    PAGED_CODE();

    // Audio starts on the internal clock. Ka6.cpp goes back to S/PDIF if the user chose it.
    RETURN_NTSTATUS_IF_FAILED(ControlRequestGetClockSelector(m_deviceContext, Layout.ControlInterface, Layout.ClockSelector, pin));
    if (pin != Layout.ClockSelectorPinInternal)
    {
        RETURN_NTSTATUS_IF_FAILED(ControlRequestSetClockSelector(m_deviceContext, Layout.ControlInterface, Layout.ClockSelector, Layout.ClockSelectorPinInternal));
    }
    RETURN_NTSTATUS_IF_FAILED(UpdateTargetClockSource());

    audioStreamPropertySet.AudioProperty.SupportedSampleRate = 0;
    for (ULONG index = 0; index < c_SampleRateCount; ++index)
    {
        if ((c_SampleRateList[index] >= Layout.MinSampleRate) && (c_SampleRateList[index] <= Layout.MaxSampleRate))
        {
            audioStreamPropertySet.AudioProperty.SupportedSampleRate |= 1UL << index;
        }
    }

    audioStreamPropertySet.AudioProperty.SupportedSampleFormats = 1UL << toULong(UACSampleFormat::UAC_SAMPLE_FORMAT_PCM);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS USBAudioStreamInterfaceGroup::GetCurrentSampleFrequency(
    ULONG & sampleRate
)
{
    PAGED_CODE();

    sampleRate = 0;
    return ControlRequestGetSampleFrequency(m_deviceContext, Layout.ControlInterface, m_targetClockSourceID, sampleRate);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS USBAudioStreamInterfaceGroup::UpdateTargetClockSource()
{
    UCHAR pin = 0;

    PAGED_CODE();

    RETURN_NTSTATUS_IF_FAILED(ControlRequestGetClockSelector(m_deviceContext, Layout.ControlInterface, Layout.ClockSelector, pin));
    switch (pin)
    {
    case Layout.ClockSelectorPinInternal:
        m_targetClockSourceID = Layout.ClockSourceInternal;
        break;
    case Layout.ClockSelectorPinExternal:
        m_targetClockSourceID = Layout.ClockSourceExternal;
        break;
    default:
        RETURN_NTSTATUS_IF_FAILED(STATUS_UNSUCCESSFUL);
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
bool USBAudioStreamInterfaceGroup::CanSetSampleFrequency()
{
    PAGED_CODE();

    return m_targetClockSourceID == Layout.ClockSourceInternal;
}

_Use_decl_annotations_
PAGED_CODE_SEG
ULONG
USBAudioStreamInterfaceGroup::GetMaxPacketSize(
    IsoDirection direction
)
{
    PAGED_CODE();

    return (direction == IsoDirection::Feedback) ? Layout.FeedbackPacketSize : Layout.MaxPacketSize;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
USBAudioStreamInterfaceGroup::GetNearestSupportedSampleRate(
    const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
    ULONG &                           sampleRate
)
{
    ULONG nearest = 0;

    PAGED_CODE();

    // The list is in ascending order.
    for (ULONG index = 0; index < c_SampleRateCount; ++index)
    {
        if (audioStreamPropertySet.AudioProperty.SupportedSampleRate & (1UL << index))
        {
            nearest = c_SampleRateList[index];
            if (nearest >= sampleRate)
            {
                break;
            }
        }
    }

    sampleRate = nearest;

    return STATUS_SUCCESS;
}

// ======================================================================

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioConfiguration * USBAudioConfiguration::Create(
    PDEVICE_CONTEXT        deviceContext,
    PUSB_DEVICE_DESCRIPTOR usbDeviceDescriptor
)
{
    PAGED_CODE();

    return new (POOL_FLAG_NON_PAGED, DRIVER_TAG) USBAudioConfiguration(deviceContext, usbDeviceDescriptor);
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioConfiguration::USBAudioConfiguration(PDEVICE_CONTEXT deviceContext, PUSB_DEVICE_DESCRIPTOR usbDeviceDescriptor)
    : m_deviceContext(deviceContext), m_usbDeviceDescriptor(usbDeviceDescriptor), m_usbAudioStreamInterfaceGroup(deviceContext)
{
    PAGED_CODE();
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioConfiguration::~USBAudioConfiguration()
{
    PAGED_CODE();
}

_Use_decl_annotations_
NONPAGED_CODE_SEG
bool USBAudioConfiguration::HasInterruptDataMessageInterfaces() const
{
    return m_isInterruptDataMessageInterfaceExists;
}

_Use_decl_annotations_
PAGED_CODE_SEG
USBAudioStreamInterfaceGroup * USBAudioConfiguration::GetStreamInterfaceGroup()
{
    PAGED_CODE();

    return &m_usbAudioStreamInterfaceGroup;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS USBAudioConfiguration::CheckLayout(
    PUSB_CONFIGURATION_DESCRIPTOR usbConfigurationDescriptor
)
{
    static const struct
    {
        UCHAR  InterfaceNumber;
        UCHAR  AlternateSetting;
        UCHAR  EndpointAddress;
        UCHAR  Interval;
        USHORT MaxPacketSize;
    } expected[] = {
        {Layout.Output.InterfaceNumber, Layout.AlternateSetting, Layout.Output.EndpointAddress, 1, Layout.MaxPacketSize},
        {Layout.Output.InterfaceNumber, Layout.AlternateSetting, Layout.FeedbackEndpoint, Layout.FeedbackInterval, Layout.FeedbackPacketSize},
        {Layout.Input.InterfaceNumber, Layout.AlternateSetting, Layout.Input.EndpointAddress, 1, Layout.MaxPacketSize},
    };
    const PUCHAR bytes = (PUCHAR)usbConfigurationDescriptor;
    const ULONG  totalLength = usbConfigurationDescriptor->wTotalLength;
    UCHAR        interfaceNumber = 0xff;
    UCHAR        alternateSetting = 0xff;
    ULONG        found = 0;

    PAGED_CODE();

    for (ULONG offset = 0; offset < totalLength;)
    {
        const ULONG left = totalLength - offset;
        const auto  common = (PUSB_COMMON_DESCRIPTOR)&bytes[offset];

        RETURN_NTSTATUS_IF_TRUE(left < sizeof(USB_COMMON_DESCRIPTOR), STATUS_DEVICE_DATA_ERROR);
        RETURN_NTSTATUS_IF_TRUE((common->bLength < sizeof(USB_COMMON_DESCRIPTOR)) || (common->bLength > left), STATUS_DEVICE_DATA_ERROR);

        if ((common->bDescriptorType == USB_INTERFACE_DESCRIPTOR_TYPE) && (common->bLength >= sizeof(USB_INTERFACE_DESCRIPTOR)))
        {
            interfaceNumber = ((PUSB_INTERFACE_DESCRIPTOR)common)->bInterfaceNumber;
            alternateSetting = ((PUSB_INTERFACE_DESCRIPTOR)common)->bAlternateSetting;
        }
        else if ((common->bDescriptorType == USB_ENDPOINT_DESCRIPTOR_TYPE) && (common->bLength >= sizeof(USB_ENDPOINT_DESCRIPTOR)))
        {
            const auto endpoint = (PUSB_ENDPOINT_DESCRIPTOR)common;
            for (ULONG index = 0; index < ARRAYSIZE(expected); index++)
            {
                if ((expected[index].InterfaceNumber == interfaceNumber) && (expected[index].AlternateSetting == alternateSetting) &&
                    (expected[index].EndpointAddress == endpoint->bEndpointAddress) && (expected[index].Interval == endpoint->bInterval) &&
                    (expected[index].MaxPacketSize == endpoint->wMaxPacketSize))
                {
                    found |= 1UL << index;
                }
            }
        }
        offset += common->bLength;
    }

    if (found != (1UL << ARRAYSIZE(expected)) - 1)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DESCRIPTOR, "This is not the layout of a Komplete Audio 6 Mk1, found 0x%x", found);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
USBAudioConfiguration::ParseDescriptors(PUSB_CONFIGURATION_DESCRIPTOR usbConfigurationDescriptor)
{
    PAGED_CODE();

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! Entry");

    RETURN_NTSTATUS_IF_TRUE(usbConfigurationDescriptor == nullptr, STATUS_INVALID_PARAMETER);
    RETURN_NTSTATUS_IF_FAILED(CheckLayout(usbConfigurationDescriptor));

    m_deviceContext->VendorId = m_usbDeviceDescriptor->idVendor;
    m_deviceContext->ProductId = m_usbDeviceDescriptor->idProduct;
    m_deviceContext->DeviceRelease = m_usbDeviceDescriptor->bcdDevice;
    m_deviceContext->DeviceClass = USB_AUDIO_CLASS;
    m_deviceContext->DeviceProtocol = NS_USBAudio0200::AF_VERSION_02_00;

    if (m_deviceContext->DeviceName == nullptr)
    {
        NTSTATUS status = GetStringDescriptor(m_usbDeviceDescriptor->iProduct, m_deviceContext->DeviceNameMemory, m_deviceContext->DeviceName);
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, " - product name %!STATUS!", status);
    }
    // A longer name is cut off, which is fine.
    (void)RtlStringCchCopyW(m_deviceContext->ProductName, UAC_MAX_PRODUCT_NAME_LENGTH, (m_deviceContext->DeviceName != nullptr) ? m_deviceContext->DeviceName : DEFAULT_PRODUCT_NAME);

    if ((m_deviceContext->SerialNumber == nullptr) && (m_usbDeviceDescriptor->iSerialNumber != 0))
    {
        NTSTATUS status = GetStringDescriptor(m_usbDeviceDescriptor->iSerialNumber, m_deviceContext->SerialNumberMemory, m_deviceContext->SerialNumber);
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, " - serial number %!STATUS!", status);
    }

    m_deviceContext->InterruptMessageProperty.IsValid = true;
    m_deviceContext->InterruptMessageProperty.InterfaceNumber = Layout.ControlInterface;
    m_deviceContext->InterruptMessageProperty.EndpointNumber = Layout.InterruptEndpoint;
    m_deviceContext->InterruptMessageProperty.Interval = Layout.InterruptInterval;
    m_isInterruptDataMessageInterfaceExists = true;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! Exit");

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS USBAudioConfiguration::QueryDeviceFeatures()
{
    UCHAR pin = 0;

    PAGED_CODE();

    RETURN_NTSTATUS_IF_FAILED(ControlRequestGetClockSelector(m_deviceContext, Layout.ControlInterface, Layout.ClockSelector, pin));
    if (pin == 0)
    {
        RETURN_NTSTATUS_IF_FAILED(ControlRequestSetClockSelector(m_deviceContext, Layout.ControlInterface, Layout.ClockSelector, Layout.ClockSelectorPinInternal));
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
USBAudioConfiguration::GetChannelName(
    UCHAR       channelNames,
    ULONG       channel,
    WDFMEMORY & memory,
    PWSTR &     channelName
)
{
    PAGED_CODE();

    memory = nullptr;
    channelName = nullptr;

    if (channelNames == InvalidString)
    {
        return STATUS_NOT_SUPPORTED;
    }

    return GetStringDescriptor((UCHAR)(channelNames + channel), memory, channelName);
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
USBAudioConfiguration::GetStereoChannelName(
    UCHAR       channelNames,
    ULONG       channel,
    WDFMEMORY & memory,
    PWSTR &     channelName
)
{
    WDFMEMORY             leftMemory = nullptr;
    WDFMEMORY             rightMemory = nullptr;
    PWSTR                 leftChannelName = nullptr;
    PWSTR                 rightChannelName = nullptr;
    WDF_OBJECT_ATTRIBUTES attributes;

    PAGED_CODE();

    memory = nullptr;
    channelName = nullptr;

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! Entry");

    auto getStereoChannelNameScope = wil::scope_exit([&]() {
        if (leftMemory != nullptr)
        {
            WdfObjectDelete(leftMemory);
            leftMemory = nullptr;
        }

        if (rightMemory != nullptr)
        {
            WdfObjectDelete(rightMemory);
            rightMemory = nullptr;
        }
        leftChannelName = nullptr;
        rightChannelName = nullptr;
    });

    RETURN_NTSTATUS_IF_FAILED(GetChannelName(channelNames, channel, leftMemory, leftChannelName));
    RETURN_NTSTATUS_IF_FAILED(GetChannelName(channelNames, channel + 1, rightMemory, rightChannelName));

    size_t bufferSize = 0;
    size_t nameLength = 0;

    WdfMemoryGetBuffer(leftMemory, &bufferSize);
    RETURN_NTSTATUS_IF_FAILED(RtlStringCbLengthW(leftChannelName, bufferSize, &nameLength));
    ULONG leftLength = (ULONG)(nameLength / sizeof(WCHAR));

    WdfMemoryGetBuffer(rightMemory, &bufferSize);
    RETURN_NTSTATUS_IF_FAILED(RtlStringCbLengthW(rightChannelName, bufferSize, &nameLength));
    ULONG rightLength = (ULONG)(nameLength / sizeof(WCHAR));

    ULONG length = leftLength + rightLength + 1 /* "/" */ + 1;
    ULONG index = 0;
    ULONG indexLast;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = m_deviceContext->Device;
    RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, length * sizeof(WCHAR), &memory, (PVOID *)&channelName));

    for (index = 0; (index < leftLength) && (index < rightLength); index++)
    {
        if (leftChannelName[index] != rightChannelName[index])
        {
            break;
        }
    }

    // Don't split a number: "Output 11" and "Output 12" become "Output 11/12", not "Output 11/2".
    auto isDigit = [](WCHAR character) { return (character >= L'0') && (character <= L'9'); };
    if (((index < leftLength) && isDigit(leftChannelName[index])) || ((index < rightLength) && isDigit(rightChannelName[index])))
    {
        while ((index > 0) && isDigit(leftChannelName[index - 1]))
        {
            index--;
        }
    }

    RtlStringCchCopyNW(channelName, length, leftChannelName, index);
    indexLast = index;

    if ((index != leftLength) || (index != rightLength))
    {
        if (leftLength > index)
        {
            RtlStringCchCatNW(channelName, length, &(leftChannelName[index]), leftLength - index);
        }
        RtlStringCchCatNW(channelName, length, L"/", 1);
        if (rightLength > indexLast)
        {
            RtlStringCchCatNW(channelName, length, &(rightChannelName[indexLast]), rightLength - indexLast);
        }
    }

    TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_DESCRIPTOR, " - channel names %u, channel %d, %ws, %ws, %ws", channelNames, channel, leftChannelName, rightChannelName, channelName);

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DESCRIPTOR, "%!FUNC! Exit");

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
PAGED_CODE_SEG
NTSTATUS
USBAudioConfiguration::GetStringDescriptor(
    UCHAR       index,
    WDFMEMORY & memory,
    PWSTR &     string
)
{
    NTSTATUS              status = STATUS_SUCCESS;
    USHORT                characters = 0;
    WDF_OBJECT_ATTRIBUTES attributes;

    PAGED_CODE();

    memory = nullptr;
    string = nullptr;

    RETURN_NTSTATUS_IF_FAILED(WdfUsbTargetDeviceQueryString(m_deviceContext->UsbDevice, nullptr, nullptr, nullptr, &characters, index, Ka6LanguageId));
    RETURN_NTSTATUS_IF_TRUE(characters == 0, STATUS_NO_DATA_DETECTED);

    // Zeroed and one character longer, so the string always ends.
    const size_t bufferSize = ((size_t)characters + 1) * sizeof(WCHAR);

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = m_deviceContext->UsbDevice;
    RETURN_NTSTATUS_IF_FAILED(WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, bufferSize, &memory, (PVOID *)&string));
    RtlZeroMemory(string, bufferSize);

    status = WdfUsbTargetDeviceQueryString(m_deviceContext->UsbDevice, nullptr, nullptr, (PUSHORT)string, &characters, index, Ka6LanguageId);
    if (!NT_SUCCESS(status))
    {
        WdfObjectDelete(memory);
        memory = nullptr;
        string = nullptr;
    }

    return status;
}
