// Licensed under the MIT License
// Measures the round trip through normal Windows audio, with a cable from output 3 or 4 to input 3 or 4.
// It plays a short click every 100 ms and times how long until a program that reads the input sees it.
// wasapitest [seconds] [default] [raw | rawin]
//   old: opens the streams the way most programs do. hold: plays silence, to see what that does for another program
//   tone: plays a quiet steady tone instead and counts breaks in what comes back; use it with raw
//   default: the usual 10 ms blocks instead of the smallest ones. raw: without the effects Windows adds; rawin: for the input only
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAIL  %s: %08lx\n", #x, hr_); return 1; } } while (0)

// Not a multiple of 1000/6: a block that comes too late repeats the audio of 6 ms before, and must not fit in by chance.
constexpr double c_ToneHz = 1037.0;

struct Stream
{
    IAudioClient3 * Client{};
    WAVEFORMATEX *  Format{};
    UINT32          Period{};
    UINT32          Buffer{};
    HANDLE          Event{};
};

static IMMDevice * Find(IMMDeviceEnumerator * all, EDataFlow flow, const wchar_t * start)
{
    IMMDeviceCollection * list{}; UINT count = 0;
    if (FAILED(all->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &list))) return nullptr;
    list->GetCount(&count);
    for (UINT i = 0; i < count; ++i)
    {
        IMMDevice * device{}; IPropertyStore * props{}; PROPVARIANT name; PropVariantInit(&name);
        if (FAILED(list->Item(i, &device)) || FAILED(device->OpenPropertyStore(STGM_READ, &props)) || FAILED(props->GetValue(PKEY_Device_FriendlyName, &name)) || (name.vt != VT_LPWSTR)) continue;
        const std::wstring text = name.pwszVal;
        if ((text.rfind(start, 0) == 0) && (text.find(L"Komplete Audio 6") != std::wstring::npos)) return device;
    }
    return nullptr;
}

static int Open(IMMDevice * device, bool smallest, bool raw, bool old, Stream & s, const char * name)
{
    CHECK(device->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(&s.Client)));
    if (raw)
    {
        AudioClientProperties properties{sizeof(properties), FALSE, AudioCategory_Other, AUDCLNT_STREAMOPTIONS_RAW};
        CHECK(s.Client->SetClientProperties(&properties));
    }
    CHECK(s.Client->GetMixFormat(&s.Format));
    UINT32 usual = 0, step = 0, low = 0, high = 0;
    CHECK(s.Client->GetSharedModeEnginePeriod(s.Format, &usual, &step, &low, &high));
    s.Period = smallest ? low : usual;
    if (old)
    {
        CHECK(s.Client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, s.Format, nullptr));
    }
    else
    {
        CHECK(s.Client->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, s.Period, s.Format, nullptr));
    }
    CHECK(s.Client->GetBufferSize(&s.Buffer));
    s.Event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK(s.Client->SetEventHandle(s.Event));
    printf("%s: %lu Hz, %u channels, blocks of %u (%.2f ms), buffer %u\n", name, s.Format->nSamplesPerSec, s.Format->nChannels, s.Period, s.Period * 1000.0 / s.Format->nSamplesPerSec, s.Buffer);
    if (s.Format->wBitsPerSample != 32) { printf("FAIL  the mixer does not use 32-bit float\n"); return 1; }
    return 0;
}

int wmain(int argc, wchar_t ** argv)
{
    const double seconds = std::clamp((argc > 1) ? _wtof(argv[1]) : 8.0, 1.0, 60.0);
    bool         smallest = true, rawIn = false, rawOut = false, tone = false, old = false, hold = false;
    for (int i = 2; i < argc; ++i)
    {
        old = old || !wcscmp(argv[i], L"old");
        hold = hold || !wcscmp(argv[i], L"hold");
        tone = tone || !wcscmp(argv[i], L"tone");
        smallest = smallest && wcscmp(argv[i], L"default");
        rawIn = rawIn || !wcscmp(argv[i], L"raw") || !wcscmp(argv[i], L"rawin");
        rawOut = rawOut || !wcscmp(argv[i], L"raw");
    }
    CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    IMMDeviceEnumerator * all{};
    CHECK(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all)));
    IMMDevice * outDevice = Find(all, eRender, L"Output 3");
    IMMDevice * inDevice = Find(all, eCapture, L"Input 3");
    if (!outDevice || !inDevice) { printf("FAIL  output 3/4 or input 3/4 not found\n"); return 1; }
    Stream out, in;
    if (Open(outDevice, smallest, rawOut, old, out, "output") || Open(inDevice, smallest, rawIn, old, in, "input")) return 1;
    IAudioRenderClient * render{}; IAudioCaptureClient * capture{};
    CHECK(out.Client->GetService(IID_PPV_ARGS(&render)));
    CHECK(in.Client->GetService(IID_PPV_ARGS(&capture)));

    LARGE_INTEGER frequency; QueryPerformanceFrequency(&frequency);
    const auto now = [&] { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / frequency.QuadPart; };
    DWORD task = 0;
    AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);

    const double outRate = out.Format->nSamplesPerSec, inRate = in.Format->nSamplesPerSec;
    std::vector<double> sent, results;
    UINT64  written = 0;
    UINT32  gaps = 0, misses = 0;
    double  quietUntil = 0, peak = 0;
    size_t  matched = 0;
    std::vector<float> heard, heardB;
    // Growing these while running stalls the test for longer than one small block, which sounds like a fault in the driver.
    heard.assign(static_cast<size_t>((seconds + 2) * inRate), 0.0f); heardB = heard;
    heard.clear(); heardB.clear();
    // Keep one block queued, as a program that wants low delay would.
    const auto fill = [&]() -> HRESULT {
        UINT32 queued = 0; HRESULT hr = out.Client->GetCurrentPadding(&queued);
        if (FAILED(hr)) return hr;
        const UINT32 count = std::min(out.Period, out.Buffer - queued);
        if (count == 0) return S_OK;
        BYTE * data{};
        if (FAILED(hr = render->GetBuffer(count, &data))) return hr;
        const double at = now();
        float * f = reinterpret_cast<float *>(data);
        for (UINT32 i = 0; i < count; ++i, ++written)
        {
            const UINT64 phase = written % static_cast<UINT64>(outRate / 10);
            const bool   warm = written >= static_cast<UINT64>(outRate / 2);
            if (warm && (phase == 0)) sent.push_back(at + i * 1000.0 / outRate);
            float v = (warm && (phase < outRate / 4000)) ? 0.25f : 0.0f; // 0.25 ms at -12 dB
            if (hold) v = 0;
            if (tone) v = static_cast<float>(0.05 * std::min(1.0, written / outRate) * sin(6.283185307179586 * c_ToneHz * static_cast<double>(written % static_cast<UINT64>(outRate)) / outRate));
            for (UINT32 c = 0; c < out.Format->nChannels; ++c) *f++ = v;
        }
        return render->ReleaseBuffer(count, 0);
    };
    CHECK(fill());
    CHECK(in.Client->Start());
    CHECK(out.Client->Start());
    const double end = now() + seconds * 1000;
    HANDLE events[] = {out.Event, in.Event};
    while (now() < end)
    {
        const DWORD which = WaitForMultipleObjects(2, events, FALSE, 1000);
        if (which == WAIT_TIMEOUT) { printf("FAIL  Windows stopped asking for audio\n"); return 1; }
        if (WaitForSingleObject(in.Event, 0) == WAIT_OBJECT_0 || which == WAIT_OBJECT_0 + 1)
        {
            UINT32 packet = 0;
            while (SUCCEEDED(capture->GetNextPacketSize(&packet)) && (packet != 0))
            {
                BYTE * data{}; UINT32 count = 0; DWORD flags = 0;
                CHECK(capture->GetBuffer(&data, &count, &flags, nullptr, nullptr));
                const double  at = now();
                const float * f = reinterpret_cast<const float *>(data);
                if ((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) && !sent.empty()) ++gaps;
                if (tone)
                {
                    for (UINT32 i = 0; (i < count) && !(flags & AUDCLNT_BUFFERFLAGS_SILENT); ++i)
                    {
                        heard.push_back(f[i * in.Format->nChannels]); heardB.push_back(f[i * in.Format->nChannels + 1]);
                    }
                    CHECK(capture->ReleaseBuffer(count));
                    continue;
                }
                for (UINT32 i = 0; i < count; ++i)
                {
                    float v = 0;
                    for (UINT32 c = 0; c < in.Format->nChannels; ++c) v = std::max(v, fabsf(*f++));
                    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) v = 0;
                    peak = std::max(peak, static_cast<double>(v));
                    const double t = at + i * 1000.0 / inRate;
                    if ((v > 0.02f) && (t > quietUntil) && !sent.empty())
                    {
                        quietUntil = t + 50;
                        while ((matched < sent.size()) && (t - sent[matched] > 95)) { ++matched; ++misses; }
                        if ((matched < sent.size()) && (t > sent[matched])) results.push_back(t - sent[matched++]);
                    }
                }
                CHECK(capture->ReleaseBuffer(count));
            }
        }
        if (which == WAIT_OBJECT_0) CHECK(fill());
    }
    out.Client->Stop(); in.Client->Stop();
    if (tone)
    {
        // A steady tone follows from its own last two samples. A missing or repeated packet breaks that.
        const auto level = [](const std::vector<float> & a) { double sum = 0; for (float v : a) sum += static_cast<double>(v) * v; return sqrt(2 * sum / std::max<size_t>(a.size(), 1)); };
        const std::vector<float> & a = (level(heard) > level(heardB)) ? heard : heardB;
        const double k = 2 * cos(6.283185307179586 * c_ToneHz / inRate);
        const size_t start = static_cast<size_t>(inRate * 1.5), stop = a.size() - std::min(a.size(), static_cast<size_t>(inRate / 10));
        std::vector<double> error;
        for (size_t i = start; i < stop; ++i) error.push_back(fabs(a[i] - k * a[i - 1] + a[i - 2]));
        if (error.size() < inRate) { printf("FAIL  too little audio came back\n"); return 1; }
        std::vector<double> sorted = error; std::sort(sorted.begin(), sorted.end());
        const double usual = sorted[sorted.size() * 99 / 100], limit = std::max(usual * 6, 1e-5);
        size_t breaks = 0, last = 0;
        for (size_t i = 0; i < error.size(); ++i) if ((error[i] > limit) && (!breaks || (i - last > 96))) { ++breaks; last = i; if (breaks <= 6) printf("  break at %.3f s, size %.6f\n", i / inRate, error[i]); }
        printf("tone level %.4f, %.1f s checked, usual error %.7f, largest %.7f | breaks %zu | input gaps %u\n", level(a), error.size() / inRate, usual, sorted.back(), breaks, gaps);
        return 0;
    }
    printf("clicks sent %zu, heard %zu, missed %u | input gaps %u | loudest input %.3f\n", sent.size(), results.size(), misses, gaps, peak);
    if (hold) return 0;
    if (results.empty()) { printf("FAIL  no click came back; check the cable\n"); return 1; }
    std::sort(results.begin(), results.end());
    printf("round trip: lowest %.2f ms, middle %.2f ms, highest %.2f ms\n", results.front(), results[results.size() / 2], results.back());
    return 0;
}
