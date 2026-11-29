#ifndef FOREVERTAS_APP_IMPROVEMENT_SOUND_H
#define FOREVERTAS_APP_IMPROVEMENT_SOUND_H

#include <QString>

#include <cstdint>
#include <vector>

struct SDL_AudioStream;

namespace forevertas::app {

// When the improvement sound plays: "off", "first" (a restart's first
// improvement) or "every" (each improvement).
class ImprovementSoundRule {
public:
    // A live best of this restart with this many improvements so far:
    // whether it calls for the sound.
    bool Observe(const QString &mode, std::uint64_t restart, std::uint64_t improvements);
    // A new search: no restart seen yet.
    void Reset();

private:
    bool seen_ = false;
    std::uint64_t restart_ = 0u;
    std::uint64_t improvements_ = 0u;
};

// A short two-note chime, made here and played through SDL's audio (no
// sound file). The device opens on the first play and stays open.
class ImprovementSound {
public:
    ImprovementSound() = default;
    ~ImprovementSound();
    ImprovementSound(const ImprovementSound &) = delete;
    ImprovementSound &operator=(const ImprovementSound &) = delete;

    // Starts the chime; false (with the reason in the log) when there is no
    // sound device.
    bool Play();
    static constexpr int kSampleRate = 48000;
    // The chime as mono float samples at kSampleRate.
    static std::vector<float> Chime();

private:
    bool open();
    bool initialized_ = false;
    bool failed_ = false;
    SDL_AudioStream *stream_ = nullptr;
};

}  // namespace forevertas::app

#endif
