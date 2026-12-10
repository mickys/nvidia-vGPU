#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <string>

using Microsoft::WRL::ComPtr;
static constexpr unsigned rate = 48000, tone_frames = rate * 2;
static constexpr double phase_step = 6.283185307179586 * 440.0 / rate;

static bool failed(const char *step, HRESULT hr)
{
    if (SUCCEEDED(hr)) return false;
    printf("%s hr=0x%08lx\n", step, (unsigned long)hr);
    return true;
}

static std::string utf8(const WCHAR *text)
{
    if (!text) return "(unavailable)";
    int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (!size) return "(invalid name)";
    std::string value(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, value.data(), size, nullptr, nullptr);
    value.pop_back();
    return value;
}

static void describe(IMMDevice *endpoint, const char *role)
{
    DWORD state = 0;
    LPWSTR id = nullptr;
    ComPtr<IPropertyStore> props;
    PROPVARIANT name{};
    endpoint->GetState(&state);
    endpoint->GetId(&id);
    if (SUCCEEDED(endpoint->OpenPropertyStore(STGM_READ, &props)))
        props->GetValue(PKEY_Device_FriendlyName, &name);
    printf("%s name=%s state=0x%lx id=%s\n", role,
           utf8(name.vt == VT_LPWSTR ? name.pwszVal : nullptr).c_str(), state, utf8(id).c_str());
    PropVariantClear(&name);
    CoTaskMemFree(id);
    ComPtr<IAudioClient> client;
    WAVEFORMATEX *mix = nullptr;
    HRESULT hr = endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void **>(client.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = client->GetMixFormat(&mix);
    if (FAILED(hr)) printf("  mix unavailable hr=0x%08lx\n", (unsigned long)hr);
    else {
        printf("  mix tag=0x%x channels=%u rate=%lu bits=%u align=%u", mix->wFormatTag,
               mix->nChannels, mix->nSamplesPerSec, mix->wBitsPerSample, mix->nBlockAlign);
        if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22) {
            auto *ext = reinterpret_cast<WAVEFORMATEXTENSIBLE *>(mix);
            printf(" subtype=%lu valid_bits=%u mask=0x%lx", ext->SubFormat.Data1,
                   ext->Samples.wValidBitsPerSample, ext->dwChannelMask);
        }
        puts("");
    }
    CoTaskMemFree(mix);
}

static bool enumerate(IMMDeviceEnumerator *e, EDataFlow flow)
{
    ComPtr<IMMDeviceCollection> devices;
    UINT count;
    if (failed("EnumAudioEndpoints", e->EnumAudioEndpoints(flow, DEVICE_STATEMASK_ALL, &devices)) ||
        failed("GetCount", devices->GetCount(&count))) return false;
    const char *kind = flow == eRender ? "render" : "capture";
    printf("%s count=%u\n", kind, count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> endpoint;
        if (failed("Item", devices->Item(i, &endpoint))) return false;
        describe(endpoint.Get(), kind);
    }
    return true;
}

static bool open_client(IMMDevice *endpoint, DWORD flags, ComPtr<IAudioClient> &client)
{
    WAVEFORMATEX fmt = {WAVE_FORMAT_PCM, 2, rate, rate*4, 4, 16, 0};
    return !failed("Activate", endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
               reinterpret_cast<void **>(client.GetAddressOf()))) &&
           !failed("Initialize", client->Initialize(AUDCLNT_SHAREMODE_SHARED,
               flags | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
               1000000, 0, &fmt, nullptr));
}

struct Measurement {
    unsigned samples = 0, crossings = 0, first = 0, last = 0;
    double peak = 0, energy = 0, previous = 0, re = 0, im = 0;
    void add(double x) {
        peak = fmax(peak, fabs(x));
        energy += x*x;
        re += x*cos(phase_step*samples);
        im += x*sin(phase_step*samples);
        if (x > 0 && previous <= 0) {
            if (!crossings) first = samples;
            last = samples;
            ++crossings;
        }
        previous = x;
        ++samples;
    }
};

static bool loopback(IMMDevice *ep)
{
    ComPtr<IAudioClient> play, record;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioCaptureClient> capture;
    UINT32 capacity;
    if (!open_client(ep, 0, play) || !open_client(ep, AUDCLNT_STREAMFLAGS_LOOPBACK, record) ||
        failed("RenderService", play->GetService(IID_PPV_ARGS(&render))) ||
        failed("CaptureService", record->GetService(IID_PPV_ARGS(&capture))) ||
        failed("GetBufferSize", play->GetBufferSize(&capacity))) return false;
    unsigned submitted = 0;
    auto fill = [&](unsigned count) {
        BYTE *buf;
        if (failed("RenderBuffer", render->GetBuffer(count, &buf))) return false;
        auto *pcm = reinterpret_cast<short *>(buf);
        for (unsigned i = 0; i < count; ++i) {
            short v = static_cast<short>(4096 * sin((submitted+i)*phase_step));
            pcm[2*i] = pcm[2*i+1] = v;
        }
        submitted += count;
        return !failed("RenderRelease", render->ReleaseBuffer(count, 0));
    };
    if (!fill(capacity < tone_frames ? capacity : tone_frames) ||
        failed("StartLoopback", record->Start()) || failed("StartRender", play->Start())) return false;
    Measurement m;
    ULONGLONG drained = 0;
    for (;;) {
        UINT32 padded;
        if (failed("GetCurrentPadding", play->GetCurrentPadding(&padded)) || padded > capacity) return false;
        UINT32 count = capacity - padded;
        if (count > tone_frames - submitted) count = tone_frames - submitted;
        if (count && !fill(count)) return false;
        if (submitted == tone_frames && !padded && !count && !drained) drained = GetTickCount64();
        UINT32 frames;
        while (true) {
            if (failed("GetNextPacketSize", capture->GetNextPacketSize(&frames))) return false;
            if (!frames) break;
            BYTE *buf;
            DWORD flags;
            if (failed("CaptureBuffer", capture->GetBuffer(&buf, &frames, &flags, nullptr, nullptr))) return false;
            const auto *pcm = reinterpret_cast<const short *>(buf);
            for (UINT32 i = 0; i < frames; ++i)
                m.add(flags & AUDCLNT_BUFFERFLAGS_SILENT ? 0 : pcm[2*i] / 32768.0);
            if (failed("CaptureRelease", capture->ReleaseBuffer(frames))) return false;
        }
        if (drained && GetTickCount64()-drained >= 100) break;
        Sleep(3);
    }
    play->Stop();
    record->Stop();
    double hz = m.last > m.first ? (m.crossings-1.0)*rate/(m.last-m.first) : 0;
    double rms = m.samples ? sqrt(m.energy/m.samples) : 0;
    double coherence = m.energy ? 2*(m.re*m.re+m.im*m.im)/(m.samples*m.energy) : 0;
    printf("played=%u captured=%u peak=%.6f rms=%.6f frequency_hz=%.2f tone_fraction=%.3f\n",
           submitted, m.samples, m.peak, rms, hz, coherence);
    return m.crossings >= 790 && rms > 0.0001 && fabs(hz-440) <= 5 && coherence > 0.6;
}

static DWORD WINAPI run(void *)
{
    if (failed("CoInitializeEx", CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
    ComPtr<IMMDeviceEnumerator> e;
    if (failed("CreateEnumerator", CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
        CLSCTX_ALL, IID_PPV_ARGS(&e))) || !enumerate(e.Get(), eRender) || !enumerate(e.Get(), eCapture)) return 1;
    ComPtr<IMMDevice> ep;
    HRESULT hr = e->GetDefaultAudioEndpoint(eRender, eConsole, &ep);
    if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) return 2;
    if (failed("GetDefaultAudioEndpoint", hr)) return 1;
    describe(ep.Get(), "default render/console");
    return loopback(ep.Get()) ? 0 : 1;
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    HANDLE worker = CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
    DWORD code = 1;
    if (worker && WaitForSingleObject(worker, 19500) == WAIT_OBJECT_0)
        GetExitCodeThread(worker, &code);
    else {
        puts("watchdog expired or worker unavailable\nRESULT audio FAIL");
        TerminateProcess(GetCurrentProcess(), 1);
    }
    CloseHandle(worker);
    puts(code == 0 ? "RESULT audio PASS" : code == 2 ? "RESULT audio NO-ENDPOINT" : "RESULT audio FAIL");
    return code;
}
