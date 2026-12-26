// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// Implements control transfers for USB device.

#include "Driver.h"
#include "Device.h"
#include "DeviceControl.h"
#include "Public.h"
#include "Common.h"
#include "USBAudio.h"
#include "USBAudioConfiguration.h"
#include "ErrorStatistics.h"

#ifndef __INTELLISENSE__
#include "DeviceControl.tmh"
#endif

// Reads or changes one setting of a clock or feature unit.
__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
static NTSTATUS
ControlRequest(
    _In_ PDEVICE_CONTEXT                         deviceContext,
    _In_ bool                                    isRead,
    _In_ UCHAR                                   entityID,
    _In_ ULONG                                   controlSelector,
    _In_ UCHAR                                   channel,
    _Inout_updates_bytes_(dataBufferLength) PVOID dataBuffer,
    _In_ ULONG                                   dataBufferLength
)
{
    constexpr ULONG     maxRetry = 3;
    constexpr ULONGLONG requestInterval = 10ULL * 10000ULL; // some devices answer wrongly without a pause between requests
    const USHORT        value = static_cast<USHORT>((controlSelector << 8) | channel);
    const USHORT        index = static_cast<USHORT>((entityID << 8) | Layout.ControlInterface);
    NTSTATUS            status = STATUS_SUCCESS;
    WDFMEMORY           urbMemory = nullptr;
    ULONG               timeoutMs = 5000;
    bool                babbled = false;

    PAGED_CODE();

    auto sleep = [](LONGLONG time) {
        LARGE_INTEGER interval;
        interval.QuadPart = -time;
        KeDelayExecutionThread(KernelMode, FALSE, &interval);
    };

    RETURN_NTSTATUS_IF_FAILED(WdfUsbTargetDeviceCreateUrb(deviceContext->UsbDevice, nullptr, &urbMemory, nullptr));
    auto deleteUrb = wil::scope_exit([&]() { WdfObjectDelete(urbMemory); });
    PURB urb = static_cast<PURB>(WdfMemoryGetBuffer(urbMemory, nullptr));

    for (ULONG retry = 0; retry < maxRetry; ++retry)
    {
        UsbBuildVendorRequest(
            urb,
            URB_FUNCTION_CLASS_INTERFACE,
            sizeof(_URB_CONTROL_VENDOR_OR_CLASS_REQUEST),
            isRead ? (USBD_SHORT_TRANSFER_OK | USBD_TRANSFER_DIRECTION_IN) : 0,
            0,
            NS_USBAudio0200::CUR,
            value,
            index,
            dataBuffer,
            nullptr,
            dataBufferLength,
            nullptr
        );

        const ULONGLONG sinceLastRequest = KeQueryInterruptTime() - deviceContext->LastVendorRequestTime;
        if (sinceLastRequest < requestInterval)
        {
            sleep(requestInterval - sinceLastRequest);
        }
        deviceContext->LastVendorRequestTime = KeQueryInterruptTime();

        status = SendUrbSyncWithTimeout(deviceContext, urb, timeoutMs);
        if (NT_SUCCESS(status))
        {
            if (!babbled)
            {
                break;
            }
            // The device sent too much the last time. Let it settle and ask once more.
            babbled = false;
            sleep(100LL * 10000LL);
            continue;
        }

        const USBD_STATUS urbStatus = urb->UrbControlVendorClassRequest.Hdr.Status;
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_CTRLREQUEST, "control request failed, read %d, value %04x, index %04x, Status %!STATUS! ,URB status 0x%x", isRead, value, index, status, urbStatus);
        if (urbStatus == USBD_STATUS_STALL_PID)
        {
            break;
        }
        if (status != STATUS_DEVICE_BUSY)
        {
            deviceContext->ErrorStatistics->LogErrorOccurrence(ErrorStatus::VendorControlFailed, 0);
        }
        if ((status == STATUS_NO_SUCH_DEVICE) || (status == STATUS_DEVICE_DOES_NOT_EXIST))
        {
            break;
        }
        if (urbStatus == USBD_STATUS_BABBLE_DETECTED)
        {
            if (retry == maxRetry - 1)
            {
                status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            babbled = true;
            sleep(100LL * 10000LL);
        }
        else if (retry == 0)
        {
            timeoutMs = 1000;
        }
        else
        {
            break;
        }
    }

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS ControlRequestGetSampleFrequency(
    PDEVICE_CONTEXT deviceContext,
    UCHAR           clockSourceID,
    ULONG    &      sampleRate
)
{
    PAGED_CODE();

    sampleRate = 0;
    return ControlRequest(deviceContext, true, clockSourceID, NS_USBAudio0200::CS_SAM_FREQ_CONTROL, 0, &sampleRate, sizeof(sampleRate));
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS ControlRequestSetSampleFrequency(
    PDEVICE_CONTEXT deviceContext,
    UCHAR           clockSourceID,
    ULONG           sampleRate
)
{
    PAGED_CODE();

    return ControlRequest(deviceContext, false, clockSourceID, NS_USBAudio0200::CS_SAM_FREQ_CONTROL, 0, &sampleRate, sizeof(sampleRate));
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS ControlRequestGetClockSelector(
    PDEVICE_CONTEXT deviceContext,
    UCHAR           clockSelectorID,
    UCHAR    &      clockSelectorIndex
)
{
    PAGED_CODE();

    clockSelectorIndex = 0;
    return ControlRequest(deviceContext, true, clockSelectorID, NS_USBAudio0200::CX_CLOCK_SELECTOR_CONTROL, 0, &clockSelectorIndex, sizeof(clockSelectorIndex));
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS ControlRequestSetClockSelector(
    PDEVICE_CONTEXT deviceContext,
    UCHAR           clockSelectorID,
    UCHAR           clockSelectorIndex
)
{
    PAGED_CODE();

    return ControlRequest(deviceContext, false, clockSelectorID, NS_USBAudio0200::CX_CLOCK_SELECTOR_CONTROL, 0, &clockSelectorIndex, sizeof(clockSelectorIndex));
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS ControlRequestGetClockValid(
    PDEVICE_CONTEXT deviceContext,
    UCHAR           clockSourceID,
    bool     &      isValid
)
{
    PAGED_CODE();

    UCHAR current = 0;
    const NTSTATUS status = ControlRequest(deviceContext, true, clockSourceID, NS_USBAudio0200::CS_CLOCK_VALID_CONTROL, 0, &current, sizeof(current));
    isValid = NT_SUCCESS(status) ? (current != 0) : false;

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS ControlRequestGetMute(
    PDEVICE_CONTEXT deviceContext,
    UCHAR           featureUnitID,
    UCHAR           channel,
    bool     &      mute
)
{
    PAGED_CODE();

    UCHAR current = 0;
    const NTSTATUS status = ControlRequest(deviceContext, true, featureUnitID, NS_USBAudio0200::FU_MUTE_CONTROL, channel, &current, sizeof(current));
    mute = NT_SUCCESS(status) ? (current != 0) : true;

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS ControlRequestSetMute(
    PDEVICE_CONTEXT deviceContext,
    UCHAR           featureUnitID,
    UCHAR           channel,
    bool            mute
)
{
    PAGED_CODE();

    UCHAR current = mute ? 1 : 0;
    return ControlRequest(deviceContext, false, featureUnitID, NS_USBAudio0200::FU_MUTE_CONTROL, channel, &current, sizeof(current));
}
