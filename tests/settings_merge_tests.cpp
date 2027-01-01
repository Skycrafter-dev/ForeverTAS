// Lists that two ForeverTAS windows save in the same settings: what one adds,
// changes or removes is not undone by the other's save.
#include "app/app_settings.h"
#include "app/settings_merge.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QStringList>

#include <iostream>

namespace {

using namespace forevertas::app;

int failures = 0;

void Check(bool ok, const char *what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

QString Merged(const char *known, const char *mine, const char *theirs) {
    const auto value = [](const char *text) { return text == nullptr ? QVariant() : QVariant(QString::fromUtf8(text)); };
    const QVariant merged = MergeSetting(value(known), value(mine), value(theirs));
    return merged.isValid() ? merged.toString() : QStringLiteral("(none)");
}

void TestMerge() {
    const char *const one = R"([{"id":"a","v":1}])";
    Check(Merged(one, R"([{"id":"a","v":1},{"id":"b","v":2}])", R"([{"id":"a","v":1},{"id":"c","v":3}])") ==
                  QStringLiteral(R"([{"id":"a","v":1},{"id":"b","v":2},{"id":"c","v":3}])"),
          "what each window added is there");
    Check(Merged(one, R"([{"id":"a","v":1},{"id":"b","v":2}])", R"([{"id":"a","v":9}])") ==
                  QStringLiteral(R"([{"id":"a","v":9},{"id":"b","v":2}])"),
          "an entry only the other changed is as it left it");
    Check(Merged(one, R"([{"id":"a","v":5}])", R"([{"id":"a","v":9}])") == QStringLiteral(R"([{"id":"a","v":5}])"),
          "an entry both changed is as this window left it");
    Check(Merged(R"([{"id":"a"},{"id":"b"}])", R"([{"id":"a"}])", R"([{"id":"a"},{"id":"b"},{"id":"c"}])") ==
                  QStringLiteral(R"([{"id":"a"},{"id":"c"}])"),
          "an entry removed here stays removed");
    Check(Merged(R"([{"id":"a"},{"id":"b"}])", R"([{"id":"a"},{"id":"b"},{"id":"c"}])", R"([{"id":"b"}])") ==
                  QStringLiteral(R"([{"id":"b"},{"id":"c"}])"),
          "an entry the other removed stays removed");
    Check(Merged(nullptr, one, R"([{"id":"c","v":3}])") == QStringLiteral(R"([{"id":"a","v":1},{"id":"c","v":3}])"),
          "both windows made the first entry");
    Check(Merged(R"([{"kind":"t","name":"X","s":1}])", R"([{"kind":"t","name":"x","s":2}])",
                 R"([{"kind":"t","name":"X","s":1},{"kind":"c","name":"X","s":3}])") ==
                  QStringLiteral(R"([{"kind":"t","name":"x","s":2},{"kind":"c","name":"X","s":3}])"),
          "saved scripts go by kind and name");
    Check(Merged(R"({"boards":[{"id":"a"}],"version":3})", nullptr, R"({"boards":[{"id":"a"},{"id":"b"}],"version":3})") ==
                  QStringLiteral(R"({"boards":[{"id":"b"}],"version":3})"),
          "the last one removed here leaves the other window's");
    Check(Merged(R"({"boards":[{"id":"a"}],"version":3})", nullptr, R"({"boards":[{"id":"a","v":2}],"version":3})") ==
                  QStringLiteral("(none)"), "the last one removed leaves nothing");
    Check(Merged(R"({"boards":[{"id":"a"}],"version":3})", R"({"boards":[{"id":"a"},{"id":"b"}],"version":3})", nullptr) ==
                  QStringLiteral(R"({"boards":[{"id":"b"}],"version":3})"),
          "the other window removed them all: this one's new one is saved whole");
    Check(Merged(R"({"car":{"a":1,"b":1}})", R"({"car":{"a":2,"b":1}})", R"({"car":{"a":1,"b":3},"map":{"c":1}})") ==
                  QStringLiteral(R"({"car":{"a":2,"b":3},"map":{"c":1}})"),
          "named values changed in both windows are both kept");
    Check(MergeSetting(QStringList{QStringLiteral("a"), QStringLiteral("b")}, QStringList{QStringLiteral("b"), QStringLiteral("c")},
                       QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("d")}).toStringList() ==
                  QStringList({QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("d")}),
          "lists of names merge");
    Check(MergeSetting(QStringLiteral("a"), QStringList{QStringLiteral("a"), QStringLiteral("b")}, QVariant()).toStringList() ==
                  QStringList{QStringLiteral("b")}, "a list of one read back as a text is a list");
    Check(Merged("[]", R"([{"id":"a"}])", "damaged") == QStringLiteral(R"([{"id":"a"}])"),
          "a text that is not JSON is replaced");
}

void TestWindows() {
    AppSettings &here = AppSettings::Instance();
    const QString key = QStringLiteral("setups/test");
    const auto list = [](const QStringList &ids) {
        QJsonArray array;
        for (const QString &id : ids) array.append(QJsonObject{{QStringLiteral("id"), id}});
        return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
    };
    const auto saved = [&] {
        QStringList ids;
        for (const QJsonValue &entry : QJsonDocument::fromJson(QSettings().value(key).toString().toUtf8()).array())
            ids.append(entry.toObject().value(QStringLiteral("id")).toString());
        return ids;
    };
    const auto other = [&](const QStringList &ids) {   // another window saves
        QSettings settings;
        settings.setValue(key, list(ids));
        settings.sync();
    };
    const auto a = QStringLiteral("a"), b = QStringLiteral("b"), c = QStringLiteral("c"), d = QStringLiteral("d");
    other({a});
    here.clear();
    here.sync();
    here.setShared(key, list({a}));
    here.sync();
    Check(saved() == QStringList{a}, "a shared list is saved");
    other({a, b});
    here.setShared(key, list({a, c}));
    here.setShared(key, list({a, c, d}));
    here.sync();
    Check(saved() == QStringList({a, c, d, b}), "the other window's entry outlives this one's save");
    here.setShared(key, list({a, c}));
    here.sync();
    Check(saved() == QStringList({a, c, b}), "and the next ones, that do not know it either");
    here.setShared(key, {});
    here.sync();
    Check(saved() == QStringList{b}, "all removed here: the other's stays");
    other({});
    here.setShared(key, list({d}));
    here.setShared(key, {});
    here.sync();
    Check(saved().isEmpty(), "nothing left");
    here.setValue(QStringLiteral("plain"), 1);
    here.sync();
    Check(AppSettings::Saved(QStringLiteral("plain")).toInt() == 1, "a plain value is saved as ever");
    here.clear();
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("SettingsMergeTests"));
    QStandardPaths::setTestModeEnabled(true);
    TestMerge();
    TestWindows();
    std::cout << (failures == 0 ? "PASS" : "FAIL") << '\n';
    return failures == 0 ? 0 : 1;
}
