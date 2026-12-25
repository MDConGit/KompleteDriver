// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================
// ASIO is a trademark and software of Steinberg Media Technologies GmbH

/*++

Module Name:

    UsbDevice.cpp

Abstract:

    This file communicates with device drivers that support USB devices.

Environment:

    ASIO Driver

--*/

#include "framework.h"
#include <new>
#include <devguid.h> // Device guids
#include <devioctl.h>
#include <ks.h>
#include <ksmedia.h>
#include <setupapi.h>
#include "USBDevice.h"
#include "print_.h"
#include <shlwapi.h>

// Sends one of our driver's requests. data is read from or written to, depending on flags.
static BOOL CallDriver(
    _In_ HANDLE                       deviceHandle,
    _In_ KsPropertyUACLowLatencyAudio id,
    _In_ ULONG                        flags,
    void *                            data = nullptr,
    _In_ ULONG                        size = 0,
    _Out_opt_ ULONG *                 returned = nullptr
)
{
    KSPROPERTY property{};
    ULONG      bytesReturned = 0;

    property.Set = KSPROPSETID_LowLatencyAudio;
    property.Flags = flags;
    property.Id = toInt(id);

    const BOOL result = DeviceIoControl(deviceHandle, IOCTL_KS_PROPERTY, &property, sizeof(property), data, size, &bytesReturned, nullptr);
    if (returned != nullptr)
    {
        *returned = bytesReturned;
    }
    return result;
}

// Reads a list whose size only the driver knows. The caller frees it with delete[] on UCHAR *.
template <typename Context, typename Item>
static BOOL GetList(
    _In_ HANDLE                       deviceHandle,
    _In_ KsPropertyUACLowLatencyAudio id,
    _In_ size_t                       headerSize,
    ULONG Context::*                  count,
    _Out_ Context **                  list
)
{
    ULONG size = 0;
    ULONG returned = 0;

    *list = nullptr;

    if (CallDriver(deviceHandle, id, KSPROPERTY_TYPE_GET, nullptr, 0, &size) || (GetLastError() != ERROR_MORE_DATA) || (size < sizeof(Context)))
    {
        return FALSE;
    }

    UCHAR * buffer = new (std::nothrow) UCHAR[size];
    if (buffer == nullptr)
    {
        return FALSE;
    }

    Context * context = (Context *)buffer;
    if (!CallDriver(deviceHandle, id, KSPROPERTY_TYPE_GET, buffer, size, &returned) ||
        (returned < headerSize) || (returned > size) ||
        (context->*count > (returned - headerSize) / sizeof(Item)))
    {
        delete[] buffer;
        return FALSE;
    }

    *list = context;
    return TRUE;
}

// Opens the first KA6 that our driver runs.
_Use_decl_annotations_
HANDLE OpenUsbDevice(
    const LPGUID  classGuid,
    const TCHAR * targetServiceName,
    const TCHAR * referenceString
)
{
    HDEVINFO deviceInfo = SetupDiGetClassDevs(classGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (deviceInfo == INVALID_HANDLE_VALUE)
    {
        return INVALID_HANDLE_VALUE;
    }

    HANDLE                   targetHandle = INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA interfaceData{};
    interfaceData.cbSize = sizeof(interfaceData);

    for (DWORD index = 0; (targetHandle == INVALID_HANDLE_VALUE) && SetupDiEnumDeviceInterfaces(deviceInfo, nullptr, classGuid, index, &interfaceData); index++)
    {
        DWORD           detailSize = 0;
        TCHAR           serviceName[128] = {0};
        SP_DEVINFO_DATA deviceInfoData{};
        deviceInfoData.cbSize = sizeof(deviceInfoData);

        SetupDiGetDeviceInterfaceDetail(deviceInfo, &interfaceData, nullptr, 0, &detailSize, &deviceInfoData);
        if ((GetLastError() != ERROR_INSUFFICIENT_BUFFER) || (detailSize == 0))
        {
            continue;
        }
        if (!SetupDiGetDeviceRegistryProperty(deviceInfo, &deviceInfoData, SPDRP_SERVICE, nullptr, (PBYTE)serviceName, sizeof(serviceName) - sizeof(TCHAR), nullptr) ||
            (_tcsicmp(serviceName, targetServiceName) != 0))
        {
            continue;
        }

        BYTE * buffer = new (std::nothrow) BYTE[detailSize];
        if (buffer == nullptr)
        {
            break;
        }

        PSP_DEVICE_INTERFACE_DETAIL_DATA detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA)buffer;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA);
        if (SetupDiGetDeviceInterfaceDetail(deviceInfo, &interfaceData, detail, detailSize, nullptr, nullptr) &&
            (StrStrI(detail->DevicePath, referenceString) != nullptr))
        {
            targetHandle = CreateFile(detail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            info_print_(_T("open %s: %p\n"), detail->DevicePath, targetHandle);
        }
        delete[] buffer;
    }

    SetupDiDestroyDeviceInfoList(deviceInfo);

    return targetHandle;
}

_Use_decl_annotations_
BOOL GetAudioProperty(
    HANDLE               deviceHandle,
    UAC_AUDIO_PROPERTY * audioProperty
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::GetAudioProperty, KSPROPERTY_TYPE_GET, audioProperty, sizeof(*audioProperty));
}

_Use_decl_annotations_
BOOL GetChannelInfo(
    HANDLE                          deviceHandle,
    PUAC_GET_CHANNEL_INFO_CONTEXT * channelInfo
)
{
    return GetList<UAC_GET_CHANNEL_INFO_CONTEXT, UAC_CHANNEL_INFO>(deviceHandle, KsPropertyUACLowLatencyAudio::GetChannelInfo, FIELD_OFFSET(UAC_GET_CHANNEL_INFO_CONTEXT, Channel), &UAC_GET_CHANNEL_INFO_CONTEXT::NumChannels, channelInfo);
}

_Use_decl_annotations_
BOOL GetClockInfo(
    HANDLE                        deviceHandle,
    PUAC_GET_CLOCK_INFO_CONTEXT * clockInfo
)
{
    return GetList<UAC_GET_CLOCK_INFO_CONTEXT, UAC_CLOCK_INFO>(deviceHandle, KsPropertyUACLowLatencyAudio::GetClockInfo, FIELD_OFFSET(UAC_GET_CLOCK_INFO_CONTEXT, ClockSource), &UAC_GET_CLOCK_INFO_CONTEXT::NumClockSource, clockInfo);
}

_Use_decl_annotations_
BOOL SetClockSource(
    HANDLE deviceHandle,
    ULONG  index
)
{
    UAC_SET_CLOCK_SOURCE_CONTEXT context = {index};
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::SetClockSource, KSPROPERTY_TYPE_SET, &context, sizeof(context));
}

_Use_decl_annotations_
BOOL ChangeSampleRate(
    HANDLE deviceHandle,
    ULONG  sampleRate
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::ChangeSampleRate, KSPROPERTY_TYPE_SET, &sampleRate, sizeof(sampleRate));
}

_Use_decl_annotations_
BOOL GetAsioOwnership(
    HANDLE deviceHandle
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::GetAsioOwnership, KSPROPERTY_TYPE_SET);
}

_Use_decl_annotations_
BOOL StartAsioStream(
    HANDLE deviceHandle
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::StartAsioStream, KSPROPERTY_TYPE_SET);
}

_Use_decl_annotations_
BOOL StopAsioStream(
    HANDLE deviceHandle
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::StopAsioStream, KSPROPERTY_TYPE_SET);
}

// The play buffer follows the request itself, so the caller leaves room for it at the front.
_Use_decl_annotations_
BOOL SetAsioBuffer(
    HANDLE  deviceHandle,
    UCHAR * driverPlayBufferWithKsProperty,
    ULONG   driverPlayBufferWithKsPropertySize,
    UCHAR * driverRecBuffer,
    ULONG   driverRecBufferSize
)
{
    PKSPROPERTY property = (PKSPROPERTY)driverPlayBufferWithKsProperty;
    ULONG       bytesReturned = 0;

    property->Set = KSPROPSETID_LowLatencyAudio;
    property->Flags = KSPROPERTY_TYPE_SET;
    property->Id = toInt(KsPropertyUACLowLatencyAudio::SetAsioBuffer);

    return DeviceIoControl(deviceHandle, IOCTL_KS_PROPERTY, property, driverPlayBufferWithKsPropertySize, driverRecBuffer, driverRecBufferSize, &bytesReturned, nullptr);
}

_Use_decl_annotations_
BOOL UnsetAsioBuffer(
    HANDLE deviceHandle
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::UnsetAsioBuffer, KSPROPERTY_TYPE_SET);
}

_Use_decl_annotations_
BOOL ReleaseAsioOwnership(
    HANDLE deviceHandle
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::ReleaseAsioOwnership, KSPROPERTY_TYPE_SET);
}

_Use_decl_annotations_
BOOL GetPeriodFrames(
    HANDLE deviceHandle,
    LONG * periodFrames
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::GetBufferPeriod, KSPROPERTY_TYPE_GET, periodFrames, sizeof(*periodFrames));
}

_Use_decl_annotations_
BOOL GetDriverLatency(
    HANDLE deviceHandle,
    LONG * inputFrames,
    LONG * outputFrames
)
{
    return CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::GetInputLatency, KSPROPERTY_TYPE_GET, inputFrames, sizeof(*inputFrames)) &&
           CallDriver(deviceHandle, KsPropertyUACLowLatencyAudio::GetOutputLatency, KSPROPERTY_TYPE_GET, outputFrames, sizeof(*outputFrames));
}
