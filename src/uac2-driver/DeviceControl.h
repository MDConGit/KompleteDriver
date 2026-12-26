// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// Defines control transfers for USB device.

#ifndef _DEVICE_CONTROL_H_
#define _DEVICE_CONTROL_H_

#include <windef.h>
#include <ks.h>

#include "public.h"
#include "UAC_User.h"
#include "USBAudio.h"

EXTERN_C_START
#include "usbdi.h"
#include "usbdlib.h"
#include <wdfusb.h>

EXTERN_C_END

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
NTSTATUS ControlRequestGetSampleFrequency(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ UCHAR           clockSourceID,
    _Out_ ULONG &        sampleRate
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
NTSTATUS ControlRequestSetSampleFrequency(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ UCHAR           clockSourceID,
    _In_ ULONG           sampleRate
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
NTSTATUS ControlRequestGetClockSelector(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ UCHAR           clockSelectorID,
    _Out_ UCHAR &        clockSelectorIndex
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
NTSTATUS ControlRequestGetClockValid(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ UCHAR           clockSourceID,
    _Out_ bool &         isValid
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
NTSTATUS ControlRequestSetClockSelector(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ UCHAR           clockSelectorID,
    _In_ UCHAR           clockSelectorIndex
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
NTSTATUS ControlRequestGetMute(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ UCHAR           featureUnitID,
    _In_ UCHAR           channel,
    _Out_ bool &         mute
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
NTSTATUS ControlRequestSetMute(
    _In_ PDEVICE_CONTEXT deviceContext,
    _In_ UCHAR           featureUnitID,
    _In_ UCHAR           channel,
    _In_ bool            mute
);

#endif
