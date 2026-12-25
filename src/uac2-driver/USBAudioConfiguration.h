// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    USBAudioConfiguration.h

Abstract:

    The Komplete Audio 6's audio layout, and the requests that set its clock and sample rate.

    The layout never changes, so it is written down here instead of being worked out from the USB
    descriptors. USBAudioConfiguration::ParseDescriptors checks that the device really has it.
    docs/ka6-descriptor.txt in the project folder has the full descriptors.

Environment:

    Kernel-mode Driver Framework

--*/

#ifndef _USB_AUDIO_CONFIGURATION_H_
#define _USB_AUDIO_CONFIGURATION_H_

#include <acx.h>
#include "UAC_User.h"
#include "USBAudio.h"
#include "USBAudioDataFormat.h"

// One direction of audio. Both use alternate setting 1: 6 channels of 24-bit PCM in 4 bytes.
struct KA6_STREAM_LAYOUT
{
    UCHAR  InterfaceNumber;
    UCHAR  EndpointAddress;
    UCHAR  ChannelNames; // String index of the first channel's name
    UCHAR  TerminalID;
    USHORT TerminalType;
};

constexpr UCHAR  Ka6ControlInterface = 0;
constexpr UCHAR  Ka6InterruptEndpoint = 0x84;
constexpr UCHAR  Ka6InterruptInterval = 1;
constexpr UCHAR  Ka6StreamAlternateSetting = 1;
constexpr UCHAR  Ka6Channels = 6;
constexpr ULONG  Ka6BytesPerSample = 4;
constexpr ULONG  Ka6ValidBitsPerSample = 24;
constexpr USHORT Ka6MaxPacketSize = 360;
constexpr ULONG  Ka6PacketsPerSecond = 8000;
constexpr UCHAR  Ka6FeedbackEndpoint = 0x81; // On the output interface
constexpr USHORT Ka6FeedbackPacketSize = 4;
constexpr UCHAR  Ka6FeedbackInterval = 4; // Every 2^(4-1) = 8 microframes

constexpr UCHAR Ka6ClockSourceInternal = 0x28;
constexpr UCHAR Ka6ClockSourceExternal = 0x29; // S/PDIF
constexpr UCHAR Ka6ClockSelector = 0x2a;
constexpr UCHAR Ka6ClockSelectorPinInternal = 1;
constexpr UCHAR Ka6ClockSelectorPinExternal = 2;

constexpr KA6_STREAM_LAYOUT Ka6OutputLayout{1, 0x01, 0x10, 0x14, NS_USBAudio0200::SPEAKER};
constexpr KA6_STREAM_LAYOUT Ka6InputLayout{2, 0x82, 0x1c, 0x01, NS_USBAudio0200::MICROPHONE};

// The input and output streams, which share one clock.
class USBAudioStreamInterfaceGroup
{
  public:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    USBAudioStreamInterfaceGroup(
        _In_ PDEVICE_CONTEXT deviceContext
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    virtual ~USBAudioStreamInterfaceGroup();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS Initialize();

    // Checks the request, sets the sample rate and fills in audioStreamPropertySet. Changes nothing if it fails.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS ActivateAudioInterface(
        _Inout_ AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
        _In_ ULONG                          desiredSampleRate,
        _In_ ULONG                          desiredFormatType,
        _In_ ULONG                          desiredFormat,
        _In_ ULONG                          inputDesiredBytesPerSample,
        _In_ ULONG                          inputDesiredValidBitsPerSample,
        _In_ ULONG                          outputDesiredBytesPerSample,
        _In_ ULONG                          outputDesiredValidBitsPerSample,
        _In_ bool                           forceSetSampleRate
    );

    // Puts the KA6 on its internal clock and fills in the sample rates and formats it has.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS QueryRangeAttributeAll(
        _Inout_ AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    USBAudioDataFormatManager *
    GetUSBAudioDataFormatManager(
        _In_ bool isInput
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool HasInputIsochronousInterface() const;

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool HasOutputIsochronousInterface() const;

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool HasFeedbackIsochronousInterface() const;

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool HasInputAndOutputIsochronousInterfaces() const;

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetStreamChannelInfo(
        _In_ bool                              isInput,
        _In_ const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
        _Out_ UCHAR &                          numOfChannels,
        _Out_ USHORT &                         terminalType,
        _Out_ UCHAR &                          terminalID,
        _Out_ UCHAR &                          volumeUnitID,
        _Out_ UCHAR &                          muteUnitID
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetStreamChannelInfoAdjusted(
        _In_ bool                              isInput,
        _In_ const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
        _Out_ UCHAR &                          numOfChannels,
        _Out_ USHORT &                         terminalType,
        _Out_ UCHAR &                          terminalID,
        _Out_ UCHAR &                          volumeUnitID,
        _Out_ UCHAR &                          muteUnitID
    );

    // The number of stereo pairs, each of which is a Windows device.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetStreamDevices(
        _In_ bool                              isInput,
        _In_ const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
        _Out_ ULONG &                          numOfDevices
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetStreamDevicesAdjusted(
        _In_ bool                              isInput,
        _In_ const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
        _Out_ ULONG &                          numOfDevices
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetStreamChannels(
        _In_ bool                              isInput,
        _In_ const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
        _Out_ UCHAR &                          numOfChannels
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ULONG
    GetMaxPacketSize(
        _In_ IsoDirection direction
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetMaxSupportedValidBitsPerSample(
        _In_ bool     isInput,
        _In_ ULONG    desiredFormatType,
        _In_ ULONG    desiredFormat,
        _Out_ ULONG & maxSupportedBytesPerSample,
        _Out_ ULONG & maxSupportedValidBitsPerSample
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetNearestSupportedValidBitsPerSamples(
        _In_ bool       isInput,
        _In_ ULONG      desiredFormatType,
        _In_ ULONG      desiredFormat,
        _Inout_ ULONG & nearestSupportedBytesPerSample,
        _Inout_ ULONG & nearestSupportedValidBitsPerSample
    );

    // The next rate up that the KA6 has, or its highest.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetNearestSupportedSampleRate(
        _In_ const AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
        _Inout_ ULONG &                        sampleRate
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS GetCurrentSampleFrequency(
        _Out_ ULONG & sampleRate
    );

    // Reads whether the KA6 is on its internal clock or on S/PDIF, and uses that clock from now on.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS UpdateTargetClockSource();

    // False on the S/PDIF clock, whose rate comes from the other device.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool CanSetSampleFrequency();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ULONG GetGroupIndex();

  protected:
    PDEVICE_CONTEXT           m_deviceContext{nullptr};
    USBAudioDataFormatManager m_inputUsbAudioDataFormatManager;
    USBAudioDataFormatManager m_outputUsbAudioDataFormatManager;
    UCHAR                     m_targetClockSourceID{Ka6ClockSourceInternal};
};

class USBAudioConfiguration
{
  public:
    enum
    {
        InvalidID = 0x00,
        InvalidString = 0x00,
    };

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    USBAudioConfiguration(
        _In_ PDEVICE_CONTEXT        deviceContext,
        _In_ PUSB_DEVICE_DESCRIPTOR usbDeviceDescriptor
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    virtual ~USBAudioConfiguration();

    // Checks that the device has the KA6's layout and reads its name and serial number.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS ParseDescriptors(
        _In_ PUSB_CONFIGURATION_DESCRIPTOR usbConfigurationDescriptor
    );

    // Makes sure that a clock is selected. STATUS_DEVICE_BUSY just after the KA6 is plugged in means try again.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS QueryDeviceFeatures();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS GetChannelName(
        _In_ UCHAR        channelNames,
        _In_ ULONG        channel,
        _Out_ WDFMEMORY & channelMemory,
        _Out_ PWSTR &     channelName
    );

    // "Input 1" and "Input 2" become "Input 1/2".
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS GetStereoChannelName(
        _In_ UCHAR        channelNames,
        _In_ ULONG        channel,
        _Out_ WDFMEMORY & memory,
        _Out_ PWSTR &     channelName
    );

    // False until ParseDescriptors has succeeded.
    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool HasInterruptDataMessageInterfaces() const;

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    USBAudioStreamInterfaceGroup * GetStreamInterfaceGroup();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    static USBAudioConfiguration * Create(
        _In_ PDEVICE_CONTEXT        deviceContext,
        _In_ PUSB_DEVICE_DESCRIPTOR usbDeviceDescriptor
    );

  protected:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    static NTSTATUS CheckLayout(
        _In_ PUSB_CONFIGURATION_DESCRIPTOR usbConfigurationDescriptor
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    GetStringDescriptor(
        _In_ UCHAR        index,
        _Out_ WDFMEMORY & memory,
        _Out_ PWSTR &     string
    );

    PDEVICE_CONTEXT              m_deviceContext{nullptr};
    PUSB_DEVICE_DESCRIPTOR       m_usbDeviceDescriptor{nullptr};
    USBAudioStreamInterfaceGroup m_usbAudioStreamInterfaceGroup;
    bool                         m_isInterruptDataMessageInterfaceExists{false};
};

#endif
