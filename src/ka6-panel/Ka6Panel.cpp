// Licensed under the MIT License
// Control panel for the Komplete Audio 6 driver.

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dbt.h>
#include <initguid.h>
#include <cstdarg>
#include <cstdio>
#include <initializer_list>
#ifdef KA6_PANEL_DEMO
#include "Ka6ClientDemo.h" // made-up device, to work on the window without hardware
#else
#include "Ka6Client.h"
#endif
#include "LowDelay.h"
#include "resource.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "advapi32.lib")

namespace
{
constexpr UINT_PTR c_Timer = 1;
constexpr UINT     c_TimerMs = 1000;
constexpr ULONGLONG c_ReleaseMs = 10000; // how long to stay off a device that Windows wants to remove
constexpr ULONG    c_Rates[] = {44100, 48000, 88200, 96000};
constexpr ULONG    c_Buffers[] = {8, 16, 32, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 2048};

// How far ahead audio is sent to the device while an ASIO app is open.

struct Panel
{
    HWND             Window{};
    Ka6Client        Client;
    KA6_STREAM_STATS StatsBase{};     // counters when they were last reset
    KA6_STREAM_STATS Stats{};
    bool             MonitorFailed{}; // stop asking a device that has stopped answering
    bool             ShowClockLost{};
    ULONG            ClockFallbacks{};
    ULONG            BufferFactor{};
    HDEVNOTIFY       Notification{};
    ULONGLONG        ReleasedAt{};
};
Panel g_Panel;

void SetText(int id, const wchar_t * format, ...)
{
    wchar_t text[300], current[300];
    va_list arguments;
    va_start(arguments, format);
    _vsnwprintf_s(text, _TRUNCATE, format, arguments);
    va_end(arguments);
    GetDlgItemTextW(g_Panel.Window, id, current, ARRAYSIZE(current));
    if (wcscmp(text, current) != 0) // avoids flicker
    {
        SetDlgItemTextW(g_Panel.Window, id, text);
    }
}

void AddItem(int id, const wchar_t * text, ULONG value)
{
    HWND      combo = GetDlgItem(g_Panel.Window, id);
    const int index = ComboBox_AddString(combo, text);
    ComboBox_SetItemData(combo, index, value);
}

void SelectItem(int id, ULONG value)
{
    HWND combo = GetDlgItem(g_Panel.Window, id);
    if (ComboBox_GetDroppedState(combo))
    {
        return; // the user is choosing
    }
    int found = -1;
    for (int i = 0; i < ComboBox_GetCount(combo); ++i)
    {
        if (static_cast<ULONG>(ComboBox_GetItemData(combo, i)) == value)
        {
            found = i;
        }
    }
    if (ComboBox_GetCurSel(combo) != found)
    {
        ComboBox_SetCurSel(combo, found);
    }
}

ULONG SelectedItem(int id)
{
    HWND combo = GetDlgItem(g_Panel.Window, id);
    return static_cast<ULONG>(ComboBox_GetItemData(combo, ComboBox_GetCurSel(combo)));
}

void SetCheck(int id, bool checked) { CheckDlgButton(g_Panel.Window, id, checked ? BST_CHECKED : BST_UNCHECKED); }
bool IsChecked(int id) { return IsDlgButtonChecked(g_Panel.Window, id) == BST_CHECKED; }

void EnableAll(bool enable)
{
    for (int id : {IDC_RATE, IDC_BUFFER, IDC_USB, IDC_EARLY, IDC_FAST, IDC_CLOCK, IDC_MONITOR, IDC_MONITOR_12, IDC_MONITOR_34, IDC_WINDOWS, IDC_LOWDELAY, IDC_INPUT_RAW, IDC_RESET})
    {
        EnableWindow(GetDlgItem(g_Panel.Window, id), enable);
    }
}

void ShowError(const wchar_t * what, DWORD error)
{
    wchar_t reason[256] = L"", message[600];
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, reason, ARRAYSIZE(reason), nullptr);
    _snwprintf_s(message, _TRUNCATE, L"%ls\n\n%ls(error %lu)", what, reason, error);
    MessageBoxW(g_Panel.Window, message, L"Komplete Audio 6", MB_OK | MB_ICONWARNING);
}

void RefreshMonitor()
{
    KA6_DIRECT_MONITOR monitor{};
    if (g_Panel.MonitorFailed)
    {
        return;
    }
    if (!g_Panel.Client.Get(KSPROPERTY_KA6_DIRECT_MONITOR, monitor))
    {
        g_Panel.MonitorFailed = true;
        for (int id : {IDC_MONITOR, IDC_MONITOR_12, IDC_MONITOR_34})
        {
            EnableWindow(GetDlgItem(g_Panel.Window, id), FALSE);
        }
        SetText(IDC_MONITOR_NOTE, L"The device didn't answer. Unplug it and plug it back in.");
        return;
    }
    SetCheck(IDC_MONITOR, monitor.Enabled != 0);
    SetCheck(IDC_MONITOR_12, monitor.Output12 != 0);
    SetCheck(IDC_MONITOR_34, monitor.Output34 != 0);
}

// The driver keeps one buffer size, and the ASIO driver doubles it at 88.2 and 96 kHz.
ULONG BufferFactor(ULONG sampleRate) { return (sampleRate > 50000) ? 2 : 1; }

void FillBufferSizes(ULONG factor)
{
    if (g_Panel.BufferFactor == factor)
    {
        return;
    }
    g_Panel.BufferFactor = factor;
    ComboBox_ResetContent(GetDlgItem(g_Panel.Window, IDC_BUFFER));
    for (ULONG size : c_Buffers)
    {
        if (size * factor < 16)
        {
            continue;
        }
        wchar_t text[32];
        _snwprintf_s(text, _TRUNCATE, L"%lu samples", size * factor);
        AddItem(IDC_BUFFER, text, size);
    }
}

// Without this, an open panel could stop Windows from disabling or updating the driver.
void WatchForRemoval()
{
    DEV_BROADCAST_HANDLE filter{};
    filter.dbch_size = sizeof(filter);
    filter.dbch_devicetype = DBT_DEVTYP_HANDLE;
    filter.dbch_handle = g_Panel.Client.Handle();
    g_Panel.Notification = RegisterDeviceNotificationW(g_Panel.Window, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
}

void Disconnected()
{
    if (g_Panel.Notification)
    {
        UnregisterDeviceNotification(g_Panel.Notification);
        g_Panel.Notification = nullptr;
    }
    g_Panel.Client.Close();
    EnableAll(false);
    SetText(IDC_STATUS, L"No Komplete Audio 6 found that uses this driver.");
    for (int id : {IDC_CLOCK_NOTE, IDC_MONITOR_NOTE, IDC_LATENCY, IDC_ERRORS, IDC_MIDI})
    {
        SetText(id, L"");
    }
}

void Refresh()
{
    Panel & panel = g_Panel;
    if (!panel.Client.IsOpen())
    {
        if (((panel.ReleasedAt != 0) && (GetTickCount64() - panel.ReleasedAt < c_ReleaseMs)) || !panel.Client.Open())
        {
            Disconnected();
            return;
        }
        panel.ReleasedAt = 0;
        WatchForRemoval();
        KA6_DEVICE_INFO info{};
        panel.Client.Get(KSPROPERTY_KA6_DEVICE_INFO, info);
        panel.MonitorFailed = false;
        panel.ShowClockLost = false;
        panel.ClockFallbacks = info.ClockFallbacks;
        panel.StatsBase = {};
        EnableAll(true);
        SetText(IDC_MONITOR_NOTE, L"Holding the monitor button on the device changes the outputs too.");
    }

    KA6_DEVICE_INFO    info{};
    KA6_OPTIONS        options{};
    UAC_AUDIO_PROPERTY audio{};
    ULONG              buffer = 0;
    LONG               inputLatency = 0, outputLatency = 0;
    Ka6Client &        client = panel.Client;
    using P = KsPropertyUACLowLatencyAudio;
    if (!client.Get(KSPROPERTY_KA6_DEVICE_INFO, info) || !client.Get(KSPROPERTY_KA6_OPTIONS, options) || !client.Get(KSPROPERTY_KA6_STREAM_STATS, panel.Stats) ||
        !client.Get(P::GetAudioProperty, audio) || !client.Get(P::GetBufferPeriod, buffer) || !client.Get(P::GetInputLatency, inputLatency) || !client.Get(P::GetOutputLatency, outputLatency))
    {
        Disconnected();
        return;
    }

    SetText(IDC_STATUS, L"Connected. Firmware %x.%02x", info.FirmwareVersion >> 8, info.FirmwareVersion & 0xff);
    SelectItem(IDC_RATE, audio.SampleRate);
    FillBufferSizes(BufferFactor(audio.SampleRate));
    SelectItem(IDC_BUFFER, buffer);
    SelectItem(IDC_CLOCK, info.ClockSource);
    SelectItem(IDC_USB, options.AsioSend);
    SelectItem(IDC_EARLY, options.EarlyInput);
    EnableWindow(GetDlgItem(panel.Window, IDC_EARLY), options.AsioSend >= KA6_ASIO_LEAD_MIN);
    SelectItem(IDC_FAST, options.FastOutput);
    EnableWindow(GetDlgItem(panel.Window, IDC_FAST), (options.AsioSend >= KA6_ASIO_LEAD_MIN) && (audio.SampleRate > 48000));
    EnableWindow(GetDlgItem(panel.Window, IDC_RATE), info.ClockSource == KA6_CLOCK_INTERNAL);

    if (info.ClockFallbacks != panel.ClockFallbacks)
    {
        panel.ClockFallbacks = info.ClockFallbacks;
        panel.ShowClockLost = true;
    }
    if (info.ClockSource == KA6_CLOCK_SPDIF)
    {
        panel.ShowClockLost = false;
        SetText(IDC_CLOCK_NOTE, L"The S/PDIF signal sets the sample rate.");
    }
    else
    {
        SetText(IDC_CLOCK_NOTE, panel.ShowClockLost ? L"No usable S/PDIF signal, so the internal clock is in use." : L"");
    }

    SelectItem(IDC_WINDOWS, options.WindowsBuffering);
    CheckDlgButton(panel.Window, IDC_LOWDELAY, IsLowDelayOn() ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(panel.Window, IDC_INPUT_RAW, IsInputProcessingOn() ? BST_UNCHECKED : BST_CHECKED);
    SetText(IDC_WINDOWS_NOTE, info.AsioInUse ? L"Not used now: an ASIO app is open, so its settings apply." : L"");

    buffer *= BufferFactor(audio.SampleRate);
    const double rate = audio.SampleRate ? audio.SampleRate : 48000;
    if (info.AsioInUse)
    {
        SetText(IDC_LATENCY, L"ASIO delay: input %.1f ms, output %.1f ms (estimated)", (inputLatency + static_cast<LONG>(buffer)) * 1000 / rate, (outputLatency + static_cast<LONG>(buffer)) * 1000 / rate);
    }
    else // the driver is reporting the delay of Windows audio
    {
        SetText(IDC_LATENCY, L"ASIO delay: shown while an ASIO app is open");
    }

    const KA6_STREAM_STATS & now = panel.Stats;
    const KA6_STREAM_STATS & base = panel.StatsBase;
    SetText(IDC_ERRORS, L"Errors %lu, lost packets %lu, gaps %lu, late %lu", now.UrbFailed - base.UrbFailed,
            (now.DamagedPackets + now.EmptyPackets) - (base.DamagedPackets + base.EmptyPackets), (now.FifoUnderrun + now.LateWrites + now.EarlyWrong) - (base.FifoUnderrun + base.LateWrites + base.EarlyWrong),
            (now.DropoutInDpc + now.DropoutElapsed + now.DropoutSafety + now.DropoutClient) - (base.DropoutInDpc + base.DropoutElapsed + base.DropoutSafety + base.DropoutClient));
    if (info.MidiReady)
    {
        SetText(IDC_MIDI, L"MIDI: %lu in, %lu out, %lu errors", info.MidiInPackets, info.MidiOutPackets, info.MidiErrors);
    }
    else
    {
        SetText(IDC_MIDI, L"MIDI isn't running.");
    }
    RefreshMonitor();
}

void SendMonitor(int changed)
{
    KA6_DIRECT_MONITOR monitor{IsChecked(IDC_MONITOR) ? 1UL : 0UL, IsChecked(IDC_MONITOR_12) ? 1UL : 0UL, IsChecked(IDC_MONITOR_34) ? 1UL : 0UL};
    if (monitor.Enabled && !monitor.Output12 && !monitor.Output34)
    {
        // On with no outputs would be silent. Clearing the last output turns monitoring off; turning it on picks outputs 1 and 2.
        if (changed == IDC_MONITOR)
        {
            monitor.Output12 = 1;
        }
        else
        {
            monitor.Enabled = 0;
        }
    }
    if (!g_Panel.Client.Set(KSPROPERTY_KA6_DIRECT_MONITOR, monitor))
    {
        ShowError(L"Direct monitoring could not be changed.", GetLastError());
    }
}

void SaveOptions()
{
    const KA6_OPTIONS options{SelectedItem(IDC_USB), SelectedItem(IDC_WINDOWS), SelectedItem(IDC_EARLY), SelectedItem(IDC_FAST)};
    if (!g_Panel.Client.Set(KSPROPERTY_KA6_OPTIONS, options))
    {
        ShowError(L"The setting could not be saved.", GetLastError());
    }
}

void OnCommand(int id, int code)
{
    using P = KsPropertyUACLowLatencyAudio;
    Ka6Client & client = g_Panel.Client;
    const bool  chosen = (code == CBN_SELCHANGE);
    const bool  clicked = (code == BN_CLICKED);
    if (!client.IsOpen())
    {
        return;
    }

    HCURSOR previous = SetCursor(LoadCursor(nullptr, IDC_WAIT)); // S/PDIF can take a second to lock
    if ((id == IDC_RATE) && chosen)
    {
        if (!client.Set(P::ChangeSampleRate, SelectedItem(IDC_RATE)))
        {
            ShowError(L"The sample rate could not be changed.", GetLastError());
        }
    }
    else if ((id == IDC_BUFFER) && chosen)
    {
        if (!client.Set(P::SetBufferPeriod, SelectedItem(IDC_BUFFER)))
        {
            ShowError(L"The buffer size could not be changed.", GetLastError());
        }
    }
    else if (((id == IDC_USB) || (id == IDC_EARLY) || (id == IDC_FAST)) && chosen)
    {
        SaveOptions();
    }
    else if ((id == IDC_CLOCK) && chosen)
    {
        const UAC_SET_CLOCK_SOURCE_CONTEXT clock{SelectedItem(IDC_CLOCK)};
        if (!client.Set(P::SetClockSource, clock))
        {
            const DWORD error = GetLastError();
            if (error != ERROR_NOT_READY) // no signal: the note in the window says so
            {
                ShowError(L"The clock source could not be changed.", error);
            }
        }
    }
    else if (((id == IDC_MONITOR) || (id == IDC_MONITOR_12) || (id == IDC_MONITOR_34)) && clicked)
    {
        SendMonitor(id);
    }
    else if ((id == IDC_WINDOWS) && chosen)
    {
        SaveOptions();
    }
    else if ((id == IDC_LOWDELAY) && clicked)
    {
        if (!SetLowDelay(IsChecked(IDC_LOWDELAY)))
        {
            ShowError(L"The setting could not be saved.", GetLastError());
        }
    }
    else if ((id == IDC_INPUT_RAW) && clicked)
    {
        if (!SetInputProcessing(!IsChecked(IDC_INPUT_RAW)))
        {
            ShowError(L"The setting could not be changed.", GetLastError());
        }
    }
    else if ((id == IDC_RESET) && clicked)
    {
        g_Panel.StatsBase = g_Panel.Stats;
    }
    else
    {
        SetCursor(previous);
        return;
    }
    SetCursor(previous);
    Refresh();
}

INT_PTR CALLBACK PanelProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_INITDIALOG:
        g_Panel.Window = window;
        for (ULONG rate : c_Rates)
        {
            wchar_t text[32];
            _snwprintf_s(text, _TRUNCATE, L"%lu Hz", rate);
            AddItem(IDC_RATE, text, rate);
        }
        FillBufferSizes(1);
        AddItem(IDC_USB, L"Safest, about 7 ms", KA6_ASIO_SEND_SAFE);
        AddItem(IDC_USB, L"Safe, about 4.5 ms", KA6_ASIO_SEND_LOW);
        for (ULONG lead = KA6_ASIO_LEAD_MAX; lead >= KA6_ASIO_LEAD_MIN; --lead)
        {
            wchar_t text[32];
            _snwprintf_s(text, _TRUNCATE, L"%.3g ms", lead / 8.0);
            AddItem(IDC_USB, text, lead);
        }
        AddItem(IDC_EARLY, L"Input: normal", 0);
        AddItem(IDC_EARLY, L"Input: early", 1);
        AddItem(IDC_EARLY, L"Input: earliest", 2);
        AddItem(IDC_FAST, L"Output: normal", 0);
        AddItem(IDC_FAST, L"Output: fast", 1);
        AddItem(IDC_CLOCK, L"Internal", KA6_CLOCK_INTERNAL);
        AddItem(IDC_CLOCK, L"S/PDIF input", KA6_CLOCK_SPDIF);
        AddItem(IDC_WINDOWS, L"Safest: sent 28 ms ahead", KA6_WINDOWS_BUFFERING_SAFE);
        AddItem(IDC_WINDOWS, L"Medium: sent 14 ms ahead", KA6_WINDOWS_BUFFERING_MEDIUM);
        AddItem(IDC_WINDOWS, L"Low: sent 7 ms ahead", KA6_WINDOWS_BUFFERING_LOW);
        AddItem(IDC_WINDOWS, L"Lowest: sent 1.5 ms ahead", KA6_WINDOWS_BUFFERING_LEAD);
        Refresh();
        SetTimer(window, c_Timer, c_TimerMs, nullptr);
        return TRUE;
    case WM_TIMER:
        if (!IsIconic(window))
        {
            Refresh();
        }
        return TRUE;
    case WM_DEVICECHANGE:
        if ((wParam == DBT_DEVICEQUERYREMOVE) || (wParam == DBT_DEVICEREMOVECOMPLETE))
        {
            const auto * header = reinterpret_cast<const DEV_BROADCAST_HDR *>(lParam);
            if (header && (header->dbch_devicetype == DBT_DEVTYP_HANDLE))
            {
                g_Panel.ReleasedAt = (wParam == DBT_DEVICEQUERYREMOVE) ? GetTickCount64() : 0;
                Disconnected();
            }
        }
        SetWindowLongPtrW(window, DWLP_MSGRESULT, TRUE); // removal is fine
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDCANCEL)
        {
            EndDialog(window, 0);
        }
        else
        {
            OnCommand(LOWORD(wParam), HIWORD(wParam));
        }
        return TRUE;
    }
    return FALSE;
}
} // namespace

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR commandLine, _In_ int)
{
    if (wcsstr(commandLine, L"/lowdelay") != nullptr)
    {
        return RunLowDelay();
    }
    if (wcsstr(commandLine, L"/inputprocessing") != nullptr) // on or off, for the uninstaller and tests
    {
        return SetInputProcessing(wcsstr(commandLine, L"off") == nullptr) ? 0 : 1;
    }
    // One window is enough: bring an open one to the front.
    HANDLE single = CreateMutexW(nullptr, FALSE, L"Local\\Ka6Panel");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (HWND open = FindWindowW(nullptr, L"Komplete Audio 6 control panel"))
        {
            ShowWindow(open, SW_RESTORE);
            SetForegroundWindow(open);
        }
        return 0;
    }
    StartLowDelay();
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_PANEL), nullptr, PanelProc, 0);
    CloseHandle(single);
    return 0;
}
