// mixer output through XAudio2
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <mmreg.h>
#include <xaudio2.h>
// local change (Jade Empire port): for DescribeDevice
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audiopolicy.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <future>
#include <optional>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "core/log.h"

namespace audio {

namespace {

// the console's stereo downmix in the DOLBY image: centre and back pair at -3 dB, no sub
constexpr float kCentreFold = 0.707f;
constexpr float kBackFold = 0.707f;
constexpr DWORD kFront = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER | SPEAKER_LOW_FREQUENCY;
constexpr DWORD kBack = SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
constexpr DWORD kSide = SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
// the speaker of each source channel, in the bins' order
constexpr DWORD kSourceSpeaker[kChannels] = {SPEAKER_FRONT_LEFT, SPEAKER_FRONT_RIGHT, SPEAKER_FRONT_CENTER,
                                             SPEAKER_LOW_FREQUENCY, SPEAKER_BACK_LEFT, SPEAKER_BACK_RIGHT};

std::atomic<bool> g_surround{false};
std::atomic<bool> g_mono{false};
std::atomic<uint32_t> g_mode{kOutputAuto};
std::atomic<bool> g_mode_changed{false};

// XAudio2 stops for good once its device goes (unplugged, an HDMI display changing mode)
struct DeviceWatch : IXAudio2EngineCallback {
    std::atomic<bool> lost{false};
    void STDMETHODCALLTYPE OnProcessingPassStart() override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT) override { lost = true; }
};
DeviceWatch g_device;

constexpr uint32_t kFrames = kRate / 100;  // 10 ms
constexpr uint32_t kRetryBlocks = 100;     // a second between tries to open a device

struct Output {
    IXAudio2* xa = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    IXAudio2SourceVoice* voice = nullptr;
};

// the master's speakers have a centre, a sub and a back or side pair
bool HasSurround(DWORD mask) {
    bool back = (mask & kBack) == kBack;
    bool side = (mask & kSide) == kSide;
    return (mask & kFront) == kFront && (back || side);
}

bool WantSurround(uint32_t mode, DWORD mask) {
    if (mode == kOutputAuto) return HasSurround(mask);
    return mode == kOutputSurround;
}

WAVEFORMATEXTENSIBLE MixFormat() {
    // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT: ksmedia.h needs ks.h, which breaks GUID_NULL
    static const GUID kFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = kChannels;
    wf.Format.nSamplesPerSec = kRate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = kChannels * sizeof(float);
    wf.Format.nAvgBytesPerSec = kRate * kChannels * sizeof(float);
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = kFront | kBack;
    wf.SubFormat = kFloat;
    return wf;
}

// output index of a speaker in a channel mask, outputs follow the mask's bit order
int OutputOf(DWORD mask, DWORD speaker) {
    if (!(mask & speaker)) return -1;
    DWORD below = mask & (speaker - 1);
    int index = 0;
    for (; below; below &= below - 1) index++;
    return index;
}

// every source channel on its own speaker, the back pair on the side pair when the master has no back pair
std::vector<float> SurroundMatrix(DWORD mask, uint32_t outputs) {
    std::vector<float> m(outputs * kChannels, 0.0f);
    bool no_back = (mask & kBack) != kBack;
    for (uint32_t s = 0; s < kChannels; s++) {
        DWORD speaker = kSourceSpeaker[s];
        if (no_back && speaker == SPEAKER_BACK_LEFT) speaker = SPEAKER_SIDE_LEFT;
        if (no_back && speaker == SPEAKER_BACK_RIGHT) speaker = SPEAKER_SIDE_RIGHT;
        int o = OutputOf(mask, speaker);
        if (o >= 0) m[o * kChannels + s] = 1.0f;
    }
    return m;
}

// L = FL + kCentreFold C + kBackFold BL and R = FR + kCentreFold C + kBackFold BR without the sub, on the first two
// outputs. Mono, or a mono master, hears the average of the two, as the console's mono downmix.
std::vector<float> FoldToStereo(uint32_t outputs, bool mono) {
    static const float kLeft[kChannels] = {1, 0, kCentreFold, 0, kBackFold, 0};
    static const float kRight[kChannels] = {0, 1, kCentreFold, 0, 0, kBackFold};
    std::vector<float> m(outputs * kChannels, 0.0f);
    bool average = mono || outputs == 1;
    for (uint32_t s = 0; s < kChannels; s++) {
        float left = kLeft[s];
        float right = kRight[s];
        if (average) {
            left = (kLeft[s] + kRight[s]) * 0.5f;
            right = left;
        }
        m[s] = left;
        if (outputs > 1) m[kChannels + s] = right;
    }
    return m;
}

uint32_t MasterOutputs(IXAudio2MasteringVoice* master) {
    XAUDIO2_VOICE_DETAILS details{};
    master->GetVoiceDetails(&details);
    return details.InputChannels;
}

DWORD MasterMask(IXAudio2MasteringVoice* master, uint32_t outputs) {
    DWORD mask = 0;
    master->GetChannelMask(&mask);
    // a stereo device that names no speakers is the front pair
    if (!mask && outputs == 2) mask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    return mask;
}

const char* OutputName() {
    if (g_mono) return "mono";
    return g_surround ? "5.1" : "stereo";
}

void ApplyMatrix(Output& out) {
    uint32_t outputs = MasterOutputs(out.master);
    DWORD mask = MasterMask(out.master, outputs);
    uint32_t mode = g_mode;
    g_surround = WantSurround(mode, mask);
    g_mono = mode == kOutputMono;
    // a 5.1 mix on a device without 5.1 speakers is folded to stereo
    bool own_speakers = g_surround && HasSurround(mask);
    std::vector<float> m = own_speakers ? SurroundMatrix(mask, outputs) : FoldToStereo(outputs, g_mono);
    out.voice->SetOutputMatrix(out.master, kChannels, outputs, m.data());
    LOGR("audio: %s output, %u device channels", OutputName(), outputs);
}

void Close(Output& out) {
    if (out.voice) out.voice->DestroyVoice();
    if (out.master) out.master->DestroyVoice();
    if (out.xa) out.xa->Release();
    out = Output{};
}

// local change (Jade Empire port): the log names the device Windows plays this program on, with its volume and
// mute state and this program's own in the volume mixer, so a "no sound" report can be told from a muted or
// unexpected device. Nothing here changes what plays.
void DescribeDevice() {
    // PKEY_Device_FriendlyName: functiondiscoverykeys_devpkey.h defines rather than declares it
    static const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
    IMMDeviceEnumerator* devices = nullptr;
    IMMDevice* device = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&devices));
    if (SUCCEEDED(hr)) hr = devices->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr)) {
        LOGR("audio: no default playback device (0x%08lX)", static_cast<unsigned long>(hr));
        if (devices) devices->Release();
        return;
    }
    char name[256] = "unnamed";
    IPropertyStore* props = nullptr;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
            WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, name, sizeof(name), nullptr, nullptr);
        PropVariantClear(&v);
        props->Release();
    }
    float level = -1;
    BOOL muted = FALSE;
    IAudioEndpointVolume* volume = nullptr;
    if (SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&volume)))) {
        volume->GetMasterVolumeLevelScalar(&level);
        volume->GetMute(&muted);
        volume->Release();
    }
    LOGR("audio: default playback device \"%s\", volume %d%%%s", name, int(level * 100 + 0.5f), muted ? ", MUTED" : "");
    // this program's entry in the Windows volume mixer
    IAudioSessionManager* sessions = nullptr;
    ISimpleAudioVolume* own = nullptr;
    if (SUCCEEDED(device->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&sessions))) &&
        SUCCEEDED(sessions->GetSimpleAudioVolume(nullptr, FALSE, &own))) {
        float own_level = -1;
        BOOL own_muted = FALSE;
        own->GetMasterVolume(&own_level);
        own->GetMute(&own_muted);
        LOGR("audio: this program in the volume mixer, volume %d%%%s", int(own_level * 100 + 0.5f), own_muted ? ", MUTED" : "");
        own->Release();
    }
    if (sessions) sessions->Release();
    device->Release();
    devices->Release();
}

std::optional<Output> Open() {
    g_device.lost = false;
    Output out;
    WAVEFORMATEXTENSIBLE wf = MixFormat();
    // local change (Jade Empire port): the step that failed and its code go to the log
    const char* step = "XAudio2Create";
    HRESULT hr = XAudio2Create(&out.xa, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (SUCCEEDED(hr)) step = "RegisterForCallbacks", hr = out.xa->RegisterForCallbacks(&g_device);
    if (SUCCEEDED(hr)) step = "CreateMasteringVoice", hr = out.xa->CreateMasteringVoice(&out.master);
    if (SUCCEEDED(hr)) step = "CreateSourceVoice", hr = out.xa->CreateSourceVoice(&out.voice, &wf.Format);
    if (FAILED(hr)) {
        static HRESULT last = S_OK;  // once a second while there is no device: only a new code is logged
        if (hr != last) LOGR("audio: %s failed (0x%08lX)", step, static_cast<unsigned long>(hr));
        last = hr;
        Close(out);
        return std::nullopt;
    }
    DescribeDevice();
    ApplyMatrix(out);
    return out;
}

// with no device the mix still runs at its rate, so the title's sounds play out and end
void RenderUnheard(const std::function<void(float*, uint32_t)>& render) {
    std::vector<float> buf(kFrames * kChannels);
    auto start = std::chrono::steady_clock::now();
    for (uint32_t done = 0; done < kRetryBlocks;) {
        auto due = std::chrono::steady_clock::now() - start;
        for (; done < kRetryBlocks && done * std::chrono::milliseconds(10) < due; done++) render(buf.data(), kFrames);
        Sleep(2);
    }
}

void Pump(Output& out, const std::function<void(float*, uint32_t)>& render) {
    out.voice->Start();
    constexpr uint32_t kMinQueued = 3;
    constexpr uint32_t kMaxQueued = 10;
    // one slot more than can be queued, so the one rendered is never one XAudio2 still reads
    constexpr uint32_t kSlots = kMaxQueued + 1;
    std::vector<float> bufs(kSlots * kFrames * kChannels);
    uint32_t depth = kMinQueued;
    for (uint32_t n = 0;;) {
        if (g_device.lost) return;
        if (g_mode_changed.exchange(false)) ApplyMatrix(out);
        XAUDIO2_VOICE_STATE st;
        out.voice->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        // a starved voice crackles: queue one buffer more each time, up to kMaxQueued
        if (n && !st.BuffersQueued && depth < kMaxQueued) {
            depth++;
            LOGI("audio: output starved, queueing %u ms", depth * 10);
        }
        if (st.BuffersQueued >= depth) {
            Sleep(2);
            continue;
        }
        float* b = &bufs[(n % kSlots) * kFrames * kChannels];
        render(b, kFrames);
        // local change (Jade Empire port): the log says when the game's mix first carries sound, and after 30 s
        // how loud it has been and whether the device takes it, to tell a silent game from a silent PC
        static float peak = 0;
        static bool heard = false;
        for (uint32_t i = 0; i < kFrames * kChannels; i++) peak = std::max(peak, std::abs(b[i]));
        if (!heard && peak > 0.001f) {
            heard = true;
            LOGR("audio: the game's first sound reached the output");
        }
        if (n == 3000) {
            XAUDIO2_VOICE_STATE played;
            out.voice->GetState(&played, 0);
            LOGR("audio: after 30 s the loudest sample was %.3f of full scale, the device has played %.1f s", peak,
                 double(played.SamplesPlayed) / kRate);
        }
        XAUDIO2_BUFFER xb{};
        xb.AudioBytes = kFrames * kChannels * sizeof(float);
        xb.pAudioData = reinterpret_cast<const BYTE*>(b);
        out.voice->SubmitSourceBuffer(&xb);
        n++;  // only a submitted buffer takes a slot, XAudio2 still reads the queued ones
    }
}

}  // namespace

bool IsSurround() { return g_surround; }

bool IsMono() { return g_mono; }

void SetOutputMode(uint32_t mode) {
    if (g_mode.exchange(mode) != mode) g_mode_changed = true;
}

void StartOutput(std::function<void(float*, uint32_t)> render) {
    std::promise<void> opened;
    std::future<void> known = opened.get_future();
    std::thread([render, opened = std::move(opened)]() mutable {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::optional<Output> out = Open();
        opened.set_value();
        if (!out) LOGE("audio: XAudio2 unavailable, no sound");
        for (;;) {
            if (out) {
                Pump(*out, render);
                Close(*out);
                LOGR("audio: output device lost, reopening");
            } else {
                RenderUnheard(render);
            }
            out = Open();
        }
    }).detach();
    known.wait();
}

}  // namespace audio
