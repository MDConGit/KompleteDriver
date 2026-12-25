// Licensed under the MIT License
// The mixer uses the smallest block size that any open stream asks for, normally 10 ms. This keeps a stream open on each input and output
// that asks for the smallest one. The stream is never started, so it plays and records nothing, and a program that starts later gets the
// small blocks from its first sound. Changing the size while a program plays can click.

#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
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

struct Endpoint
{
    ComPtr<IMMDevice>     Device;
    ComPtr<IAudioClient3> Holder;
    UINT32                Block{};
    bool                  Seen{};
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

void Update(Endpoint & endpoint)
{
    ComPtr<IAudioClient3> client;
    WAVEFORMATEX *        format = nullptr;
    UINT32                ignored = 0, usual = 0, step = 0, smallest = 0, largest = 0;
    if (endpoint.Holder && FAILED(endpoint.Holder->GetCurrentPadding(&ignored)))
    {
        endpoint.Holder.Reset(); // the format changed or the device went away
    }
    if (FAILED(endpoint.Device->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(client.GetAddressOf()))) || FAILED(client->GetMixFormat(&format)))
    {
        return;
    }
    // The smallest size on offer depends on the delay setting in the driver.
    if (SUCCEEDED(client->GetSharedModeEnginePeriod(format, &usual, &step, &smallest, &largest)) && (!endpoint.Holder || (smallest != endpoint.Block)))
    {
        endpoint.Holder.Reset();
        if (SUCCEEDED(client->InitializeSharedAudioStream(0, smallest, format, nullptr)))
        {
            endpoint.Holder = client;
            endpoint.Block = smallest;
        }
    }
    CoTaskMemFree(format);
}

// Not documented by Microsoft, but it is what Windows' own Settings app uses, and it works without administrator rights.
MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfig : public IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX *, WAVEFORMATEX *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, INT64 *, INT64 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, INT64 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, BOOL effects, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, BOOL effects, const PROPERTYKEY &, PROPVARIANT *) = 0;
};
constexpr CLSID       c_PolicyConfig = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
constexpr PROPERTYKEY c_DisableEffects = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 5};

// Calls use(settings, id) for each of the KA6's inputs until one returns false. False if there are none or a call did.
template <typename T>
bool ForEachInput(T use)
{
    const HRESULT start = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool          good = false;
    {
        ComPtr<IMMDeviceEnumerator> all;
        ComPtr<IMMDeviceCollection> list;
        ComPtr<IPolicyConfig>       settings;
        UINT                        count = 0;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all))) &&
            SUCCEEDED(CoCreateInstance(c_PolicyConfig, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&settings))) &&
            SUCCEEDED(all->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &list)))
        {
            list->GetCount(&count);
        }
        for (UINT i = 0; i < count; ++i)
        {
            ComPtr<IMMDevice> device;
            LPWSTR            id = nullptr;
            if (SUCCEEDED(list->Item(i, &device)) && IsKa6(device.Get()) && SUCCEEDED(device->GetId(&id)))
            {
                good = use(settings.Get(), id);
                CoTaskMemFree(id);
                if (!good)
                {
                    break;
                }
            }
        }
    }
    if (SUCCEEDED(start))
    {
        CoUninitialize();
    }
    return good;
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
    // Only one copy runs. One that was just told to stop gets time to finish, so that switching off and on again quickly works.
    HANDLE      single = CreateMutexW(nullptr, FALSE, c_Mutex);
    const DWORD turn = (single != nullptr) ? WaitForSingleObject(single, 3 * c_PollMs) : WAIT_FAILED;
    if ((turn != WAIT_OBJECT_0) && (turn != WAIT_ABANDONED))
    {
        return 0;
    }
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, c_StopEvent);
    if ((stop == nullptr) || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
    {
        return 1;
    }
    ResetEvent(stop); // may still be set for the previous copy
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

bool IsInputProcessingOn()
{
    return !ForEachInput([](IPolicyConfig * settings, PCWSTR id) {
        PROPVARIANT value;
        PropVariantInit(&value);
        const bool off = SUCCEEDED(settings->GetPropertyValue(id, TRUE, c_DisableEffects, &value)) && (value.vt == VT_UI4) && (value.ulVal != 0);
        PropVariantClear(&value);
        return off;
    });
}

bool SetInputProcessing(bool on)
{
    return ForEachInput([on](IPolicyConfig * settings, PCWSTR id) {
        PROPVARIANT value;
        PropVariantInit(&value);
        value.vt = VT_UI4;
        value.ulVal = on ? 0 : 1;
        return SUCCEEDED(settings->SetPropertyValue(id, TRUE, c_DisableEffects, &value));
    });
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
    if (IsLowDelayOn() && CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) // a second copy ends by itself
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
