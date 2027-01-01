#pragma once

#include <QByteArray>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <utility>

namespace forevertas::app {
// 16-kHz mono S16LE, 10-ms analysis frames. While silent this bounded gate
// keeps only a short in-memory pre-roll; it does not call the recognizer.
class VoiceActivityGate {
public:
    enum class Edge { Start, Frame, End };
    void reset() { pending_.clear(); pre_.clear(); active_ = false; onset_ = quiet_ = 0; noise_ = .002; floorEstablished_ = false; missed_ = 0; }
    // Input was lost. What comes next may be the end of a sentence whose start is missing, so nothing opens until
    // a pause has been heard. The learnt room noise stays: it tells a pause from speech.
    void missedInput() { pending_.clear(); pre_.clear(); active_ = false; onset_ = quiet_ = 0; missed_ = kMissedFrames; }
    void setPauseMs(int ms) { pause_ = std::clamp(ms, 400, 2000) / 10; }
    static double rms(const QByteArray &pcm) {
        const auto n = pcm.size() / 2;
        if (!n) return 0.;
        double power = 0, mean = 0;
        for (qsizetype i = 0; i < n; ++i) {
            const double x = qFromLittleEndian<qint16>(pcm.constData() + 2*i) / 32768.;
            power += x*x; mean += x;
        }
        mean /= n;
        return std::sqrt(std::max(0., power/n - mean*mean));
    }
    template<class Emit> void push(const QByteArray &pcm, Emit out) {
        pending_ += pcm;
        while (pending_.size() >= 320) {
            const auto frame = pending_.left(320);
            pending_.remove(0,320);
            const double energy = rms(frame);
            const double ratio = active_ ? (floorEstablished_ ? 1.28 : 2.) : (floorEstablished_ ? 1.52 : 3.2);
            const bool loud = energy > std::max(.006, noise_ * ratio);
            if (missed_ > 0) {
                quiet_ = loud ? 0 : quiet_ + 1;
                if (quiet_ >= pause_) { missed_ = quiet_ = 0; }
                else if (--missed_ == 0) reset();  // no pause for this long: the room got louder, learn it again
                continue;
            }
            if (!active_) {
                pre_ += frame;
                if (pre_.size() > 320*24) pre_.remove(0, pre_.size()-320*24);
                if (!loud) { onset_=0;noise_ += .025*(energy-noise_);continue; }
                if (!onset_) { probeMin_=probeMax_=energy;probeSum_=0; }
                probeMin_=std::min(probeMin_,energy);probeMax_=std::max(probeMax_,energy);probeSum_+=energy;
                ++onset_;
                if (onset_ < 3) continue;
                // A quiet constant floor (e.g. ventilation already on when unmuted)
                // is evidence of ambient noise, not an indefinitely voiced command.
                // Keep onset audio in pre-roll while making this bounded distinction.
                if (probeMax_<.075 && probeMax_<1.30*probeMin_) {
                    if(onset_<12) continue;
                    noise_=probeSum_/onset_;floorEstablished_=true;onset_=0;continue;
                }
                auto first = std::move(pre_); pre_.clear(); active_ = true; quiet_ = 0;
                if (!out(Edge::Start, first)) return;
            } else {
                if (!out(Edge::Frame, frame)) return;
                quiet_ = loud ? 0 : quiet_ + 1;
                if (quiet_ >= pause_) {
                    active_ = false; quiet_ = onset_ = 0;
                    if (!out(Edge::End, QByteArray{})) return;
                }
            }
        }
    }
private:
    static constexpr int kMissedFrames = 1500;  // 15 s
    int missed_ = 0;
    QByteArray pre_, pending_;
    bool active_ = false;
    int pause_ = 100, onset_ = 0, quiet_ = 0;
    double noise_ = .002,probeMin_=0,probeMax_=0,probeSum_=0;
    bool floorEstablished_=false;
};
}
