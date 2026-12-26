// Licensed under the MIT License
// Measures the real delay of an ASIO driver through a cable from an output to an input.
// looptest <output 1..> <input 1..> [buffer samples, 0 = preferred] [seconds] [part of the driver name] [level]
// looptest self
// looptest wait <output> <seconds>: plays until an input picks it up, returns 100 + that input
#define NOMINMAX
#include "../src/uac2-asio/AsioInterface.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static CLSID g_driver = {0xb7a1d6f2, 0x2c95, 0x4e38, {0xa0, 0xd4, 0x5f, 0x6e, 0x93, 0xc1, 0xb8, 0x2d}};
static IASIO * g_asio; static std::vector<ASIOBufferInfo> g_buf; static ASIOInt32 g_size, g_ins; static double g_rate;
static int g_out, g_in, g_out2 = -1; // LOOPTEST_ALSO: a second output that plays the same
 static std::vector<float> g_burst, g_rec; static size_t g_pos, g_every; static double g_peaks[64];
static volatile LONG g_resets, g_overloads;
static const size_t c_burst = 1024, c_search = 4096;

static void MakeBurst(double level)
{
    unsigned x = 12345; double last = 0; g_burst.resize(c_burst);
    for (size_t i = 0; i < c_burst; ++i)
    {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        const double white = x / 4294967296.0 * 2 - 1; last += 0.5 * (white - last); // softer on the top end
        g_burst[i] = (float)(level * last * 0.5 * (1 - cos(6.283185307179586 * i / (c_burst - 1))));
    }
}
static std::vector<float> g_music; // wait mode: a looped track instead of the bursts, on outputs 1 to 4
static void LoadMusic(const char * path, double level)
{
    FILE * f = nullptr; if (fopen_s(&f, path, "rb")) return;
    std::vector<unsigned char> d; unsigned char b[65536]; size_t n; while ((n = fread(b, 1, sizeof(b), f)) > 0) d.insert(d.end(), b, b + n); fclose(f);
    if (d.size() < 44 || memcmp(&d[0], "RIFF", 4)) return;
    unsigned ch = 0, rate = 0, bits = 0;
    for (size_t at = 12; at + 8 <= d.size();)
    {
        unsigned size; memcpy(&size, &d[at + 4], 4); const size_t body = at + 8, len = std::min((size_t)size, d.size() - body);
        if (!memcmp(&d[at], "fmt ", 4) && len >= 16) { ch = d[body + 2]; memcpy(&rate, &d[body + 4], 4); bits = d[body + 14]; }
        if (!memcmp(&d[at], "data", 4) && ch && rate && bits == 16)
        {
            const size_t frames = len / (2 * ch), out = (size_t)(frames * g_rate / rate); double peak = 1e-9; g_music.resize(out);
            auto s = [&](size_t i) { short v; memcpy(&v, &d[body + std::min(i, frames - 1) * 2 * ch], 2); return v / 32768.0; };
            for (size_t i = 0; i < out; ++i) { const double x = i * (double)rate / g_rate; const size_t k = (size_t)x; g_music[i] = (float)(s(k) + (s(k + 1) - s(k)) * (x - k)); peak = std::max(peak, fabs((double)g_music[i])); }
            for (float & v : g_music) v = (float)(v * level / peak);
            return;
        }
        at = body + size + (size & 1);
    }
}
static float Out(size_t p) { const size_t q = p % g_every; return q < c_burst ? g_burst[q] : 0.0f; }

static void Switch(ASIOInt32 half, ASIOBool)
{
    for (size_t c = 0; c < g_buf.size(); ++c)
    {
        int * p = (int *)g_buf[c].buffers[half];
        if (g_buf[c].isInput)
        {
            double & peak = g_peaks[g_buf[c].channelNum % 64];
            for (ASIOInt32 i = 0; i < g_size; ++i) { const double v = p[i] / 2147483648.0; peak = std::max(peak, fabs(v)); if (g_buf[c].channelNum == g_in && g_pos + i < g_rec.size()) g_rec[g_pos + i] = (float)v; }
        }
        else if (!g_music.empty()) for (ASIOInt32 i = 0; i < g_size; ++i) p[i] = (g_buf[c].channelNum < 4) ? (int)(g_music[(g_pos + i) % g_music.size()] * 2147483647.0) : 0;
        else for (ASIOInt32 i = 0; i < g_size; ++i) p[i] = (g_buf[c].channelNum == g_out || g_buf[c].channelNum == g_out2) ? (int)(Out(g_pos + i) * 2147483647.0) : 0;
    }
    g_pos += g_size; g_asio->outputReady();
}
static ASIOTime * SwitchTime(ASIOTime * t, ASIOInt32 half, ASIOBool d) { Switch(half, d); return t; }
static void Rate(ASIOSampleRate) {}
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
static int Fail(const char * what, long e) { char m[256]{}; if (g_asio) g_asio->getErrorMessage(m); printf("FAIL  %s (%ld) %s\n", what, e, m); return 1; }
static bool FindDriver(const char * part)
{
    HKEY root; bool found = false; char name[256];
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASIO", 0, KEY_READ, &root)) return false;
    for (DWORD i = 0; !found; ++i)
    {
        DWORD cb = sizeof(name); if (RegEnumKeyExA(root, i, name, &cb, nullptr, nullptr, nullptr, nullptr)) break;
        wchar_t wide[256], id[64]{}; DWORD size = sizeof(id); MultiByteToWideChar(CP_ACP, 0, name, -1, wide, 256);
        if (!RegGetValueW(root, wide, L"CLSID", RRF_RT_REG_SZ, nullptr, id, &size) && strstr(name, part)) found = SUCCEEDED(CLSIDFromString(id, &g_driver));
    }
    RegCloseKey(root); return found;
}

// Delay in samples from writing to the output buffer until the same sound is in an input buffer.
static int Analyse(size_t recorded)
{
    double eb = 0; for (float v : g_burst) eb += (double)v * v;
    std::vector<double> delays; int weak = 0; double gain = 0;
    for (size_t at = 2 * g_every; at + c_burst + c_search + 1 < recorded; at += g_every)
    {
        std::vector<double> r(c_search); size_t best = 0;
        for (size_t d = 0; d < c_search; ++d) { double s = 0; for (size_t i = 0; i < c_burst; ++i) s += (double)g_burst[i] * g_rec[at + d + i]; r[d] = s; if (fabs(s) > fabs(r[best])) best = d; }
        double er = 0; for (size_t i = 0; i < c_burst; ++i) er += (double)g_rec[at + best + i] * g_rec[at + best + i];
        const double match = er > 0 ? fabs(r[best]) / sqrt(er * eb) : 0;
        if (match < 0.8 || best == 0 || best + 1 >= c_search) { ++weak; continue; }
        const double a = fabs(r[best - 1]), b = fabs(r[best]), c = fabs(r[best + 1]);
        delays.push_back(best + 0.5 * (a - c) / (a - 2 * b + c)); gain += b / eb;
    }
    if (delays.empty()) { printf("FAIL  the bursts did not come back (%d weak)\n", weak); return 1; }
    const double first = delays.front(), last = delays.back(); gain /= delays.size(); std::sort(delays.begin(), delays.end());
    const double mid = delays[delays.size() / 2], ms = 1000 / g_rate;
    printf("DELAY %.2f samples = %.3f ms | %zu bursts, lowest %.3f, highest %.3f, first %.3f, last %.3f ms | weak %d | returned level %.3f\n", mid, mid * ms, delays.size(), delays.front() * ms, delays.back() * ms, first * ms, last * ms, weak, gain);
    return 0;
}

int main(int argc, char ** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "self")) // known delay of 372 samples, half level, inverted, with noise
    {
        g_rate = 96000; g_every = 24000; MakeBurst(0.03); g_rec.resize(400000); unsigned x = 99;
        for (size_t i = 372; i < g_rec.size(); ++i) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; g_rec[i] = -0.5f * Out(i - 372) + (float)((x / 4294967296.0 - 0.5) * 0.0005); }
        return Analyse(g_rec.size());
    }
    const bool wait = argc > 3 && !strcmp(argv[1], "wait");
    if (argc < 3) { printf("looptest <output> <input> [buffer] [seconds] [driver name] [level]\n"); return 1; }
    g_out = atoi(argv[wait ? 2 : 1]) - 1; g_in = wait ? 0 : atoi(argv[2]) - 1; const int seconds = wait ? atoi(argv[3]) : argc > 4 ? atoi(argv[4]) : 5;
    if (!wait && argc > 5 && !FindDriver(argv[5])) { printf("FAIL  no ASIO driver called %s\n", argv[5]); return 1; }
    const double level = !wait && argc > 6 ? std::min(atof(argv[6]), 0.25) : 0.03;
    if (const char * also = getenv("LOOPTEST_ALSO")) g_out2 = atoi(also) - 1;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HRESULT hr = CoCreateInstance(g_driver, nullptr, CLSCTX_INPROC_SERVER, g_driver, (void **)&g_asio); if (FAILED(hr)) return Fail("load the DLL", hr);
    if (!g_asio->init(GetDesktopWindow())) return Fail("init", 0);
    ASIOInt32 in = 0, out = 0, lo = 0, hi = 0, pref = 0, gran = 0, li = 0, lout = 0; ASIOError e;
    if ((e = g_asio->getChannels(&in, &out))) return Fail("getChannels", e);
    if (g_out < 0 || g_out >= out || g_in < 0 || g_in >= in) return Fail("channel numbers", 0);
    if (const char * rate = getenv("LOOPTEST_RATE")) { if ((e = g_asio->setSampleRate(atof(rate)))) return Fail("setSampleRate", e); Sleep(1500); }
    if ((e = g_asio->getSampleRate(&g_rate))) return Fail("getSampleRate", e);
    if ((e = g_asio->getBufferSize(&lo, &hi, &pref, &gran))) return Fail("getBufferSize", e);
    if (getenv("LOOPTEST_INFO")) { printf("%.0f Hz, buffer %d\n", g_rate, pref); g_asio->Release(); return 0; } // the size can depend on the rate
    char name[64]{}; g_asio->getDriverName(name); printf("      %s, buffers %d to %d, preferred %d, step %d\n", name, lo, hi, pref, gran);
    g_size = (!wait && argc > 3 && atoi(argv[3])) ? atoi(argv[3]) : pref; g_ins = in;
    for (int c = 0; c < in + out; ++c)
    {
        ASIOBufferInfo b{}; b.isInput = c < in; b.channelNum = c < in ? c : c - in; g_buf.push_back(b);
        ASIOChannelInfo i{}; i.isInput = b.isInput; i.channel = b.channelNum; if ((e = g_asio->getChannelInfo(&i))) return Fail("getChannelInfo", e);
        if (i.type != ASIOSTInt32LSB) return Fail("sample type is not Int32", i.type);
    }
    g_every = (size_t)(g_rate / 4); MakeBurst(level); g_rec.assign((size_t)(g_rate * seconds), 0.0f);
    if (wait) { LoadMusic(argc > 4 ? argv[4] : "", 0.15); printf("      music: %.1f s\n", g_music.size() / g_rate); }
    ASIOCallbacks cb{Switch, Rate, Message, SwitchTime};
    if ((e = g_asio->createBuffers(g_buf.data(), in + out, g_size, &cb))) return Fail("createBuffers", e);
    if ((e = g_asio->getLatencies(&li, &lout))) return Fail("getLatencies", e);
    printf("      %.0f Hz, %d samples | driver reports in %.3f + out %.3f = %.3f ms (%d samples)\n", g_rate, g_size, 1000 * li / g_rate, 1000 * lout / g_rate, 1000 * (li + lout) / g_rate, li + lout);
    if ((e = g_asio->start())) return Fail("start", e);
    int found = 0, before = -1;
    for (int s = 0; wait && !found && s < seconds; ++s)
    {
        for (int i = 0; i < 10; ++i) { MSG m; while (PeekMessage(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessage(&m); Sleep(100); }
        int best = 0; double p[4]{}; for (int c = 0; c < 4 && c < in; ++c) { p[c] = g_peaks[c]; g_peaks[c] = 0; if (p[c] > p[best]) best = c; }
        if (s % 10 == 0 || p[best] > 0.002) printf("%3d s: inputs 1-4 %.4f %.4f %.4f %.4f\n", s, p[0], p[1], p[2], p[3]);
        if (p[best] > 0.002 && before == best) found = 100 + best + 1;
        before = p[best] > 0.002 ? best : -1;
    }
    if (wait) { g_asio->stop(); g_asio->disposeBuffers(); g_asio->Release(); return found; }
    for (int s = 0; s < seconds * 10 + 3; ++s) { MSG m; while (PeekMessage(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessage(&m); Sleep(100); }
    g_asio->stop(); g_asio->disposeBuffers(); g_asio->Release(); g_asio = nullptr;
    const int bad = Analyse(std::min(g_pos, g_rec.size()));
    printf("      input peaks:"); for (int c = 0; c < in && c < 64; ++c) printf(" %.4f", g_peaks[c]); printf(" | overloads %ld, resets %ld\n", g_overloads, g_resets);
    CoUninitialize(); return bad;
}
