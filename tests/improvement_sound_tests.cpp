// The improvement sound: when it plays (off, a restart's first improvement,
// every improvement) and that playing it sends the chime to the sound device
// (SDL's disk driver: the device is a file).
#include "app/improvement_sound.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>

#include <cmath>
#include <iostream>
#include <vector>

namespace {

bool Check(bool condition, const char *message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    using forevertas::app::ImprovementSound;
    using forevertas::app::ImprovementSoundRule;
    bool okay = true;

    // (restart, improvements so far) as live bests arrive
    const std::vector<std::pair<int, int>> rows{{0, 0}, {0, 0}, {0, 1}, {0, 1}, {0, 3}, {1, 0}, {1, 2}, {1, 4}};
    const auto plays = [&](const char *mode) {
        ImprovementSoundRule rule;
        std::vector<int> played;
        for (std::size_t index = 0; index < rows.size(); ++index)
            if (rule.Observe(QString::fromLatin1(mode), rows[index].first, rows[index].second))
                played.push_back(static_cast<int>(index));
        return played;
    };
    okay &= Check(plays("off").empty(), "off played a sound");
    okay &= Check(plays("first") == std::vector<int>{2, 6}, "first did not play once per restart, on its first improvement");
    okay &= Check(plays("every") == std::vector<int>{2, 4, 6, 7}, "every did not play on each new improvement");
    ImprovementSoundRule rule;
    rule.Observe(QStringLiteral("first"), 0, 1);
    rule.Reset();
    okay &= Check(rule.Observe(QStringLiteral("first"), 0, 1), "a new search did not play its first improvement");

    // the chime: short, not silent, within [-1, 1], silent at its end
    const std::vector<float> chime = ImprovementSound::Chime();
    float peak = 0.0f;
    for (float sample : chime) peak = std::max(peak, std::abs(sample));
    okay &= Check(chime.size() > ImprovementSound::kSampleRate / 10 && chime.size() < ImprovementSound::kSampleRate &&
                          peak > 0.1f && peak <= 1.0f && std::abs(chime.back()) < 1e-3f,
                  "the chime is not a short, audible sound that ends in silence");

    // played: the chime reaches the device
    QTemporaryDir directory;
    const QString file = directory.filePath(QStringLiteral("sound.raw"));
    qputenv("SDL_AUDIO_DRIVER", "disk");
    qputenv("SDL_AUDIO_DISK_OUTPUT_FILE", QFile::encodeName(file));
    {
        ImprovementSound sound;
        okay &= Check(sound.Play(), "the sound did not play on the disk driver");
        QThread::msleep(900);
    }
    QFile written(file);
    const QByteArray bytes = written.open(QIODevice::ReadOnly) ? written.readAll() : QByteArray();
    // silence is zeros in every sample format
    qsizetype sounding = 0;
    for (const char byte : bytes) sounding += byte != 0;
    okay &= Check(sounding > 1000, "the device received no chime");
    std::cout << (okay ? "PASS" : "FAIL") << " (" << bytes.size() << " bytes played)\n";
    return okay ? 0 : 1;
}
