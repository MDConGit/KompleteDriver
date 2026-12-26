// Licensed under the MIT License
// Hardware check for the KA6 driver.
//   ka6test props    read device properties, change nothing
//   ka6test mon 1 1 0   one direct monitoring change: on, to outputs 1/2, to outputs 3/4
//   ka6test clock 1  select a clock source, 0 internal or 1 S/PDIF
//   ka6test audio    play a quiet tone on each output while recording each input, shared mode
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <winioctl.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <setupapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>
#include "UAC_User.h"
#include "Ka6_User.h"
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "ole32.lib")

static int g_failures = 0;
static bool g_early = false;
static void Check(bool ok, const char * what, DWORD err = 0)
{
    printf("%s  %s", ok ? "PASS" : "FAIL", what);
    if (!ok) { printf("  (error %lu / 0x%08lX)", err, err); ++g_failures; }
    printf("\n");
}

static DWORD KsCall(HANDLE h, const GUID & set, ULONG id, ULONG flags, void * value, DWORD cb, DWORD * returned)
{
    KSPROPERTY p{};
    p.Set = set; p.Id = id; p.Flags = flags;
    OVERLAPPED o{}; o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD got = 0, err = 0;
    if (!DeviceIoControl(h, IOCTL_KS_PROPERTY, &p, sizeof(p), value, cb, &got, &o))
    {
        err = GetLastError();
        if (err == ERROR_IO_PENDING) err = GetOverlappedResult(h, &o, &got, TRUE) ? 0 : GetLastError();
    }
    CloseHandle(o.hEvent);
    if (returned) *returned = got;
    return err;
}

static bool SetMonitor(HANDLE h, KA6_DIRECT_MONITOR want, const char * what)
{
    KA6_DIRECT_MONITOR in = want, got{};
    DWORD e = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_DIRECT_MONITOR, KSPROPERTY_TYPE_SET, &in, sizeof(in), nullptr);
    if (!e) e = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_DIRECT_MONITOR, KSPROPERTY_TYPE_GET, &got, sizeof(got), nullptr);
    bool ok = !e && memcmp(&got, &want, sizeof(got)) == 0;
    Check(ok, what, e);
    if (!ok) printf("      wanted %lu/%lu/%lu, device says %lu/%lu/%lu\n", want.Enabled, want.Output12, want.Output34, got.Enabled, got.Output12, got.Output34);
    if (!ok) { printf("STOPPED: not sending the device anything more\n"); ExitProcess(2); }
    return ok;
}

static int Props(const KA6_DIRECT_MONITOR * only, bool statsOnly = false, int clock = -1)
{
    HDEVINFO di = SetupDiGetClassDevsW(&KSCATEGORY_AUDIO, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA id{sizeof(id)};
    bool done = false;
    for (DWORD i = 0; !done && SetupDiEnumDeviceInterfaces(di, nullptr, &KSCATEGORY_AUDIO, i, &id); ++i)
    {
        std::vector<BYTE> buf(2048);
        auto * d = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)buf.data(); d->cbSize = sizeof(*d);
        if (!SetupDiGetDeviceInterfaceDetailW(di, &id, d, (DWORD)buf.size(), nullptr, nullptr)) continue;
        std::wstring path = d->DevicePath;
        for (auto & c : path) c = towlower(c);
        if (path.find(L"vid_17cc&pid_1001") == std::wstring::npos) continue;
        HANDLE h = CreateFileW(d->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        printf("interface %ls\n", path.substr(path.rfind(L'\\') + 1).c_str());
        if (h == INVALID_HANDLE_VALUE) { printf("  cannot open, error %lu\n", GetLastError()); continue; }
        if (clock >= 0)
        {
            UAC_SET_CLOCK_SOURCE_CONTEXT want{(ULONG)clock};
            const DWORD ce = KsCall(h, KSPROPSETID_LowLatencyAudio, toInt(KsPropertyUACLowLatencyAudio::SetClockSource), KSPROPERTY_TYPE_SET, &want, sizeof(want), nullptr);
            CloseHandle(h);
            Check(!ce, "select clock (error 21 means no S/PDIF signal)", ce);
            return g_failures;
        }
        if (statsOnly) // sends nothing to the device
        {
            KA6_STREAM_STATS s{};
            DWORD se = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_STREAM_STATS, KSPROPERTY_TYPE_GET, &s, sizeof(s), nullptr);
            CloseHandle(h);
            if (se) { printf("  no stats here, error %lu\n", se); continue; }
            printf("failed transfers %lu | late handler %lu | long gaps %lu | safety gap missed %lu | slow processing %lu | bad bus time %lu\n",
                s.UrbFailed, s.DropoutInDpc, s.DropoutElapsed, s.DropoutSafety, s.DropoutClient, s.IllegalBusTime);
            printf("rate: driver set %lu Hz, KA6 is really running at %lu Hz (seen %lu to %lu)\n", s.DriverRate, s.DeviceRate, s.DeviceRateMin, s.DeviceRateMax);
            printf("send buffer: ran dry %lu, overflowed %lu, %lu bytes waiting\n", s.FifoUnderrun, s.FifoOverrun, s.FifoFill);
            printf("send delay %.2f ms, least reserve %.2f ms, last dry at %lu ms, stream length %lu ms\n", s.SendDelayUs / 1000.0, s.FifoMinUs == MAXDWORD ? -1.0 : s.FifoMinUs / 1000.0, s.FifoLastDryMs, s.StreamMs);
            printf("writing ahead: least margin %.2f ms, written too late %lu\n", s.WriteMarginUs == MAXLONG ? -1.0 : s.WriteMarginUs / 1000.0, s.LateWrites);
            printf("late blocks: %lu waited for the program, %lu after a late wake-up, latest %lu ms after the start with %lu us between wake-ups\n", s.LateByApp, s.LateByWake, s.LateLastMs, s.LateLastGapUs);
            printf("early input: %lu packets read early, %lu wrong, %ld behind, %lu restarts\n", s.EarlyPackets, s.EarlyWrong, s.InputBehind, s.EarlyRestarts);
            printf("Windows was late %lu times | late writes the input agrees with %lu, latest late write: margin %.2f ms, %ld packets ahead of the input, output starts %ld ms later\n", s.WindowsLate, s.LateConfirmed, s.LateLastMarginUs / 1000.0, s.LateLastAhead, s.LateLastFrames);
            printf("repeated blocks silenced %lu | flags seen 0x%lx, latest end length %lu\n", s.RepeatedBlocks, s.BlockFlags, s.BlockEndLength);
            printf("streams restarted after a lost transfer %lu, mixer stalls %lu\n", s.StreamRestarts, s.MixerStalls);
            printf("output drift against the input %.3f samples now, %ld samples taken back so far | lost input packets filled in %lu (%lu damaged, %lu empty, latest error 0x%08lX)\n", s.DriftNow / 1000.0, s.DriftFixed, s.DamagedPackets + s.EmptyPackets, s.DamagedPackets, s.EmptyPackets, s.DamagedStatus);
            if (g_early)
            {
                printf("packets already readable (0 to 8) by time since the last transfer finished\n");
                for (int r = 0; r < KA6_EARLY_ROWS; ++r)
                {
                    printf("%4d us:", r * 125);
                    for (int c = 0; c < KA6_EARLY_COLUMNS; ++c) printf(" %8lu", s.EarlyInput[r][c]);
                    printf("\n");
                }
            }
            done = true; continue;
        }
        KA6_DIRECT_MONITOR before{};
        DWORD got = 0, e = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_DIRECT_MONITOR, KSPROPERTY_TYPE_GET, &before, sizeof(before), &got);
        if (e) { printf("  direct monitoring not available here, error %lu\n", e); CloseHandle(h); continue; }
        done = true;
        Check(got == sizeof(before), "read direct monitoring");
        printf("      now: enabled %lu, out 1/2 %lu, out 3/4 %lu\n", before.Enabled, before.Output12, before.Output34);

        if (only) { SetMonitor(h, *only, "set requested monitoring"); CloseHandle(h); continue; }

        UAC_AUDIO_PROPERTY ap{};
        e = KsCall(h, KSPROPSETID_LowLatencyAudio, toInt(KsPropertyUACLowLatencyAudio::GetAudioProperty), KSPROPERTY_TYPE_GET, &ap, sizeof(ap), nullptr);
        Check(!e, "read audio properties", e);
        printf("      vid %04x pid %04x, rate %lu, rate mask 0x%lx, ASIO in %lu out %lu\n", ap.VendorId, ap.ProductId, ap.SampleRate, ap.SupportedSampleRate, ap.InputAsioChannels, ap.OutputAsioChannels);
        BYTE cb[4096]{}; auto * ci = (PUAC_GET_CLOCK_INFO_CONTEXT)cb;
        e = KsCall(h, KSPROPSETID_LowLatencyAudio, toInt(KsPropertyUACLowLatencyAudio::GetClockInfo), KSPROPERTY_TYPE_GET, cb, sizeof(cb), nullptr);
        Check(!e, "read clock sources", e);
        for (ULONG k = 0; !e && k < ci->NumClockSource && k < 8; ++k) printf("      clock %lu: %.32ls\n", k, ci->ClockSource[k].Name);

        KA6_DEVICE_INFO di2{};
        e = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_DEVICE_INFO, KSPROPERTY_TYPE_GET, &di2, sizeof(di2), nullptr);
        Check(!e, "read device info", e);
        printf("      firmware %lx, clock %lu, clock lost %lu times, start request 0x%08lX, fill before send %lu\n", di2.FirmwareVersion, di2.ClockSource, di2.ClockFallbacks, (ULONG)di2.StartRequestStatus, di2.FillBeforeSend);
        printf("      MIDI ready %lu, packets in %lu, out %lu, errors %lu | ASIO app open %lu\n", di2.MidiReady, di2.MidiInPackets, di2.MidiOutPackets, di2.MidiErrors, di2.AsioInUse);
        KA6_OPTIONS op{};
        e = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_GET, &op, sizeof(op), nullptr);
        Check(!e, "read options", e);
        printf("      ASIO send setting %lu, Windows buffering %lu, early input %lu, fast output %lu\n", op.AsioSend, op.WindowsBuffering, op.EarlyInput, op.FastOutput);
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(di);
    if (!done) Check(false, "found the KA6 control interface");
    return g_failures;
}

struct Stream { IAudioClient * c = nullptr; WAVEFORMATEX * f = nullptr; UINT32 size = 0; };
static HRESULT Open(IMMDevice * d, Stream & s)
{
    HRESULT hr = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&s.c);
    if (SUCCEEDED(hr)) hr = s.c->GetMixFormat(&s.f);
    if (SUCCEEDED(hr)) hr = s.c->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 2000000, 0, s.f, nullptr);
    if (SUCCEEDED(hr)) hr = s.c->GetBufferSize(&s.size);
    return hr;
}

static void RunEndpoint(IMMDevice * d, bool render, const wchar_t * name)
{
    char what[200]; Stream s;
    HRESULT hr = Open(d, s);
    snprintf(what, sizeof(what), "%s %ls", render ? "play  " : "record", name);
    if (FAILED(hr)) { Check(false, what, hr); return; }
    const UINT ch = s.f->nChannels, rate = s.f->nSamplesPerSec;
    IAudioRenderClient * r = nullptr; IAudioCaptureClient * c = nullptr;
    hr = render ? s.c->GetService(__uuidof(IAudioRenderClient), (void **)&r) : s.c->GetService(__uuidof(IAudioCaptureClient), (void **)&c);
    if (SUCCEEDED(hr)) hr = s.c->Start();
    UINT64 frames = 0; UINT glitches = 0; float peak = 0; double phase = 0;
    ULONGLONG t0 = GetTickCount64();
    while (SUCCEEDED(hr) && GetTickCount64() - t0 < 2500)
    {
        if (render)
        {
            UINT32 pad = 0; hr = s.c->GetCurrentPadding(&pad); if (FAILED(hr)) break;
            UINT32 n = s.size - pad; BYTE * p = nullptr;
            if (n && SUCCEEDED(hr = r->GetBuffer(n, &p)))
            {
                auto * out = (float *)p; // the shared mix format is 32-bit float
                for (UINT32 i = 0; i < n; ++i) { float v = 0.002f * (float)sin(phase); phase += 6.283185307 * 440 / rate; for (UINT k = 0; k < ch; ++k) *out++ = v; }
                hr = r->ReleaseBuffer(n, 0); frames += n;
            }
        }
        else
        {
            UINT32 n = 0;
            while (SUCCEEDED(hr = c->GetNextPacketSize(&n)) && n)
            {
                BYTE * p; UINT32 got; DWORD fl;
                if (FAILED(hr = c->GetBuffer(&p, &got, &fl, nullptr, nullptr))) break;
                if ((fl & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) && frames) ++glitches;
                if (!(fl & AUDCLNT_BUFFERFLAGS_SILENT)) for (UINT32 i = 0; i < got * ch; ++i) peak = std::max(peak, fabsf(((float *)p)[i]));
                frames += got; c->ReleaseBuffer(got);
            }
        }
        Sleep(10);
    }
    UINT64 pos = 0, freq = 1; IAudioClock * clk = nullptr;
    if (SUCCEEDED(s.c->GetService(__uuidof(IAudioClock), (void **)&clk))) { clk->GetFrequency(&freq); clk->GetPosition(&pos, nullptr); clk->Release(); }
    s.c->Stop();
    double secs = (double)pos / (double)freq;
    Check(SUCCEEDED(hr) && secs > 1.5, what, hr);
    printf("      %u Hz, %u ch, device clock advanced %.2f s, frames %llu", rate, ch, secs, frames);
    if (!render) printf(", peak %.5f, discontinuities %u", peak, glitches);
    printf("\n");
}

static int Audio()
{
    IMMDeviceEnumerator * e = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&e);
    if (FAILED(hr)) { Check(false, "device enumerator", hr); return g_failures; }
    int found = 0;
    for (int flow = 0; flow < 2; ++flow)
    {
        IMMDeviceCollection * col = nullptr; UINT n = 0;
        e->EnumAudioEndpoints(flow ? eCapture : eRender, DEVICE_STATE_ACTIVE, &col); col->GetCount(&n);
        for (UINT i = 0; i < n; ++i)
        {
            IMMDevice * d; col->Item(i, &d); IPropertyStore * ps; PROPVARIANT v; PropVariantInit(&v);
            d->OpenPropertyStore(STGM_READ, &ps); ps->GetValue(PKEY_Device_FriendlyName, &v);
            if (v.pwszVal && wcsstr(v.pwszVal, L"Komplete")) { ++found; RunEndpoint(d, !flow, v.pwszVal); }
        }
    }
    Check(found == 6, "found 6 KA6 endpoints");
    return g_failures;
}

// Read-only: which outputs Windows has, which is the default, and their volume.
static int List()
{
    IMMDeviceEnumerator * e = nullptr; IMMDevice * def = nullptr; LPWSTR defId = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&e);
    if (FAILED(hr)) { Check(false, "device enumerator", hr); return g_failures; }
    if (SUCCEEDED(e->GetDefaultAudioEndpoint(eRender, eConsole, &def))) def->GetId(&defId);
    IMMDeviceCollection * col = nullptr; UINT n = 0;
    e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col); col->GetCount(&n);
    for (UINT i = 0; i < n; ++i)
    {
        IMMDevice * d = nullptr; IPropertyStore * ps = nullptr; LPWSTR id = nullptr; IAudioEndpointVolume * vol = nullptr;
        PROPVARIANT v; PropVariantInit(&v); float level = -1, db = 0; BOOL mute = FALSE;
        col->Item(i, &d); d->GetId(&id); d->OpenPropertyStore(STGM_READ, &ps); ps->GetValue(PKEY_Device_FriendlyName, &v);
        hr = d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)&vol);
        if (SUCCEEDED(hr)) { vol->GetMasterVolumeLevelScalar(&level); vol->GetMasterVolumeLevel(&db); vol->GetMute(&mute); }
        printf("%s %ls | volume %.0f%% (%.1f dB) | %s\n", (defId && !wcscmp(id, defId)) ? "DEFAULT" : "       ", v.pwszVal ? v.pwszVal : L"?", level * 100, db, mute ? "MUTED" : "not muted");
    }
    printf("%u output(s)\n", n);
    return 0;
}

// play <endpoint name part> <16-bit stereo 48 kHz wav> <gain percent>
static int Play(const wchar_t * part, const wchar_t * file, int percent)
{
    FILE * fp = nullptr; if (_wfopen_s(&fp, file, L"rb") || !fp) { Check(false, "open wav"); return g_failures; }
    fseek(fp, 44, SEEK_SET); std::vector<short> pcm; short b[4096]; size_t n;
    while ((n = fread(b, 2, 4096, fp)) > 0) pcm.insert(pcm.end(), b, b + n);
    fclose(fp); for (auto & v : pcm) v = (short)(v * std::min(percent, 100) / 100);
    IMMDeviceEnumerator * e = nullptr; IMMDeviceCollection * col = nullptr; IMMDevice * d = nullptr; UINT count = 0;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&e);
    if (FAILED(hr)) { Check(false, "device enumerator", hr); return g_failures; }
    e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col); col->GetCount(&count);
    for (UINT i = 0; i < count && !d; ++i)
    {
        IMMDevice * t = nullptr; IPropertyStore * ps = nullptr; PROPVARIANT v; PropVariantInit(&v);
        col->Item(i, &t); t->OpenPropertyStore(STGM_READ, &ps); ps->GetValue(PKEY_Device_FriendlyName, &v);
        if (v.pwszVal && wcsstr(v.pwszVal, part) && wcsstr(v.pwszVal, L"Komplete")) { d = t; printf("playing to %ls at %d%%\n", v.pwszVal, percent); }
    }
    if (!d) { Check(false, "find output"); return g_failures; }
    WAVEFORMATEX wf{WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0}; IAudioClient * c = nullptr; IAudioRenderClient * r = nullptr; UINT32 size = 0;
    hr = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&c);
    if (SUCCEEDED(hr)) hr = c->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 5000000, 0, &wf, nullptr);
    if (SUCCEEDED(hr)) hr = c->GetBufferSize(&size);
    if (SUCCEEDED(hr)) hr = c->GetService(__uuidof(IAudioRenderClient), (void **)&r);
    size_t pos = 0, total = pcm.size() / 2; bool started = false; ULONGLONG t0 = GetTickCount64();
    while (SUCCEEDED(hr) && pos < total && GetTickCount64() - t0 < 45000)
    {
        UINT32 pad = 0; BYTE * p = nullptr; if (FAILED(hr = c->GetCurrentPadding(&pad))) break;
        UINT32 k = (UINT32)std::min<size_t>(size - pad, total - pos);
        if (k && SUCCEEDED(hr = r->GetBuffer(k, &p))) { memcpy(p, &pcm[pos * 2], k * 4); hr = r->ReleaseBuffer(k, 0); pos += k; }
        if (!started && SUCCEEDED(hr)) { hr = c->Start(); started = true; }
        Sleep(20);
    }
    Sleep(600); if (c) c->Stop();
    Check(SUCCEEDED(hr) && pos == total, "played whole track", hr);
    printf("      took %.1f s for %.1f s of audio\n", (GetTickCount64() - t0) / 1000.0, total / 48000.0);
    return g_failures;
}

static HANDLE OpenControl()
{
    HDEVINFO di = SetupDiGetClassDevsW(&KSCATEGORY_AUDIO, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA id{sizeof(id)}; HANDLE found = INVALID_HANDLE_VALUE;
    for (DWORD i = 0; found == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(di, nullptr, &KSCATEGORY_AUDIO, i, &id); ++i)
    {
        std::vector<BYTE> buf(2048); auto * d = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)buf.data(); d->cbSize = sizeof(*d);
        if (!SetupDiGetDeviceInterfaceDetailW(di, &id, d, (DWORD)buf.size(), nullptr, nullptr)) continue;
        std::wstring path = d->DevicePath; for (auto & c : path) c = towlower(c);
        if (path.find(L"vid_17cc&pid_1001") == std::wstring::npos || path.find(L"renderdevice000") == std::wstring::npos) continue;
        found = CreateFileW(d->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    }
    SetupDiDestroyDeviceInfoList(di);
    return found;
}

// Fetches the recording and looks for damage to the 997 Hz sine.
static int Analyse(HANDLE h, DWORD rate)
{
    const double w = 6.283185307179586 * 997 / rate; DWORD err = 0;
    std::vector<double> x; auto blk = std::make_unique<KA6_CAPTURE_BLOCK>();
    while (x.size() < KA6_CAPTURE_SAMPLES)
    {
        err = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_CAPTURE, KSPROPERTY_TYPE_GET, blk.get(), sizeof(*blk), nullptr);
        if (err || !blk->Count) break;
        for (ULONG i = 0; i < blk->Count; ++i) x.push_back(blk->Samples[i] / 2147483648.0);
    }
    CloseHandle(h); printf("      %zu samples at %lu Hz (error %lu)\n", x.size(), rate, err);
    if (x.size() < 1000) { Check(false, "recording has data"); return g_failures; }
    double peak = 0; size_t zeros = 0; for (double v : x) { peak = std::max(peak, fabs(v)); zeros += v == 0; }
    // For a pure sine, x[n+1] + x[n-1] - 2cos(w)x[n] is zero.
    std::vector<size_t> bad; double worst = 0;
    for (size_t i = 1; i + 1 < x.size(); ++i) { double q = fabs(x[i + 1] + x[i - 1] - 2 * cos(w) * x[i]); worst = std::max(worst, q); if (q > peak * 0.005) { if (bad.empty() || i > bad.back() + 3) bad.push_back(i); } }
    printf("      peak %.5f, zero samples %zu, worst error %.5f%% of peak, breaks %zu\n", peak, zeros, 100 * worst / peak, bad.size());
    for (size_t i = 0; i < bad.size() && i < 24; ++i) printf("      break at %zu (+%zu)\n", bad[i], i ? bad[i] - bad[i - 1] : 0);
    FILE * fp = nullptr; if (!_wfopen_s(&fp, L"capture.f64", L"wb") && fp) { fwrite(x.data(), 8, x.size(), fp); fclose(fp); }
    Check(bad.empty(), "tone reaches USB undamaged");
    return g_failures;
}

// Plays a quiet 997 Hz sine on the main output, records what the driver hands to USB, and looks for damage.
// Records what goes to output 1 for some seconds into a file of 32-bit samples, and prints when Windows is late. A recording waits through a stop.
static int Record(int seconds, const wchar_t * path)
{
    HANDLE h = OpenControl(); FILE * fp = nullptr;
    if ((h == INVALID_HANDLE_VALUE) || _wfopen_s(&fp, path, L"wb") || !fp) return 1;
    auto block = std::make_unique<KA6_CAPTURE_BLOCK>(); ULONG one = 1, late = 0; size_t total = 0; const ULONGLONG start = GetTickCount64();
    KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_CAPTURE, KSPROPERTY_TYPE_SET, &one, sizeof(one), nullptr);
    while (GetTickCount64() - start < seconds * 1000ull)
    {
        KA6_STREAM_STATS s{};
        if (!KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_STREAM_STATS, KSPROPERTY_TYPE_GET, &s, sizeof(s), nullptr) && (s.WindowsLate != late))
        {
            printf("%6llu ms, sample %zu or later: late +%lu\n", GetTickCount64() - start, total, s.WindowsLate - late); late = s.WindowsLate;
        }
        bool any = false;
        while (!KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_CAPTURE, KSPROPERTY_TYPE_GET, block.get(), sizeof(*block), nullptr) && block->Count)
        {
            fwrite(block->Samples, 4, block->Count, fp); total += block->Count; any = true;
        }
        if (any) KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_CAPTURE, KSPROPERTY_TYPE_SET, &one, sizeof(one), nullptr);
        Sleep(5);
    }
    printf("%zu samples\n", total); fclose(fp); CloseHandle(h); return 0;
}

static int Capture()
{
    HANDLE h = OpenControl(); if (h == INVALID_HANDLE_VALUE) { Check(false, "open control interface", GetLastError()); return g_failures; }
    IMMDeviceEnumerator * e = nullptr; IMMDeviceCollection * col = nullptr; IMMDevice * d = nullptr; UINT count = 0;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&e);
    if (SUCCEEDED(hr)) { e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col); col->GetCount(&count); }
    for (UINT i = 0; i < count && !d; ++i)
    {
        IMMDevice * t = nullptr; IPropertyStore * ps = nullptr; PROPVARIANT v; PropVariantInit(&v);
        col->Item(i, &t); t->OpenPropertyStore(STGM_READ, &ps); ps->GetValue(PKEY_Device_FriendlyName, &v);
        if (v.pwszVal && wcsstr(v.pwszVal, L"Main Output") && wcsstr(v.pwszVal, L"Komplete")) d = t;
    }
    Stream s; if (!d || FAILED(hr = Open(d, s))) { Check(false, "open main output", hr); return g_failures; }
    IAudioRenderClient * r = nullptr; hr = s.c->GetService(__uuidof(IAudioRenderClient), (void **)&r);
    const double w = 6.283185307179586 * 997 / s.f->nSamplesPerSec; double phase = 0; bool started = false, armed = false; DWORD err = 0;
    ULONGLONG t0 = GetTickCount64();
    while (SUCCEEDED(hr) && GetTickCount64() - t0 < 4000)
    {
        UINT32 pad = 0; BYTE * p = nullptr; if (FAILED(hr = s.c->GetCurrentPadding(&pad))) break;
        UINT32 k = s.size - pad;
        if (k && SUCCEEDED(hr = r->GetBuffer(k, &p)))
        {
            auto * o = (float *)p; for (UINT32 i = 0; i < k; ++i) { float v = 0.01f * (float)sin(phase); phase = fmod(phase + w, 6.283185307179586); for (UINT c = 0; c < s.f->nChannels; ++c) *o++ = v; }
            hr = r->ReleaseBuffer(k, 0);
        }
        if (!started) { hr = s.c->Start(); started = true; }
        if (!armed && GetTickCount64() - t0 > 1000) { ULONG one = 1; err = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_CAPTURE, KSPROPERTY_TYPE_SET, &one, sizeof(one), nullptr); armed = true; }
        Sleep(10);
    }
    s.c->Stop(); Check(SUCCEEDED(hr) && !err, "played and recorded", hr ? hr : err);
    return Analyse(h, s.f->nSamplesPerSec);
}

int wmain(int argc, wchar_t ** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (argc > 1 && !wcscmp(argv[1], L"list")) return List();
    if (argc == 5 && !wcscmp(argv[1], L"play")) return Play(argv[2], argv[3], _wtoi(argv[4]));
    if (argc > 1 && !wcscmp(argv[1], L"capture")) return Capture();
    if (argc > 3 && !wcscmp(argv[1], L"record")) return Record(_wtoi(argv[2]), argv[3]); // seconds, file
    if (argc > 1 && !wcscmp(argv[1], L"arm")) // start recording what the driver sends
    {
        HANDLE h = OpenControl(); ULONG one = 1; DWORD err = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_CAPTURE, KSPROPERTY_TYPE_SET, &one, sizeof(one), nullptr);
        Check(!err, "start recording", err); return g_failures;
    }
    if (argc > 1 && !wcscmp(argv[1], L"check")) return Analyse(OpenControl(), argc > 2 ? wcstoul(argv[2], nullptr, 10) : 44100);
    if (argc > 5 && !wcscmp(argv[1], L"tune")) // tune <ASIO samples> <ms per transfer> <transfers> <reserve us>; 0 0 0 = automatic
    {
        HANDLE h = OpenControl(); KA6_SEND_TUNING t{wcstoul(argv[3], nullptr, 10), wcstoul(argv[4], nullptr, 10), wcstoul(argv[5], nullptr, 10)};
        DWORD err = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_SEND_TUNING, KSPROPERTY_TYPE_SET, &t, sizeof(t), nullptr);
        const ULONG want = wcstoul(argv[2], nullptr, 10), sizes[] = {want == 2048 ? 1024u : 2048u, want}; // the driver ignores a size it already has
        for (ULONG size : sizes) if (!err) err = KsCall(h, KSPROPSETID_LowLatencyAudio, toInt(KsPropertyUACLowLatencyAudio::SetBufferPeriod), KSPROPERTY_TYPE_SET, &size, sizeof(size), nullptr);
        Check(!err, "set buffer size and send tuning", err); return g_failures;
    }
    if (argc > 2 && !wcscmp(argv[1], L"buffer")) // ASIO buffer size in samples
    {
        HANDLE h = OpenControl(); ULONG size = wcstoul(argv[2], nullptr, 10);
        DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : KsCall(h, KSPROPSETID_LowLatencyAudio, toInt(KsPropertyUACLowLatencyAudio::SetBufferPeriod), KSPROPERTY_TYPE_SET, &size, sizeof(size), nullptr);
        Check(!err, "set ASIO buffer size", err); return g_failures;
    }
    if (argc > 4 && !wcscmp(argv[1], L"send")) // send <ms per transfer> <transfers> <reserve us>, 0 0 0 = automatic; keeps the buffer size
    {
        HANDLE h = OpenControl(); KA6_SEND_TUNING t{wcstoul(argv[2], nullptr, 10), wcstoul(argv[3], nullptr, 10), wcstoul(argv[4], nullptr, 10)};
        DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_SEND_TUNING, KSPROPERTY_TYPE_SET, &t, sizeof(t), nullptr);
        Check(!err, "set send tuning", err); return g_failures;
    }
    if (argc > 2 && !wcscmp(argv[1], L"fastout")) // fastout 0|1
    {
        HANDLE h = OpenControl(); KA6_OPTIONS op{};
        DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_GET, &op, sizeof(op), nullptr);
        op.FastOutput = wcstoul(argv[2], nullptr, 10);
        if (!err) err = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_SET, &op, sizeof(op), nullptr);
        Check(!err, "set fast output", err); return g_failures;
    }
    if (argc > 2 && !wcscmp(argv[1], L"windows")) // windows 0 to 3: KA6_WINDOWS_BUFFERING
    {
        HANDLE h = OpenControl(); KA6_OPTIONS op{};
        DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_GET, &op, sizeof(op), nullptr);
        op.WindowsBuffering = wcstoul(argv[2], nullptr, 10);
        if (!err) err = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_SET, &op, sizeof(op), nullptr);
        Check(!err, "set Windows buffering", err); return g_failures;
    }
    if (argc > 2 && !wcscmp(argv[1], L"earlyin")) // earlyin 0 to 3, see KA6_OPTIONS
    {
        HANDLE h = OpenControl(); KA6_OPTIONS op{};
        DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_GET, &op, sizeof(op), nullptr);
        op.EarlyInput = wcstoul(argv[2], nullptr, 10);
        if (!err) err = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_SET, &op, sizeof(op), nullptr);
        Check(!err, "set early input", err); return g_failures;
    }
    if (argc > 2 && !wcscmp(argv[1], L"lead")) // lead 0: safest, 1: safe, 4 to 16: written this many eighths of a ms ahead
    {
        HANDLE h = OpenControl(); KA6_OPTIONS op{};
        DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_GET, &op, sizeof(op), nullptr);
        op.AsioSend = wcstoul(argv[2], nullptr, 10);
        if (!err) err = KsCall(h, KSPROPSETID_Ka6, KSPROPERTY_KA6_OPTIONS, KSPROPERTY_TYPE_SET, &op, sizeof(op), nullptr);
        Check(!err, "set ASIO send setting", err); return g_failures;
    }
    if (argc > 2 && !wcscmp(argv[1], L"rate")) // sample rate in Hz
    {
        HANDLE h = OpenControl(); ULONG rate = wcstoul(argv[2], nullptr, 10);
        DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : KsCall(h, KSPROPSETID_LowLatencyAudio, toInt(KsPropertyUACLowLatencyAudio::ChangeSampleRate), KSPROPERTY_TYPE_SET, &rate, sizeof(rate), nullptr);
        Check(!err, "set sample rate", err); return g_failures;
    }
    g_early = argc > 1 && !wcscmp(argv[1], L"early");
    if (argc > 1 && (g_early || !wcscmp(argv[1], L"stats"))) return Props(nullptr, true);
    if (argc == 3 && !wcscmp(argv[1], L"clock")) return Props(nullptr, false, _wtoi(argv[2]));
    KA6_DIRECT_MONITOR m{};
    const bool mon = argc == 5 && !wcscmp(argv[1], L"mon"); // mon <enabled> <out12> <out34>
    if (mon) m = {(ULONG)_wtoi(argv[2]), (ULONG)_wtoi(argv[3]), (ULONG)_wtoi(argv[4])};
    int r = (argc > 1 && !wcscmp(argv[1], L"audio")) ? Audio() : Props(mon ? &m : nullptr);
    printf("%d failure(s)\n", r);
    return r;
}
