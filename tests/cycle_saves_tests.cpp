// The results of a search's restarts whose folder cannot be written for a
// while: they wait, and are saved whole and in order once it can.
#include "app/cycle_saves.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

using namespace forevertas::app;

int failures = 0;

void Check(bool ok, const char *what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

PreparedCycle Cycle(std::uint64_t restart, double score) {
    PreparedCycle cycle;
    cycle.restart = restart;
    cycle.score = score;
    cycle.inputStem = QStringLiteral("restart-%1").arg(static_cast<qulonglong>(restart), 6, 10, QLatin1Char('0'));
    cycle.inputs = "0.00 press up\n";
    cycle.metadata = {{QStringLiteral("format"), 1}, {QStringLiteral("restart"), static_cast<qint64>(restart)},
                      {QStringLiteral("attempts"), 3}, {QStringLiteral("score"), score}};
    return cycle;
}

void TestWaiting() {
    int refused = 0;   // the next writes that fail
    int writes = 0;
    std::vector<std::uint64_t> saved;
    CycleSaves saves([&](const PreparedCycle &cycle) {
        ++writes;
        if (cycle.restart == 7) throw CycleExists("already there");
        if (refused > 0) {
            --refused;
            throw std::runtime_error("disk full");
        }
    }, [&](std::uint64_t restart) { saved.push_back(restart); }, {std::chrono::milliseconds(1), std::chrono::milliseconds(1)});

    refused = 2;
    saves.add(Cycle(0, 1.0));
    Check(saves.save(true) && saved == std::vector<std::uint64_t>{0} && writes == 3 && saves.problem().isEmpty(),
          "a save that fails for a moment is tried again");
    refused = 1000;
    writes = 0;
    saves.add(Cycle(1, 2.0));
    Check(!saves.save(false) && writes == 1 && saves.waiting() == 1 && saves.problem() == QStringLiteral("disk full"),
          "a result that cannot be saved waits, and says why");
    saves.add(Cycle(2, 3.0));
    Check(!saves.save(false) && writes == 2 && saves.waiting() == 2, "the later ones do not pass it");
    refused = 0;
    saves.add(Cycle(7, 3.0));
    saves.add(Cycle(8, 3.0));
    Check(saves.save(false) && saved == std::vector<std::uint64_t>({0, 1, 2, 8}) && saves.waiting() == 0,
          "all are saved in order once it works; one already there holds up none");

    refused = 100000;
    for (std::uint64_t i = 0; i <= CycleSaves::kMaximumWaiting; ++i) saves.add(Cycle(100 + i, i == 5 ? -1.0 : 1.0));
    Check(saves.waiting() == CycleSaves::kMaximumWaiting && saves.dropped() == 1, "what waits is bounded");
    refused = 0;
    saved.clear();
    Check(saves.save(false) && saved.size() == CycleSaves::kMaximumWaiting && saved.at(4) == 104 && saved.at(5) == 106,
          "the worst score is what goes for room");
}

void TestFiles() {
    QTemporaryDir place;
    const QString folder = place.filePath(QStringLiteral("session"));
    const PreparedCycle cycle = Cycle(3, 5.0);
    const auto fails = [&](const PreparedCycle &which) {
        try {
            SearchSessionStore::SavePrepared(folder, which);
        } catch (const CycleExists &) {
            return 2;
        } catch (const std::exception &) {
            return 1;
        }
        return 0;
    };
    Check(fails(cycle) == 1, "a folder that is gone is a failure");
    QDir().mkpath(folder);
    // the inputs left by a save that failed right after them
    QFile left(folder + QStringLiteral("/restart-000003.txt"));
    Check(left.open(QIODevice::WriteOnly) && left.write(cycle.inputs) > 0, "fixture");
    left.close();
    Check(fails(cycle) == 0, "the save tried again takes its own inputs file");
    const QVariantMap row = SearchSessionStore::Cycle(folder, 3);
    Check(row.value(QStringLiteral("inputFile")).toString() == QStringLiteral("restart-000003.txt") &&
                  row.value(QStringLiteral("score")).toDouble() == 5.0 &&
                  SearchSessionStore::Inputs(folder, QStringLiteral("restart-000003.txt")).startsWith(QStringLiteral("0.00 press up")),
          "it reads back whole");
    Check(fails(cycle) == 2, "a saved result is never overwritten");
    QFile other(folder + QStringLiteral("/restart-000004.txt"));
    Check(other.open(QIODevice::WriteOnly) && other.write("another run") > 0, "fixture");
    other.close();
    Check(fails(Cycle(4, 1.0)) == 2 && other.open(QIODevice::ReadOnly) && other.readAll() == "another run",
          "another file of that name is left alone");
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    TestWaiting();
    TestFiles();
    std::cout << (failures == 0 ? "PASS" : "FAIL") << '\n';
    return failures == 0 ? 0 : 1;
}
