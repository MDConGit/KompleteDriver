// Licensed under the MIT License
// Loads our ASIO DLL the way a host would, plays a quiet tone and measures the callbacks.
// asiotest [buffer samples, 0 = preferred] [seconds] [part of the driver name in the registry]
// asiotest list
#define NOMINMAX
#include "../src/uac2-asio/AsioInterface.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <vector>

static CLSID g_driver = {0xb7a1d6f2, 0x2c95, 0x4e38, {0xa0, 0xd4, 0x5f, 0x6e, 0x93, 0xc1, 0xb8, 0x2d}};
static IASIO * g_asio; static std::vector<ASIOBufferInfo> g_buf; static std::vector<ASIOChannelInfo> g_ch;
static double g_in[64]; static ASIOInt32 g_size; static double g_rate, g_phase, g_peak; static volatile LONG g_calls, g_overloads, g_resets; static std::vector<LONGLONG> g_times;

static void Switch(ASIOInt32 half, ASIOBool)
{
    LARGE_INTEGER t; QueryPerformanceCounter(&t); if (g_times.size() < g_times.capacity()) g_times.push_back(t.QuadPart);
    for (ASIOInt32 i = 0; i < g_size; ++i)
    {
        const double v = 0.01 * sin(g_phase); g_phase = fmod(g_phase + 6.283185307179586 * 997 / g_rate, 6.283185307179586);
        for (size_t c = 0; c < g_buf.size(); ++c)
        {
            void * p = g_buf[c].buffers[half];
            const double o = (g_buf[c].channelNum < 2) ? v : 0;
            if (g_buf[c].isInput) { if (g_ch[c].type == ASIOSTInt32LSB) { const double a = fabs(((int *)p)[i] / 2147483648.0); g_peak = std::max(g_peak, a); g_in[c % 64] = std::max(g_in[c % 64], a); } continue; }
            switch (g_ch[c].type)
            {
            case ASIOSTInt32LSB: ((int *)p)[i] = (int)(o * 2147483647.0); break;
            case ASIOSTInt16LSB: ((short *)p)[i] = (short)(o * 32767.0); break;
            case ASIOSTFloat32LSB: ((float *)p)[i] = (float)o; break;
            case ASIOSTInt24LSB: { int s = (int)(o * 8388607.0); memcpy((char *)p + i * 3, &s, 3); break; }
            }
        }
    }
    g_asio->outputReady(); InterlockedIncrement(&g_calls);
}
static ASIOTime * SwitchTime(ASIOTime * t, ASIOInt32 half, ASIOBool d) { Switch(half, d); return t; }
static void Rate(ASIOSampleRate r) { printf("rate changed to %.0f\n", r); }
static ASIOInt32 Message(ASIOInt32 s, ASIOInt32 v, void *, double *)
{
    switch (s)
    {
    case kAsioSelectorSupported: return v == kAsioEngineVersion || v == kAsioResetRequest || v == kAsioOverload || v == kAsioSupportsTimeInfo;
    case kAsioEngineVersion: return 2;
    case kAsioSupportsTimeInfo: return 1;
    case kAsioResetRequest: InterlockedIncrement(&g_resets); return 1;
    case kAsioOverload: InterlockedIncrement(&g_overloads); return 1;
    }
    return 0;
}
static int Fail(const char * what, long e) { char m[256]{}; if (g_asio) g_asio->getErrorMessage(m); printf("FAIL  %s (%ld / 0x%lx) %s\n", what, e, e, m); fflush(stdout); return 1; }

// Lists the installed drivers, or finds one by part of its name.
static bool FindDriver(const char * part)
{
    HKEY root; bool found = false; char name[256];
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASIO", 0, KEY_READ, &root)) return false;
    for (DWORD i = 0; !found; ++i)
    {
        DWORD cb = sizeof(name); if (RegEnumKeyExA(root, i, name, &cb, nullptr, nullptr, nullptr, nullptr)) break;
        wchar_t wide[256], id[64]{}; DWORD size = sizeof(id); MultiByteToWideChar(CP_ACP, 0, name, -1, wide, 256);
        if (RegGetValueW(root, wide, L"CLSID", RRF_RT_REG_SZ, nullptr, id, &size)) continue;
        if (!part) { printf("%s  %ls\n", name, id); continue; }
        if (strstr(name, part)) found = SUCCEEDED(CLSIDFromString(id, &g_driver));
    }
    RegCloseKey(root); return found;
}

int main(int argc, char ** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "list")) { FindDriver(nullptr); return 0; }
    if (argc > 3 && !FindDriver(argv[3])) { printf("FAIL  no ASIO driver called %s\n", argv[3]); return 1; }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HRESULT hr = CoCreateInstance(g_driver, nullptr, CLSCTX_INPROC_SERVER, g_driver, (void **)&g_asio);
    if (FAILED(hr)) return Fail("load the DLL", hr);
    if (!g_asio->init(GetDesktopWindow())) return Fail("init", 0);
    char name[64]{}; g_asio->getDriverName(name); printf("PASS  loaded %s, version %d\n", name, g_asio->getDriverVersion());
    ASIOInt32 in = 0, out = 0, lo = 0, hi = 0, pref = 0, gran = 0, li = 0, lout = 0; ASIOError e;
    if ((e = g_asio->getChannels(&in, &out))) return Fail("getChannels", e);
    if ((e = g_asio->getBufferSize(&lo, &hi, &pref, &gran))) return Fail("getBufferSize", e);
    if ((e = g_asio->getSampleRate(&g_rate))) return Fail("getSampleRate", e);
    printf("      %d in, %d out, %.0f Hz, buffer %d to %d, preferred %d, step %d\n", in, out, g_rate, lo, hi, pref, gran);
    g_size = (argc > 1 && atoi(argv[1])) ? atoi(argv[1]) : pref; const int seconds = argc > 2 ? atoi(argv[2]) : 4;
    for (int c = 0; c < in + out; ++c)
    {
        ASIOBufferInfo b{}; b.isInput = c < in; b.channelNum = c < in ? c : c - in; g_buf.push_back(b);
        ASIOChannelInfo i{}; i.isInput = b.isInput; i.channel = b.channelNum; if ((e = g_asio->getChannelInfo(&i))) return Fail("getChannelInfo", e);
        g_ch.push_back(i); printf("      %s %d: %s, type %d\n", b.isInput ? "in " : "out", b.channelNum, i.name, i.type);
    }
    ASIOCallbacks cb{Switch, Rate, Message, SwitchTime}; g_times.reserve(1 << 20);
    if ((e = g_asio->createBuffers(g_buf.data(), in + out, g_size, &cb))) return Fail("createBuffers", e);
    if ((e = g_asio->getLatencies(&li, &lout))) return Fail("getLatencies", e);
    printf("PASS  buffers of %d samples (%.2f ms); driver reports delay in %d (%.2f ms), out %d (%.2f ms)\n", g_size, 1000 * g_size / g_rate, li, 1000 * li / g_rate, lout, 1000 * lout / g_rate);
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    if ((e = g_asio->start())) return Fail("start", e);
    for (int s = 0; s < seconds * 10; ++s) { MSG m; while (PeekMessage(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessage(&m); Sleep(100); }
    e = g_asio->stop(); if (e) return Fail("stop", e);
    const double expect = seconds * g_rate / g_size; std::vector<double> d; for (size_t i = 11; i < g_times.size(); ++i) d.push_back(1000.0 * (g_times[i] - g_times[i - 1]) / f.QuadPart);
    std::sort(d.begin(), d.end());
    if (d.empty()) return Fail("no callbacks", 0);
    printf("%s  callbacks %ld, expected about %.0f\n", fabs(g_calls - expect) < expect * 0.05 + 4 ? "PASS" : "FAIL", g_calls, expect);
    printf("      gap ms: shortest %.2f, middle %.2f, 99.9%% %.2f, longest %.2f | overloads %ld, resets %ld, input peak %.5f\n", d.front(), d[d.size() / 2], d[(size_t)(d.size() * 0.999)], d.back(), g_overloads, g_resets, g_peak);
    printf("      input peaks:"); for (int c = 0; c < in && c < 64; ++c) printf(" %.5f", g_in[c]); printf("\n");
    e = g_asio->disposeBuffers(); if (e) return Fail("disposeBuffers", e);
    g_asio->Release(); g_asio = nullptr; CoUninitialize(); printf("PASS  closed cleanly\n"); return 0;
}
