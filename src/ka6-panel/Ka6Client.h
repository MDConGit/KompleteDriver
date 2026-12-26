// Licensed under the MIT License
// Talks to the Komplete Audio 6 driver from user mode.

#pragma once

#include <windows.h>
#include <winioctl.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <setupapi.h>
#include <devpkey.h>
#include <string>
#include <vector>
#include "UAC_User.h"
#include "Ka6_User.h"

class Ka6Client
{
  public:
    ~Ka6Client() { Close(); }

    HANDLE Handle() const { return m_handle; }
    bool IsOpen() const { return m_handle != INVALID_HANDLE_VALUE; }

    void Close()
    {
        if (IsOpen())
        {
            CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
    }

    // Of the driver that Windows has installed for the device.
    const std::wstring & DriverVersion() const { return m_version; }

    // Finds the device by its USB ID. NI's own driver does not answer the info request, so it is never opened by mistake.
    bool Open()
    {
        Close();
        HDEVINFO devices = SetupDiGetClassDevsW(&KSCATEGORY_AUDIO, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devices == INVALID_HANDLE_VALUE)
        {
            return false;
        }
        SP_DEVICE_INTERFACE_DATA item{sizeof(item)};
        for (DWORD i = 0; !IsOpen() && SetupDiEnumDeviceInterfaces(devices, nullptr, &KSCATEGORY_AUDIO, i, &item); ++i)
        {
            DWORD size = 0;
            SetupDiGetDeviceInterfaceDetailW(devices, &item, nullptr, 0, &size, nullptr);
            if (size == 0)
            {
                continue;
            }
            std::vector<BYTE> buffer(size);
            auto *            detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(buffer.data());
            detail->cbSize = sizeof(*detail);
            SP_DEVINFO_DATA device{sizeof(device)};
            if (!SetupDiGetDeviceInterfaceDetailW(devices, &item, detail, size, nullptr, &device))
            {
                continue;
            }
            std::wstring path = detail->DevicePath;
            for (wchar_t & c : path)
            {
                c = static_cast<wchar_t>(towlower(c));
            }
            if (path.find(L"vid_17cc&pid_1001") == std::wstring::npos)
            {
                continue;
            }
            m_handle = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            KA6_DEVICE_INFO info{};
            if (IsOpen() && !Get(KSPROPERTY_KA6_DEVICE_INFO, info))
            {
                Close();
            }
            wchar_t     version[40] = L"-";
            DEVPROPTYPE type = 0;
            SetupDiGetDevicePropertyW(devices, &device, &DEVPKEY_Device_DriverVersion, &type, reinterpret_cast<BYTE *>(version), sizeof(version) - sizeof(wchar_t), nullptr, 0);
            m_version = version;
        }
        SetupDiDestroyDeviceInfoList(devices);
        return IsOpen();
    }

    template <typename T> bool Get(KSPROPERTY_KA6 id, T & value) { return Call(KSPROPSETID_Ka6, id, KSPROPERTY_TYPE_GET, &value, sizeof(value)); }
    template <typename T> bool Set(KSPROPERTY_KA6 id, T value) { return Call(KSPROPSETID_Ka6, id, KSPROPERTY_TYPE_SET, &value, sizeof(value)); }
    template <typename T> bool Get(KsPropertyUACLowLatencyAudio id, T & value) { return Call(KSPROPSETID_LowLatencyAudio, static_cast<ULONG>(id), KSPROPERTY_TYPE_GET, &value, sizeof(value)); }
    template <typename T> bool Set(KsPropertyUACLowLatencyAudio id, T value) { return Call(KSPROPSETID_LowLatencyAudio, static_cast<ULONG>(id), KSPROPERTY_TYPE_SET, &value, sizeof(value)); }

  private:
    // Leaves the reason for a failure in GetLastError.
    bool Call(const GUID & set, ULONG id, ULONG flags, void * value, DWORD size)
    {
        KSPROPERTY property{};
        property.Set = set;
        property.Id = id;
        property.Flags = flags;
        DWORD returned = 0;
        return DeviceIoControl(m_handle, IOCTL_KS_PROPERTY, &property, sizeof(property), value, size, &returned, nullptr) != FALSE;
    }

    HANDLE       m_handle{INVALID_HANDLE_VALUE};
    std::wstring m_version;
};
