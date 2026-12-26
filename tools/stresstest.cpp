// Licensed under the MIT License
// Opens and closes the KA6 in awkward ways and checks that audio really runs each time.
// stresstest asio <cycles> <seed>   open, play for a random time, close; sometimes start and stop twice, or close without stopping
// stresstest hold <seconds>         play until stopped, reopening when the driver asks for it. Meant to be killed or disturbed
// stresstest windows <cycles> <seed> open and close Windows streams on the KA6's outputs and inputs
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include "../src/uac2-asio/AsioInterface.h"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const CLSID c_driver = {0xb7a1d6f2, 0x2c95, 0x4e38, {0xa0, 0xd4, 0x5f, 0x6e, 0x93, 0xc1, 0xb8, 0x2d}};
static IASIO * g_asio; static std::vector<ASIOBufferInfo> g_buf; static ASIOInt32 g_size;
static volatile LONG g_calls, g_resets; static unsigned g_seed = 1;
static unsigned Random(unsigned below) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed % below; }

static void Switch(ASIOInt32 half, ASIOBool)
{
    static unsigned at;
    for (auto & b : g_buf) if (!b.isInput) for (ASIOInt32 i = 0; i < g_size; ++i) ((int *)b.buffers[half])[i] = (((at + i) / 100) & 1) ? 4000000 : -4000000; // quiet, about -54 dB
    at += g_size; InterlockedIncrement(&g_calls); g_asio->outputReady();
}
static ASIOTime * SwitchTime(ASIOTime * t, ASIOInt32 half, ASIOBool d) { Switch(half, d); return t; }
static void Rate(ASIOSampleRate) {}
static ASIOInt32 Message(ASIOInt32 s, ASIOInt32 v, void *, double *)
{
    if (s == kAsioSelectorSupported) return v == kAsioEngineVersion || v == kAsioResetRequest || v == kAsioSupportsTimeInfo;
    if (s == kAsioEngineVersion) return 2;
    if (s == kAsioSupportsTimeInfo) return 1;
    if (s == kAsioResetRequest) { InterlockedIncrement(&g_resets); return 1; }
    return 0;
}
static void Pump(DWORD ms) { const ULONGLONG end = GetTickCount64() + ms; do { MSG m; while (PeekMessage(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessage(&m); Sleep(2); } while (GetTickCount64() < end); }
static ASIOCallbacks g_callbacks{Switch, Rate, Message, SwitchTime};
static const char * Open(double & rate)
{
    if (FAILED(CoCreateInstance(c_driver, nullptr, CLSCTX_INPROC_SERVER, c_driver, (void **)&g_asio))) { g_asio = nullptr; return "load"; }
    if (!g_asio->init(GetDesktopWindow())) return "init";
    ASIOInt32 in = 0, out = 0, lo, hi, gran; g_buf.clear();
    if (g_asio->getChannels(&in, &out)) return "getChannels";
    if (g_asio->getSampleRate(&rate)) return "getSampleRate";
    if (g_asio->getBufferSize(&lo, &hi, &g_size, &gran)) return "getBufferSize";
    for (int c = 0; c < in + out; ++c) { ASIOBufferInfo b{}; b.isInput = c < in; b.channelNum = c < in ? c : c - in; g_buf.push_back(b); }
    if (g_asio->createBuffers(g_buf.data(), in + out, g_size, &g_callbacks)) return "createBuffers";
    return g_asio->start() ? "start" : nullptr;
}
static void Close(bool stop, bool dispose) { if (g_asio) { if (stop) g_asio->stop(); if (dispose) g_asio->disposeBuffers(); g_asio->Release(); g_asio = nullptr; } }

static int Asio(int cycles)
{
    int bad = 0, silent = 0; long total = 0; DWORD slowest = 0;
    for (int i = 0; i < cycles; ++i)
    {
        double rate = 0; g_calls = 0; const ULONGLONG t = GetTickCount64();
        if (const char * what = Open(rate)) { char m[128]{}; if (g_asio) g_asio->getErrorMessage(m); printf("FAIL  cycle %d: %s %s\n", i, what, m); Close(true, true); if (++bad > 3) break; Sleep(200); continue; }
        slowest = std::max(slowest, (DWORD)(GetTickCount64() - t));
        const unsigned kind = Random(8);
        if (kind < 2) { Pump(Random(12)); } // closed again almost at once
        else
        {
            Pump(250 + Random(150));
            if (g_calls < 10) { ++silent; printf("FAIL  cycle %d: only %ld callbacks at %.0f Hz\n", i, g_calls, rate); }
            if (kind == 2) { g_asio->stop(); g_calls = 0; if (g_asio->start()) { ++bad; printf("FAIL  cycle %d: second start\n", i); } Pump(250); if (g_calls < 10) { ++silent; printf("FAIL  cycle %d: silent after second start\n", i); } }
        }
        total += g_calls; Close(kind != 3, kind != 4);
    }
    printf("%s  %d ASIO cycles, %d errors, %d silent, slowest open %lu ms, resets asked %ld\n", bad || silent ? "FAIL" : "PASS", cycles, bad, silent, slowest, g_resets);
    return bad + silent;
}
static int Hold(int seconds)
{
    int quiet = 0, reopened = 0, failed = 0; double rate = 0; const char * what = Open(rate); if (what) { printf("FAIL  %s\n", what); return 1; }
    const ULONGLONG end = GetTickCount64() + seconds * 1000ULL; ULONGLONG lastSound = GetTickCount64(), worst = 0;
    while (GetTickCount64() < end)
    {
        const LONG before = g_calls; Pump(100);
        if (g_calls != before) lastSound = GetTickCount64(); else ++quiet;
        worst = std::max(worst, GetTickCount64() - lastSound);
        if (InterlockedExchange(&g_resets, 0) || !g_asio) { Close(true, true); ++reopened; if (Open(rate)) { ++failed; Close(true, true); Sleep(100); } }
    }
    const bool alive = GetTickCount64() - lastSound < 1000; Close(true, true);
    printf("%s  held %d s, reopened %d times (%d tries failed), longest silence %llu ms, playing at the end: %s\n", alive ? "PASS" : "FAIL", seconds, reopened, failed, worst, alive ? "yes" : "NO");
    return !alive;
}
static int Windows(int cycles)
{
    IMMDeviceEnumerator * e; if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e)))) return 1;
    std::vector<std::pair<IMMDevice *, bool>> devices;
    for (int flow = 0; flow < 2; ++flow)
    {
        IMMDeviceCollection * c; UINT n = 0; if (FAILED(e->EnumAudioEndpoints(flow ? eCapture : eRender, DEVICE_STATE_ACTIVE, &c))) return 1; c->GetCount(&n);
        for (UINT i = 0; i < n; ++i) { IMMDevice * d; IPropertyStore * s; PROPVARIANT v; PropVariantInit(&v); c->Item(i, &d); d->OpenPropertyStore(STGM_READ, &s); s->GetValue(PKEY_Device_FriendlyName, &v); if (v.vt == VT_LPWSTR && wcsstr(v.pwszVal, L"Komplete")) devices.push_back({d, flow == 1}); }
    }
    if (devices.empty()) { printf("FAIL  no KA6 devices in Windows\n"); return 1; }
    int bad = 0, stuck = 0;
    for (int i = 0; i < cycles; ++i)
    {
        auto & d = devices[Random((unsigned)devices.size())]; IAudioClient * a = nullptr; WAVEFORMATEX * f = nullptr; UINT32 frames = 0; HRESULT hr;
        if (FAILED(hr = d.first->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&a)) || FAILED(hr = a->GetMixFormat(&f)) || FAILED(hr = a->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, f, nullptr)) || FAILED(hr = a->GetBufferSize(&frames)) || FAILED(hr = a->Start()))
        { ++bad; printf("cycle %d: Windows stream refused, 0x%08lx\n", i, (unsigned long)hr); if (a) a->Release(); Sleep(50); continue; }
        if (!d.second) // silence, kept filled so the stream runs
        {
            IAudioRenderClient * r; if (SUCCEEDED(a->GetService(IID_PPV_ARGS(&r)))) { BYTE * p; if (SUCCEEDED(r->GetBuffer(frames, &p))) r->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT); r->Release(); }
        }
        Sleep(20 + Random(200));
        if (Random(3) == 0) { IAudioClock * k; UINT64 x = 0, y = 0; if (SUCCEEDED(a->GetService(IID_PPV_ARGS(&k)))) { Sleep(30); k->GetPosition(&x, nullptr); Sleep(30); k->GetPosition(&y, nullptr); if (x == 0 && y == 0) ++stuck; k->Release(); } }
        a->Stop(); a->Release(); CoTaskMemFree(f);
    }
    printf("INFO  %d Windows cycles on %zu devices, %d refused, %d not moving\n", cycles, devices.size(), bad, stuck);
    return 0;
}
int main(int argc, char ** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0); if (argc < 3) { printf("stresstest asio|windows <cycles> <seed> | hold <seconds>\n"); return 1; }
    g_seed = argc > 3 ? atoi(argv[3]) * 2654435761u | 1 : 1;
    const bool windows = !strcmp(argv[1], "windows"); CoInitializeEx(nullptr, windows ? COINIT_MULTITHREADED : COINIT_APARTMENTTHREADED);
    return windows ? Windows(atoi(argv[2])) : !strcmp(argv[1], "hold") ? Hold(atoi(argv[2])) : Asio(atoi(argv[2]));
}
