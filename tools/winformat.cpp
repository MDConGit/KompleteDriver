// Licensed under the MIT License
// Shows or sets the format Windows uses for each of the KA6's inputs and outputs, like the Sound settings do.
// winformat            show
// winformat <rate>     24-bit at that rate, only where the driver accepts it
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <cstdio>
#include <cstdlib>

// Not documented by Microsoft. Only the first calls are declared, in their order.
MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8") IPolicyConfig : public IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX *, WAVEFORMATEX *) = 0;
};
static const CLSID c_policy = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

static WAVEFORMATEXTENSIBLE Make(DWORD rate, const WAVEFORMATEX * old, bool mix)
{
    WAVEFORMATEXTENSIBLE f{}; f.Format = {WAVE_FORMAT_EXTENSIBLE, old->nChannels, rate, rate * old->nChannels * 4, (WORD)(old->nChannels * 4), 32, 22};
    f.Samples.wValidBitsPerSample = mix ? 32 : 24; f.SubFormat = mix ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
    f.dwChannelMask = old->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? ((const WAVEFORMATEXTENSIBLE *)old)->dwChannelMask : KSAUDIO_SPEAKER_STEREO;
    return f;
}
static void Print(const char * what, const WAVEFORMATEX * f) { printf("   %s %lu Hz, %u channels, %u bits in %u", what, f->nSamplesPerSec, f->nChannels, f->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? ((const WAVEFORMATEXTENSIBLE *)f)->Samples.wValidBitsPerSample : f->wBitsPerSample, f->wBitsPerSample); }

int main(int argc, char ** argv)
{
    const DWORD rate = argc > 1 ? atoi(argv[1]) : 0; int bad = 0;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); IMMDeviceEnumerator * e; IPolicyConfig * p; HRESULT hr;
    if (FAILED(hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e))) || FAILED(hr = CoCreateInstance(c_policy, nullptr, CLSCTX_ALL, __uuidof(IPolicyConfig), (void **)&p))) { printf("FAIL  0x%08lx\n", hr); return 1; }
    for (int flow = 0; flow < 2; ++flow)
    {
        IMMDeviceCollection * c; UINT n = 0; e->EnumAudioEndpoints(flow ? eCapture : eRender, DEVICE_STATE_ACTIVE, &c); c->GetCount(&n);
        for (UINT i = 0; i < n; ++i)
        {
            IMMDevice * d; IPropertyStore * s; PROPVARIANT v; PropVariantInit(&v); LPWSTR id; WAVEFORMATEX * old = nullptr, * now = nullptr;
            c->Item(i, &d); d->OpenPropertyStore(STGM_READ, &s); s->GetValue(PKEY_Device_FriendlyName, &v); d->GetId(&id);
            if (v.vt != VT_LPWSTR || !wcsstr(v.pwszVal, L"Komplete Audio 6")) continue;
            printf("%ls\n", v.pwszVal);
            if (FAILED(hr = p->GetDeviceFormat(id, 0, &old))) { printf("FAIL  read 0x%08lx\n", hr); ++bad; continue; }
            Print("was", old); printf("\n"); if (!rate) continue;
            WAVEFORMATEXTENSIBLE f = Make(rate, old, false), m = Make(rate, old, true); IAudioClient * a;
            if (FAILED(hr = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&a)) || (hr = a->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &f.Format, nullptr)) != S_OK) { printf("FAIL  the driver does not accept it, left alone (0x%08lx)\n", hr); ++bad; continue; }
            a->Release(); hr = p->SetDeviceFormat(id, &f.Format, &m.Format); p->GetDeviceFormat(id, 0, &now);
            if (now) Print("now", now); printf("  %s\n", SUCCEEDED(hr) && now && now->nSamplesPerSec == rate ? "PASS" : (++bad, "FAIL"));
        }
    }
    return bad;
}
