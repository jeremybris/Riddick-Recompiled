// mixer output through SDL audio: the Linux counterpart of xaudio2.cpp, with the same folds, pacing and log lines
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "core/log.h"

namespace audio {

namespace {

// the console's stereo downmix in the DOLBY image: centre and back pair at -3 dB, no sub
constexpr float kCentreFold = 0.707f;
constexpr float kBackFold = 0.707f;
// speakers as bits in WAVE_FORMAT_EXTENSIBLE's order, which SDL's channel layouts follow too
constexpr uint32_t kFrontLeft = 0x1;
constexpr uint32_t kFrontRight = 0x2;
constexpr uint32_t kFrontCentre = 0x4;
constexpr uint32_t kSub = 0x8;
constexpr uint32_t kBackLeft = 0x10;
constexpr uint32_t kBackRight = 0x20;
constexpr uint32_t kBackCentre = 0x100;
constexpr uint32_t kSideLeft = 0x200;
constexpr uint32_t kSideRight = 0x400;
constexpr uint32_t kFront = kFrontLeft | kFrontRight | kFrontCentre | kSub;
constexpr uint32_t kBack = kBackLeft | kBackRight;
constexpr uint32_t kSide = kSideLeft | kSideRight;
// the speaker of each source channel, in the bins' order
constexpr uint32_t kSourceSpeaker[kChannels] = {kFrontLeft, kFrontRight, kFrontCentre, kSub, kBackLeft, kBackRight};
// SDL's layout for each channel count: mono, stereo, 2.1, quad, 4.1, 5.1, 6.1 (back centre and a side pair), 7.1
constexpr uint32_t kMaxOutputs = 8;
constexpr uint32_t kLayout[kMaxOutputs + 1] = {
    0,
    kFrontCentre,
    kFrontLeft | kFrontRight,
    kFrontLeft | kFrontRight | kSub,
    kFrontLeft | kFrontRight | kBack,
    kFrontLeft | kFrontRight | kSub | kBack,
    kFront | kBack,
    kFront | kBackCentre | kSide,
    kFront | kBack | kSide,
};

std::atomic<bool> g_surround{false};
std::atomic<bool> g_mono{false};
std::atomic<uint32_t> g_mode{kOutputAuto};
std::atomic<bool> g_mode_changed{false};

constexpr uint32_t kFrames = kRate / 100;  // 10 ms
constexpr uint32_t kRetryBlocks = 100;     // a second between tries to open a device

struct Output {
    SDL_AudioStream* stream = nullptr;
    uint32_t outputs = 0;        // channels of the stream, the device's own count
    uint32_t device_frames = 0;  // what the device takes at a time, in frames at kRate
    std::string name;            // the default device this was opened on
    std::vector<float> matrix;   // outputs rows of kChannels
};

// the device's speakers have a centre, a sub and a back or side pair
bool HasSurround(uint32_t mask) {
    bool back = (mask & kBack) == kBack;
    bool side = (mask & kSide) == kSide;
    return (mask & kFront) == kFront && (back || side);
}

bool WantSurround(uint32_t mode, uint32_t mask) {
    if (mode == kOutputAuto) return HasSurround(mask);
    return mode == kOutputSurround;
}

// output index of a speaker in a channel mask, outputs follow the mask's bit order
int OutputOf(uint32_t mask, uint32_t speaker) {
    if (!(mask & speaker)) return -1;
    uint32_t below = mask & (speaker - 1);
    int index = 0;
    for (; below; below &= below - 1) index++;
    return index;
}

// every source channel on its own speaker, the back pair on the side pair when the device has no back pair
std::vector<float> SurroundMatrix(uint32_t mask, uint32_t outputs) {
    std::vector<float> m(outputs * kChannels, 0.0f);
    bool no_back = (mask & kBack) != kBack;
    for (uint32_t s = 0; s < kChannels; s++) {
        uint32_t speaker = kSourceSpeaker[s];
        if (no_back && speaker == kBackLeft) speaker = kSideLeft;
        if (no_back && speaker == kBackRight) speaker = kSideRight;
        int o = OutputOf(mask, speaker);
        if (o >= 0) m[uint32_t(o) * kChannels + s] = 1.0f;
    }
    return m;
}

// L = FL + kCentreFold C + kBackFold BL and R = FR + kCentreFold C + kBackFold BR without the sub, on the first two
// outputs. Mono, or a mono device, hears the average of the two, as the console's mono downmix.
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

const char* OutputName() {
    if (g_mono) return "mono";
    return g_surround ? "5.1" : "stereo";
}

void ApplyMatrix(Output& out) {
    uint32_t mask = kLayout[out.outputs];
    uint32_t mode = g_mode;
    g_surround = WantSurround(mode, mask);
    g_mono = mode == kOutputMono;
    // a 5.1 mix on a device without 5.1 speakers is folded to stereo
    bool own_speakers = g_surround && HasSurround(mask);
    out.matrix = own_speakers ? SurroundMatrix(mask, out.outputs) : FoldToStereo(out.outputs, g_mono);
    LOGR("audio: %s output, %u device channels", OutputName(), out.outputs);
}

void Close(Output& out) {
    if (out.stream) SDL_DestroyAudioStream(out.stream);  // closes its device too
    out = Output{};
}

// the default playback device's name: SDL moves the stream to a new default device by itself, the name tells
std::string DefaultDevice() {
    const char* name = SDL_GetAudioDeviceName(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
    return name ? name : "";
}

// once a second while there is no device: only a new failure is logged
void LogFailure(const char* step) {
    static std::string last;
    std::string now = std::string(step) + " failed (" + SDL_GetError() + ")";
    if (now != last) LOGR("audio: %s", now.c_str());
    last = now;
}

std::optional<Output> Open() {
    // XAudio2's processing pass is 10 ms: the device is asked for the same, unless the user set the hint
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "480");
    static bool started = false;
    if (!started && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        LogFailure("SDL_InitSubSystem");
        return std::nullopt;
    }
    started = true;
    // the device's own format, read while it is closed: once open it reports the format it was opened with
    SDL_AudioSpec device{};
    if (!SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &device, nullptr)) {
        LogFailure("SDL_GetAudioDeviceFormat");
        return std::nullopt;
    }
    Output out;
    out.name = DefaultDevice();
    out.outputs = std::clamp(uint32_t(std::max(device.channels, 1)), 1u, kMaxOutputs);
    // the stream carries the device's channels in SDL's order, so the folds are this file's, not SDL's or the
    // sound server's
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = int(out.outputs);
    spec.freq = int(kRate);
    out.stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!out.stream) {
        LogFailure("SDL_OpenAudioDeviceStream");
        return std::nullopt;
    }
    SDL_AudioSpec opened{};
    int frames = 0;
    SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(out.stream), &opened, &frames);
    out.device_frames = opened.freq > 0 ? uint32_t(int64_t(frames) * kRate / opened.freq) : kFrames;
    // Linux has no volume of this program's to read as Windows' mixer has: the output is at full volume, not muted
    LOGR("audio: default playback device \"%s\" (%s), %d channels at %d Hz, %d frames at a time, volume 100%%",
         out.name.empty() ? "unnamed" : out.name.c_str(), SDL_GetCurrentAudioDriver(), device.channels, opened.freq, frames);
    ApplyMatrix(out);
    return out;
}

void SleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// with no device the mix still runs at its rate, so the title's sounds play out and end
void RenderUnheard(const std::function<void(float*, uint32_t)>& render) {
    std::vector<float> buf(kFrames * kChannels);
    auto start = std::chrono::steady_clock::now();
    for (uint32_t done = 0; done < kRetryBlocks;) {
        auto due = std::chrono::steady_clock::now() - start;
        for (; done < kRetryBlocks && done * std::chrono::milliseconds(10) < due; done++) render(buf.data(), kFrames);
        SleepMs(2);
    }
}

// returns when the default device became another one, or the stream stopped taking data
void Pump(Output& out, const std::function<void(float*, uint32_t)>& render) {
    SDL_ResumeAudioStreamDevice(out.stream);
    constexpr uint32_t kMinQueued = 3;
    constexpr uint32_t kMaxQueued = 10;
    constexpr uint32_t kWatchBlocks = 100;  // a second between looks at the default device
    std::vector<float> mix(kFrames * kChannels);
    std::vector<float> dev(kFrames * out.outputs);
    const int block_bytes = int(dev.size() * sizeof(float));
    // XAudio2 takes 10 ms at a time and three buffers queued carry it; a device taking more at a time needs that
    // much queued, and two buffers over
    uint32_t depth = std::clamp((out.device_frames + kFrames - 1) / kFrames + 2, kMinQueued, kMaxQueued);
    if (depth > kMinQueued) LOGI("audio: the device takes %u frames at a time, queueing %u ms", out.device_frames, depth * 10);
    for (uint32_t n = 0;;) {
        if (g_mode_changed.exchange(false)) ApplyMatrix(out);
        int queued = SDL_GetAudioStreamQueued(out.stream);
        if (queued < 0) return;
        uint32_t blocks = uint32_t(queued) / uint32_t(block_bytes);
        // a starved stream crackles: queue one buffer more each time, up to kMaxQueued
        if (n && !queued && depth < kMaxQueued) {
            depth++;
            LOGI("audio: output starved, queueing %u ms", depth * 10);
        }
        if (blocks >= depth) {
            SleepMs(2);
            continue;
        }
        render(mix.data(), kFrames);
        // local change (Jade Empire port): the log says when the game's mix first carries sound, and after 30 s
        // how loud it has been and whether the device takes it, to tell a silent game from a silent PC
        static float peak = 0;
        static bool heard = false;
        for (uint32_t i = 0; i < kFrames * kChannels; i++) peak = std::max(peak, std::abs(mix[i]));
        if (!heard && peak > 0.001f) {
            heard = true;
            LOGR("audio: the game's first sound reached the output");
        }
        if (n == 3000) {
            LOGR("audio: after 30 s the loudest sample was %.3f of full scale, the device has played %.1f s", peak,
                 (double(n) * kFrames - double(queued) / block_bytes * kFrames) / kRate);
        }
        // the source channels onto the device's, as XAudio2's output matrix
        const float* m = out.matrix.data();
        for (uint32_t i = 0; i < kFrames; i++) {
            const float* in = &mix[i * kChannels];
            float* o = &dev[i * out.outputs];
            for (uint32_t c = 0; c < out.outputs; c++) {
                float v = 0;
                for (uint32_t s = 0; s < kChannels; s++) v += m[c * kChannels + s] * in[s];
                o[c] = v;
            }
        }
        if (!SDL_PutAudioStreamData(out.stream, dev.data(), block_bytes)) return;
        n++;
        // SDL moved the stream to a new default device with the old channel count: reopen for its own speakers
        if (n % kWatchBlocks == 0 && DefaultDevice() != out.name) return;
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
        std::optional<Output> out = Open();
        opened.set_value();
        if (!out) LOGE("audio: no SDL playback device, no sound");
        for (;;) {
            if (out) {
                Pump(*out, render);
                Close(*out);
                LOGR("audio: output device changed, reopening");
            } else {
                RenderUnheard(render);
            }
            out = Open();
        }
    }).detach();
    known.wait();
}

}  // namespace audio
