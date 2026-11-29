#include "app/improvement_sound.h"

#include "diagnostics/diagnostics_log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace forevertas::app {

bool ImprovementSoundRule::Observe(const QString &mode, std::uint64_t restart,
                                   std::uint64_t improvements) {
    const bool newRestart = !seen_ || restart != restart_;
    const std::uint64_t before = newRestart ? 0u : improvements_;
    seen_ = true;
    restart_ = restart;
    improvements_ = improvements;
    if (improvements <= before) return false;
    if (mode == QLatin1String("every")) return true;
    return mode == QLatin1String("first") && before == 0u;
}

void ImprovementSoundRule::Reset() {
    seen_ = false;
    restart_ = 0u;
    improvements_ = 0u;
}

ImprovementSound::~ImprovementSound() {
    if (stream_ != nullptr) SDL_DestroyAudioStream(stream_);
    if (initialized_) SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

std::vector<float> ImprovementSound::Chime() {
    // Two notes (A5, then E6 over it), each a soft attack and an
    // exponential fade, 0.45 s in all.
    constexpr double pi = 3.14159265358979323846;
    const int length = kSampleRate * 45 / 100;
    std::vector<float> samples(static_cast<std::size_t>(length));
    const auto note = [](double t, double start, double frequency) {
        if (t < start) return 0.0;
        const double local = t - start;
        const double attack = std::min(1.0, local / 0.006);
        return attack * std::exp(-local * 9.0) * std::sin(2.0 * pi * frequency * local);
    };
    for (int index = 0; index < length; ++index) {
        const double t = static_cast<double>(index) / kSampleRate;
        const double value = 0.30 * note(t, 0.0, 880.0) + 0.26 * note(t, 0.09, 1318.5);
        // fade the last 20 ms to silence
        const double tail = std::min(1.0, (static_cast<double>(length - index) / kSampleRate) / 0.02);
        samples[static_cast<std::size_t>(index)] = static_cast<float>(value * tail);
    }
    return samples;
}

bool ImprovementSound::open() {
    if (stream_ != nullptr) return true;
    if (failed_) return false;
    if (!initialized_) {
        initialized_ = SDL_InitSubSystem(SDL_INIT_AUDIO);
        if (!initialized_) {
            failed_ = true;
            diagnostics::Log("improvement sound: no audio: %s", SDL_GetError());
            return false;
        }
    }
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, kSampleRate};
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (stream_ == nullptr) {
        failed_ = true;
        diagnostics::Log("improvement sound: no playback device: %s", SDL_GetError());
        return false;
    }
    const char *const driver = SDL_GetCurrentAudioDriver();
    diagnostics::Log("improvement sound: playing through %s", driver != nullptr ? driver : "?");
    return SDL_ResumeAudioStreamDevice(stream_);
}

bool ImprovementSound::Play() {
    if (!open()) return false;
    static const std::vector<float> chime = Chime();
    // a chime still playing is cut short: the new one starts now
    SDL_ClearAudioStream(stream_);
    return SDL_PutAudioStreamData(stream_, chime.data(),
                                  static_cast<int>(chime.size() * sizeof(float)));
}

}  // namespace forevertas::app
