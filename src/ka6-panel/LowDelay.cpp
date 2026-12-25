// Licensed under the MIT License
// The mixer uses the smallest block size that any open stream asks for, normally 10 ms. This keeps a silent stream open that asks
// for the smallest one, but only while another program uses the same device: an open stream stops the PC from going to sleep, and
// one on an input shows Windows' microphone icon.

#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <map>
#include <string>
#include "LowDelay.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")

using Microsoft::WRL::ComPtr;

namespace
{
constexpr wchar_t c_RunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t c_RunValue[] = L"Ka6LowDelay";
constexpr wchar_t c_Mutex[] = L"Local\\Ka6LowDelay";
constexpr wchar_t c_StopEvent[] = L"Local\\Ka6LowDelayStop";
constexpr DWORD   c_PollMs = 1000;
constexpr int     c_IdlePolls = 5; // how long to stay after the last program has stopped

struct Endpoint
{
    ComPtr<IMMDevice>             Device;
    ComPtr<IAudioSessionManager2> Sessions;
    ComPtr<IAudioClient3>         Silence;
    int                           Idle{};
    bool                          Seen{};
};

bool IsKa6(IMMDevice * device)
{
    ComPtr<IPropertyStore> properties;
    PROPVARIANT            name;
    PropVariantInit(&name);
    if (FAILED(device->OpenPropertyStore(STGM_READ, &properties)) || FAILED(properties->GetValue(PKEY_DeviceInterface_FriendlyName, &name)))
    {
        return false;
    }
    const bool found = (name.vt == VT_LPWSTR) && (std::wstring(name.pwszVal).find(L"Komplete Audio 6") != std::wstring::npos);
    PropVariantClear(&name);
    return found;
}

bool IsUsedByOthers(IAudioSessionManager2 * manager)
{
    ComPtr<IAudioSessionEnumerator> sessions;
    int                             count = 0;
    if (FAILED(manager->GetSessionEnumerator(&sessions)) || FAILED(sessions->GetCount(&count)))
    {
        return false;
    }
    for (int i = 0; i < count; ++i)
    {
        ComPtr<IAudioSessionControl>  session;
        ComPtr<IAudioSessionControl2> details;
        AudioSessionState             state{};
        DWORD                         process = 0;
        if (SUCCEEDED(sessions->GetSession(i, &session)) && SUCCEEDED(session->GetState(&state)) && (state == AudioSessionStateActive) &&
            SUCCEEDED(session.As(&details)) && (FAILED(details->GetProcessId(&process)) || (process != GetCurrentProcessId())))
        {
            return true;
        }
    }
    return false;
}

ComPtr<IAudioClient3> OpenSilence(IMMDevice * device)
{
    ComPtr<IAudioClient3> client;
    WAVEFORMATEX *        format = nullptr;
    UINT32                usual = 0, step = 0, smallest = 0, largest = 0;
    if (FAILED(device->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(client.GetAddressOf()))) || FAILED(client->GetMixFormat(&format)))
    {
        return nullptr;
    }
    // Nothing is ever written or read. An empty stream is silent, and it still sets the block size.
    const bool open = SUCCEEDED(client->GetSharedModeEnginePeriod(format, &usual, &step, &smallest, &largest)) &&
                      SUCCEEDED(client->InitializeSharedAudioStream(0, smallest, format, nullptr)) && SUCCEEDED(client->Start());
    CoTaskMemFree(format);
    return open ? client : nullptr;
}

void Update(Endpoint & endpoint)
{
    UINT32 ignored = 0;
    if (endpoint.Silence && FAILED(endpoint.Silence->GetCurrentPadding(&ignored)))
    {
        endpoint.Silence.Reset(); // the format changed or the device went away
    }
    if (!endpoint.Sessions && FAILED(endpoint.Device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(endpoint.Sessions.GetAddressOf()))))
    {
        return;
    }
    if (IsUsedByOthers(endpoint.Sessions.Get()))
    {
        endpoint.Idle = 0;
        if (!endpoint.Silence)
        {
            endpoint.Silence = OpenSilence(endpoint.Device.Get());
        }
    }
    else if (endpoint.Silence && (++endpoint.Idle >= c_IdlePolls))
    {
        endpoint.Silence->Stop();
        endpoint.Silence.Reset();
    }
}

std::wstring GetCommand()
{
    wchar_t path[MAX_PATH] = L"";
    GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    return L"\"" + std::wstring(path) + L"\" /lowdelay";
}
} // namespace

int RunLowDelay()
{
    HANDLE single = CreateMutexW(nullptr, FALSE, c_Mutex);
    if ((single == nullptr) || (GetLastError() == ERROR_ALREADY_EXISTS))
    {
        return 0;
    }
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, c_StopEvent);
    if ((stop == nullptr) || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
    {
        return 1;
    }
    ComPtr<IMMDeviceEnumerator> all;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all))))
    {
        return 1;
    }

    std::map<std::wstring, Endpoint> endpoints;
    do
    {
        for (auto & item : endpoints)
        {
            item.second.Seen = false;
        }
        ComPtr<IMMDeviceCollection> list;
        UINT                        count = 0;
        if (SUCCEEDED(all->EnumAudioEndpoints(eAll, DEVICE_STATE_ACTIVE, &list)))
        {
            list->GetCount(&count);
        }
        for (UINT i = 0; i < count; ++i)
        {
            ComPtr<IMMDevice> device;
            LPWSTR            id = nullptr;
            if (FAILED(list->Item(i, &device)) || !IsKa6(device.Get()) || FAILED(device->GetId(&id)))
            {
                continue;
            }
            Endpoint & endpoint = endpoints[id];
            CoTaskMemFree(id);
            if (!endpoint.Device)
            {
                endpoint.Device = device;
            }
            endpoint.Seen = true;
            Update(endpoint);
        }
        for (auto item = endpoints.begin(); item != endpoints.end();)
        {
            item = item->second.Seen ? std::next(item) : endpoints.erase(item);
        }
    } while (WaitForSingleObject(stop, c_PollMs) == WAIT_TIMEOUT);
    return 0;
}

bool IsLowDelayOn()
{
    return RegGetValueW(HKEY_CURRENT_USER, c_RunKey, c_RunValue, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

void StartLowDelay()
{
    std::wstring        command = GetCommand();
    STARTUPINFOW        startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (IsLowDelayOn() && CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) // a second copy ends at once
    {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

bool SetLowDelay(bool on)
{
    if (on)
    {
        const std::wstring command = GetCommand();
        if (RegSetKeyValueW(HKEY_CURRENT_USER, c_RunKey, c_RunValue, REG_SZ, command.c_str(), static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
        {
            return false;
        }
        StartLowDelay();
        return true;
    }
    if (HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, c_StopEvent))
    {
        SetEvent(stop);
        CloseHandle(stop);
    }
    const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, c_RunKey, c_RunValue);
    return (status == ERROR_SUCCESS) || (status == ERROR_FILE_NOT_FOUND);
}
