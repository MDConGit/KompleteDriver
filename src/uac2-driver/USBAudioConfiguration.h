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
#include "DeviceLayout.h"
#include <acx.h>
#include "UAC_User.h"
#include "DeviceLayout.h"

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

    // Checks the request, sets the sample rate and fills in audioStreamPropertySet. Changes nothing if it fails.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS ActivateAudioInterface(
        _Inout_ AUDIO_STREAM_PROPERTY_SET & audioStreamPropertySet,
        _In_ ULONG                          desiredSampleRate,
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
    ULONG
    GetMaxPacketSize(
        _In_ IsoDirection direction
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

  protected:
    PDEVICE_CONTEXT           m_deviceContext{nullptr};
    UCHAR                     m_targetClockSourceID{Layout.ClockSourceInternal};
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
