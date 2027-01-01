#include "searches/release_search_features.h"
#include "app/app_settings.h"
#include "app/input_preview_binding.h"
#include "app/app_preferences.h"
#include "viewer/race_overview_item.h"
#include "viewer/window_track_item.h"
#include "app/unit_display.h"
#include "app/help_catalog.h"
#include "app/setup_library.h"
#include "app/search_controller.h"
#include "test_tabs.h"
#include "app/search_diagnostic.h"
#include "app/script_bank.h"
#include "app/system_file_dialog.h"
#include "searches/option_settings_utils.h"
#include "viewer/race_timeline_item.h"
#include "viewer/race_viewer_controller.h"

#include <QSet>
#include <QApplication>
#include <QColor>
#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QInputDevice>
#include <QJSValue>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QMetaProperty>
#include <QPalette>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExpression>
#include <QQmlListReference>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickStyle>
#include <QSettings>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVector3D>
#include <QWheelEvent>

#include <algorithm>
#include <functional>
#include <QHash>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <initializer_list>
#include <tuple>
#include <utility>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near  // (windows.h defines near and far as nothing; this file has a near())
#undef far
#else
#include <time.h>
#endif

#ifndef FOREVERTAS_SOURCE_DIR
#error "FOREVERTAS_SOURCE_DIR must be defined"
#endif

namespace {

// The CPU time this thread has used (ms): unlike the wall clock, other programs on a loaded computer do not add to it.
double ThreadCpuMs() {
#if defined(_WIN32)
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0.0;
    const auto ticks = [](const FILETIME &time) {
        return (static_cast<unsigned long long>(time.dwHighDateTime) << 32u) | time.dwLowDateTime;
    };
    return static_cast<double>(ticks(kernel) + ticks(user)) / 10000.0;  // 100 ns units
#else
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) * 1000.0 + static_cast<double>(now.tv_nsec) / 1e6;
#endif
}

template <typename Predicate>
bool WaitUntil(Predicate predicate, int timeoutMs = 60000) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1);
    }
    return predicate();
}

forevertas::SandboxInputEvent SwitchInput(
        std::int32_t timeMs,
        forevertas::SandboxInputAction action,
        bool pressed) {
    using forevervalidator::experimental::PhysicsSandboxInputValueKind;
    using forevervalidator::experimental::PhysicsSandboxSwitchState;
    forevertas::SandboxInputEvent event;
    event.timeMs = timeMs;
    event.action = action;
    event.value.kind = PhysicsSandboxInputValueKind::Switch;
    event.value.switchState = pressed
            ? PhysicsSandboxSwitchState::Pressed
            : PhysicsSandboxSwitchState::Released;
    return event;
}

bool ModelsHaveState(const QList<QObject *> &models,
                     int expectedCount,
                     bool visible) {
    if (models.size() != expectedCount) {
        return false;
    }
    for (const QObject *model : models) {
        const QVariant geometry = model->property("geometry");
        if (model->property("visible").toBool() != visible ||
            !geometry.isValid() || geometry.isNull()) {
            return false;
        }
    }
    return true;
}

QObject *FindVisualChild(QQuickItem *parent, const QString &name) {
    if (parent == nullptr) return nullptr;
    for (QQuickItem *item : parent->childItems()) {
        if (item->objectName() == name) return item;
    }
    return nullptr;
}

// An item anywhere under `root` in the visual tree (a Repeater's rows are
// not QObject children of what holds them).
QQuickItem *FindVisualItem(QQuickItem *root, const QString &name) {
    if (root == nullptr) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem *child : root->childItems())
        if (QQuickItem *found = FindVisualItem(child, name)) return found;
    return nullptr;
}

int VisibleModelCount(const QList<QObject *> &models) {
    return static_cast<int>(std::count_if(
            models.cbegin(),
            models.cend(),
            [](const QObject *model) {
                return model->property("visible").toBool();
            }));
}

bool FilledModelsHaveCustomRunColors(
        const QList<QObject *> &models,
        const QList<QObject *> &materials,
        int expectedCount,
        int runCount) {
    if (models.size() != expectedCount ||
        materials.size() != expectedCount) {
        return false;
    }
    QSet<QObject *> geometries;
    for (const QObject *model : models) {
        const QVariant geometry = model->property("geometry");
        if (!geometry.canConvert<QObject *>()) return false;
        QObject *const object = geometry.value<QObject *>();
        if (object == nullptr) return false;
        geometries.insert(object);
    }
    QSet<QRgb> colors;
    for (const QObject *material : materials) {
        const QColor color = material->property("diffuseColor")
                                     .value<QColor>();
        if (!material->property("vertexColorsEnabled").toBool() ||
            !color.isValid() || color == QColor(Qt::white)) {
            return false;
        }
        colors.insert(color.rgba());
    }
    return !geometries.isEmpty() &&
            colors.size() >= std::min(runCount, 2);
}

void SettleQuickLayout() {
    QEventLoop loop;
    QTimer::singleShot(60, &loop, &QEventLoop::quit);
    loop.exec();
}

bool ContainsStandardSlider(QObject *root) {
    const QList<QObject *> objects = root->findChildren<QObject *>();
    for (const QObject *object : objects) {
        if (QByteArray(object->metaObject()->className()).contains("Slider")) {
            return true;
        }
    }
    return false;
}

bool ContainsText(QObject *root, const QString &needle) {
    const QList<QObject *> objects = root->findChildren<QObject *>();
    for (const QObject *object : objects) {
        const QVariant text = object->property("text");
        if (text.isValid() && text.toString().contains(needle)) {
            return true;
        }
    }
    return false;
}

void CollectVisualTexts(QQuickItem *root, QSet<QString> &texts) {
    if (root == nullptr) {
        return;
    }
    const QVariant text = root->property("text");
    if (text.isValid()) {
        texts.insert(text.toString());
    }
    for (QQuickItem *child : root->childItems()) {
        CollectVisualTexts(child, texts);
    }
}

bool IsCenteredIcon(QQuickItem *item, qreal expectedSize) {
    if (item == nullptr || item->parentItem() == nullptr) {
        return false;
    }
    const QQuickItem *const parent = item->parentItem();
    constexpr qreal tolerance = 0.1;
    return std::abs(item->width() - expectedSize) < tolerance &&
            std::abs(item->height() - expectedSize) < tolerance &&
            std::abs(item->x() + item->width() * 0.5 -
                     parent->width() * 0.5) < tolerance &&
            std::abs(item->y() + item->height() * 0.5 -
                     parent->height() * 0.5) < tolerance;
}

QImage GrabItemImage(QQuickItem *item) {
    if (item == nullptr) return {};
    const QSharedPointer<QQuickItemGrabResult> grab =
            item->grabToImage(QSize(18, 18));
    if (!grab || !WaitUntil([&]() { return !grab->image().isNull(); }, 5000)) {
        return {};
    }
    return grab->image().convertToFormat(QImage::Format_ARGB32);
}

int OpaquePixelsInColumn(const QImage &image, int column) {
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        count += image.pixelColor(column, y).alpha() >= 64 ? 1 : 0;
    }
    return count;
}

bool HasRightFacingPlaySilhouette(QQuickItem *item) {
    const QImage image = GrabItemImage(item);
    return image.size() == QSize(18, 18) &&
            OpaquePixelsInColumn(image, 4) >= 10 &&
            OpaquePixelsInColumn(image, 15) <= 3 &&
            OpaquePixelsInColumn(image, 2) == 0 &&
            OpaquePixelsInColumn(image, 17) == 0;
}

bool HasJumpToEndSilhouette(QQuickItem *item) {
    const QImage image = GrabItemImage(item);
    return image.size() == QSize(18, 18) &&
            OpaquePixelsInColumn(image, 3) >= 10 &&
            OpaquePixelsInColumn(image, 11) <= 4 &&
            OpaquePixelsInColumn(image, 13) >= 10 &&
            OpaquePixelsInColumn(image, 15) >= 10 &&
            OpaquePixelsInColumn(image, 17) == 0;
}

QColor FirstDescendantColor(QObject *root) {
    if (root == nullptr) {
        return {};
    }
    for (QObject *const object : root->findChildren<QObject *>()) {
        const QVariant color = object->property("color");
        if (color.isValid() && color.canConvert<QColor>()) {
            return color.value<QColor>();
        }
    }
    return {};
}

bool InvokeSliderValueCommit(
        QObject *field,
        const QString &text,
        bool expectedResult) {
    if (field == nullptr || !field->setProperty("text", text)) {
        return false;
    }
    QVariant result;
    const bool invoked = QMetaObject::invokeMethod(
            field,
            "commitText",
            Qt::DirectConnection,
            Q_RETURN_ARG(QVariant, result));
    QCoreApplication::processEvents();
    return invoked && result.toBool() == expectedResult;
}

}  // namespace

namespace {
// which of the pass management checks failed (they are many, chained)
bool PassCheck(int line, bool value) {
    if (!value) std::cerr << "pass management check at line " << line << " failed\n";
    return value;
}
}  // namespace

// What sticks out past a panel's right edge (and so is cut off), panel by panel: each visible item whose right
// edge passes the panel's (a control's own insides left out). The panel is set to `width` first.
QStringList OverflowsIn(QQuickItem *panel, qreal width, int *visited) {
    // the panel follows its frame: the frame is made that much wider than the panel should be
    auto *const frame = panel->property("frame").value<QQuickItem *>();
    if (frame != nullptr) frame->setWidth(frame->width() - panel->width() + width);
    QEventLoop settle;
    QTimer::singleShot(80, &settle, &QEventLoop::quit);
    settle.exec();
    if (std::abs(panel->width() - width) > 1.0)
        return {QStringLiteral("panel is %1 px, not %2").arg(panel->width()).arg(width)};
    QStringList found;
    std::function<void(QQuickItem *, int)> visit = [&](QQuickItem *item, int depth) {
        if (item == nullptr || !item->isVisible() || item->opacity() <= 0.0 || depth > 60) return;
        // (a listing that scrolls sideways: the code's)
        if (item->inherits("QQuickFlickable") && item->property("contentWidth").toReal() > item->width() + 1.0 &&
            item->property("flickableDirection").toInt() != 2)
            return;
        ++*visited;
        const QRectF rect = item->mapRectToItem(panel, QRectF(0.0, 0.0, item->width(), item->height()));
        // a leaf control (its insides follow it); containers (scroll views, panes) are looked into
        const bool control = item->inherits("QQuickAbstractButton") || item->inherits("QQuickComboBox") ||
                             item->inherits("QQuickTextInput") || item->inherits("QQuickTextEdit") ||
                             item->inherits("QQuickSlider") || item->inherits("QQuickSpinBox") ||
                             item->inherits("QQuickPaintedItem");
        if (rect.width() > 1.0 && rect.right() > panel->width() + 1.5) {
            QString name = QString::fromLatin1(item->metaObject()->className());
            name = name.section(QLatin1Char('_'), 0, 0);
            const QString objectName = item->objectName();
            QString text = item->property("text").toString();
            if (text.isEmpty()) text = item->property("label").toString();
            found.append(QStringLiteral("%1%2%3 right %4 > %5 (x %6, w %7, natural %8, depth %9)")
                                 .arg(name, objectName.isEmpty() ? QString() : QStringLiteral(" ") + objectName,
                                      text.isEmpty() ? QString() : QStringLiteral(" \"") + text.left(40) +
                                                                           QStringLiteral("\""))
                                 .arg(rect.right(), 0, 'f', 0)
                                 .arg(panel->width(), 0, 'f', 0)
                                 .arg(rect.left(), 0, 'f', 0)
                                 .arg(rect.width(), 0, 'f', 0)
                                 .arg(item->implicitWidth(), 0, 'f', 0)
                                 .arg(depth));
            if (control) return;   // (its insides follow it)
        }
        if (control) return;
        for (QQuickItem *child : item->childItems()) visit(child, depth + 1);
    };
    for (QQuickItem *child : panel->childItems()) visit(child, 0);
    found.removeDuplicates();
    return found;
}

// What a panel shows cut at its bottom or squeezed, at the size it has: a row past the panel's bottom or shrunk
// below half its height (outside what scrolls), or text squeezed into a word a line (under 24 px wide, or 4
// lines and more in under 80 px).
QStringList SqueezedIn(QQuickItem *panel) {
    QStringList found;
    std::function<void(QQuickItem *, bool, int)> visit = [&](QQuickItem *item, bool scrolled, int depth) {
        if (item == nullptr || !item->isVisible() || item->opacity() <= 0.0 || depth > 60) return;
        const QRectF rect = item->mapRectToItem(panel, QRectF(0.0, 0.0, item->width(), item->height()));
        // (a part of the panel shown by scrolling: its rows may lie below the bottom)
        const bool scrolls = item->inherits("QQuickFlickable") &&
                             item->property("contentHeight").toReal() > item->height() + 1.0;
        QString name = QString::fromLatin1(item->metaObject()->className()).section(QLatin1Char('_'), 0, 0);
        if (!item->objectName().isEmpty()) name += QLatin1Char(' ') + item->objectName();
        const QString text = item->property("text").toString();
        if (!text.isEmpty()) name += QStringLiteral(" \"") + text.left(40) + QLatin1Char('"');
        if (!scrolled && rect.height() > 1.0 && rect.bottom() > panel->height() + 1.5)
            found.append(QStringLiteral("%1 bottom %2 > %3").arg(name).arg(rect.bottom(), 0, 'f', 0).arg(panel->height(), 0, 'f', 0));
        // (a scroll view shorter than its content scrolls it)
        const bool control = item->inherits("QQuickControl") && !item->inherits("QQuickScrollView");
        if (control && item->implicitHeight() > 12.0 && item->height() < item->implicitHeight() * 0.5)
            found.append(QStringLiteral("%1 squashed to %2 of %3 px high").arg(name).arg(item->height(), 0, 'f', 0)
                                 .arg(item->implicitHeight(), 0, 'f', 0));
        // (narrower than its text: cut or wrapped)
        if (item->inherits("QQuickText") && text.size() > 4 && item->width() > 0.0 &&
            item->width() + 1.0 < item->implicitWidth() &&
            (item->width() < 24.0 || (item->property("lineCount").toInt() >= 4 && item->width() < 80.0)))
            found.append(QStringLiteral("%1 squeezed to %2 px, %3 lines").arg(name).arg(item->width(), 0, 'f', 0)
                                 .arg(item->property("lineCount").toInt()));
        for (QQuickItem *child : item->childItems()) visit(child, scrolled || scrolls, depth + 1);
    };
    for (QQuickItem *child : panel->childItems()) visit(child, false, 0);
    found.removeDuplicates();
    return found;
}

// QML's binding loop warnings in a layout audit run, from loading Main.qml on (a layout that never settles)
QStringList auditBindingLoops;
QtMessageHandler auditPreviousHandler = nullptr;
void AuditMessages(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    if (message.contains(QStringLiteral("Binding loop detected")) && auditBindingLoops.size() < 1000)
        auditBindingLoops.append(message.left(200));
    if (auditPreviousHandler != nullptr) auditPreviousHandler(type, context, message);
}

bool RunLayoutAudit(QObject *root, forevertas::app::SearchController &controller) {
    QObject *const dockSpace = root->findChild<QObject *>(QStringLiteral("dockSpace"));
    QObject *const dockLayout = dockSpace != nullptr ? dockSpace->property("layout").value<QObject *>() : nullptr;
    QHash<QString, QQuickItem *> panels;
    for (QQuickItem *item : root->findChildren<QQuickItem *>()) {
        if (item->property("isDockPanel").toBool()) panels.insert(item->property("panelId").toString(), item);
    }
    const auto show = [&](const QString &id) {
        if (dockLayout == nullptr) return;
        QString group;
        QMetaObject::invokeMethod(dockLayout, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, id));
        QMetaObject::invokeMethod(dockLayout, "setOpen", Q_ARG(QString, id), Q_ARG(bool, true));
        QMetaObject::invokeMethod(dockLayout, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, id));
        QMetaObject::invokeMethod(dockLayout, "setCurrent", Q_ARG(QString, group), Q_ARG(QString, id));
        QEventLoop settle;
        QTimer::singleShot(80, &settle, &QEventLoop::quit);
        settle.exec();
    };
    int problems = 0;
    const auto audit = [&](const QString &id, const QString &what) {
        QQuickItem *const panel = panels.value(id);
        if (panel != nullptr && !panel->property("available").toBool()) return;
        if (panel == nullptr) {
            std::cerr << "layout audit: no panel " << id.toStdString() << '\n';
            ++problems;
            return;
        }
        show(id);
        // (a panel is never made narrower than its minimum)
        const qreal minimum = panel->property("minimumContentWidth").toReal();
        // (and at its minimum, when the layout may give it less than 280)
        for (const qreal wanted : {340.0, 280.0, minimum > 0.0 && minimum < 280.0 ? minimum : 280.0}) {
            const qreal width = std::max(wanted, minimum);
            int visited = 0;
            const QStringList found = OverflowsIn(panel, width, &visited);
            if (visited < 3) std::cerr << "layout audit: " << id.toStdString() << " (" << what.toStdString()
                                       << ") shows " << visited << " items at " << width << " px\n";
            for (const QString &problem : found) {
                std::cerr << "cut off at " << width << " px in " << id.toStdString() << " (" << what.toStdString()
                          << "): " << problem.toStdString() << '\n';
                ++problems;
            }
        }
    };
    // Every group's tabs show their whole names (they wrap onto more rows when they don't fit).
    const auto visualChildren = [](QQuickItem *top, const QString &name) {
        QList<QQuickItem *> found;
        std::function<void(QQuickItem *)> walk = [&](QQuickItem *item) {
            if (item->objectName() == name) found.append(item);
            for (QQuickItem *child : item->childItems()) walk(child);
        };
        walk(top);
        return found;
    };
    const auto tabCount = [](QQuickItem *frame) {
        QVariant tabs = frame->property("tabs");
        if (tabs.metaType() == QMetaType::fromType<QJSValue>()) tabs = tabs.value<QJSValue>().toVariant();
        return static_cast<int>(tabs.toList().size());
    };
    QSet<QQuickItem *> frames;
    for (QQuickItem *panel : panels) {
        if (auto *const frame = panel->property("frame").value<QQuickItem *>(); frame != nullptr) frames.insert(frame);
    }
    // a group's tabs: whole names, each inside the group
    const auto checkTabs = [&](QQuickItem *frame, const char *what) {
        if (!frame->isVisible() || frame->property("style").toString() != QStringLiteral("tabs") ||
            !frame->property("headerShown").toBool())
            return;
        for (QQuickItem *tab : visualChildren(frame, QStringLiteral("dockTab"))) {
            if (!tab->isVisible()) continue;
            const QRectF place = tab->mapRectToItem(frame, QRectF(0.0, 0.0, tab->width(), tab->height()));
            if (tab->width() < 8.0 || place.right() > frame->width() + 0.5 || place.bottom() > frame->height() + 0.5) {
                std::cerr << "layout audit: " << what << ": the tab of " << tab->property("panelId").toString().toStdString()
                          << " is " << tab->width() << " px wide at " << place.x() << "," << place.y() << " in a "
                          << frame->width() << " x " << frame->height() << " group\n";
                ++problems;
            }
            for (QQuickItem *label : tab->childItems()) {
                if (label->property("truncated").toBool()) {
                    std::cerr << "layout audit: " << what << ": the tab of "
                              << tab->property("panelId").toString().toStdString() << " shows a cut name ("
                              << label->width() << " of " << label->implicitWidth() << " px, " << tabCount(frame)
                              << " tabs in " << frame->width() << " px)\n";
                    ++problems;
                }
            }
        }
    };
    // what each panel shows on top of its group at the window's size: nothing cut at the bottom or squeezed
    const auto checkSqueezed = [&](QQuickItem *panel, const QString &id, const char *what) {
        QStringList found = SqueezedIn(panel);
        for (int retry = 0; retry < 10 && !found.isEmpty(); ++retry) {
            QEventLoop settle;
            QTimer::singleShot(100, &settle, &QEventLoop::quit);
            settle.exec();
            found = SqueezedIn(panel);
        }
        for (const QString &problem : found) {
            std::cerr << "layout audit: " << what << ", " << id.toStdString() << " (" << panel->width() << " x "
                      << panel->height() << "): " << problem.toStdString() << '\n';
            ++problems;
        }
    };
    for (QQuickItem *frame : frames) checkTabs(frame, "default layout");
    for (auto it = panels.cbegin(); it != panels.cend(); ++it) {
        if (!it.value()->property("available").toBool()) continue;
        show(it.key());
        checkSqueezed(it.value(), it.key(), "default layout");
    }
    for (const QString &id : panels.keys()) audit(id, QStringLiteral("as it opens"));
    for (const QVariant &option : controller.evaluationTargetOptions()) {
        const QString target = option.toMap().value(QStringLiteral("id")).toString();
        controller.setEvaluationTargetId(target);
        audit(QStringLiteral("target"), target);
    }
    // the targets that come with the app: the tile sets the script, a kind changes it
    const auto press = [&](const QString &name) {
        QQuickItem *const button = root->findChild<QQuickItem *>(name) != nullptr
                ? root->findChild<QQuickItem *>(name) : FindVisualItem(panels.value(QStringLiteral("target")), name);
        const bool pressed = button != nullptr && button->isVisible() && QMetaObject::invokeMethod(button, "click");
        QCoreApplication::processEvents();
        return pressed;
    };
    const auto script = [&] {
        return controller.evaluationTargetSettings().value(QStringLiteral("script")).toString();
    };
    show(QStringLiteral("target"));
    const QVariantList builtIn = forevertas::app::ScriptBank::Instance().builtInTargets();
    for (qsizetype index = 0; index < builtIn.size(); ++index) {
        const QVariantMap target = builtIn.at(index).toMap();
        const QString name = target.value(QStringLiteral("name")).toString();
        bool right = press(QStringLiteral("builtInTargetTile_%1").arg(index)) &&
                     controller.evaluationTargetId() == QStringLiteral("scripted-target") &&
                     script() == target.value(QStringLiteral("script")).toString();
        audit(QStringLiteral("target"), name);
        const QVariantList kinds = target.value(QStringLiteral("kinds")).toList();
        for (const QVariant &kind : kinds) {
            const QString header = kind.toMap().value(QStringLiteral("value")).toString();
            right = right && (kinds.size() < 2 || press(QStringLiteral("builtInTargetKind_") + header)) &&
                    script().startsWith(QStringLiteral("#: ") + header + QLatin1Char('\n'));
        }
        if (!right) {
            std::cerr << "layout audit: the tile of " << name.toStdString() << " or its kinds do not set the script they show\n";
            ++problems;
        }
    }
    // Entry time + speed: its tile takes the box or shape in use, its form changes the box or shape and the weight
    controller.addTrigger(QStringLiteral("box"), QVector3D(4, 5, 6));
    controller.addTrigger(QStringLiteral("shape"), QVector3D(7, 8, 9));
    const auto entryTile = [&]() -> QString {
        QQmlExpression tile(QQmlEngine::contextForObject(root), root, QStringLiteral(
                "(() => { const r = voiceRoute('trigger_weight_v1', {}); return r && r[0] === 'target' ? r[1]() : null })()"));
        const auto *const item = tile.evaluate().value<QObject *>();
        return tile.hasError() || item == nullptr ? QString() : item->objectName();
    };
    const auto lastOf = [&](const char *kind) {
        QString name;
        for (const QVariant &row : controller.entryTriggers())
            if (row.toMap().value(QStringLiteral("kind")).toString() == QLatin1String(kind))
                name = row.toMap().value(QStringLiteral("condition")).toString();
        return name;
    };
    show(QStringLiteral("target"));
    controller.customVolumeTargets()->selectTarget(controller.customVolumeTargets()->count() - 1);
    controller.setEvaluationTargetId(QStringLiteral("custom-volume-entry-time"));
    QCoreApplication::processEvents();
    const bool entered = entryTile().startsWith(QStringLiteral("builtInTargetTile_")) && press(entryTile()) &&
                         controller.evaluationTargetId() == QStringLiteral("scripted-target") &&
                         script().startsWith(QStringLiteral("#: Entry time + speed\n"));
    const auto triggerLine = [&](const QString &name) { return QStringLiteral("\nlet trigger = ") + name + u'\n'; };
    const bool shapeTaken = script().contains(triggerLine(lastOf("shape")));
    // its window, an end of 0: to the search's end, not "0.00 s"; the race view's telemetry names it
    QCoreApplication::processEvents();
    QQuickItem *const entryEnd = FindVisualItem(panels.value(QStringLiteral("target")), QStringLiteral("maximumTimeFieldEditor"));
    QQmlExpression telemetryName(QQmlEngine::contextForObject(root), root,
                                 QStringLiteral("evaluationOverlay.telemetryContext['target.name']"));
    const QString shownName = telemetryName.evaluate().toString();
    if (controller.evaluationTargetSettings().value(QStringLiteral("maxTimeMs")).toString() != QStringLiteral("0") ||
        entryEnd == nullptr || entryEnd->isVisible() || shownName != QStringLiteral("Entry time + speed")) {
        std::cerr << "layout audit: Entry time + speed: end "
                  << controller.evaluationTargetSettings().value(QStringLiteral("maxTimeMs")).toString().toStdString()
                  << " shown as a time " << (entryEnd != nullptr && entryEnd->isVisible()) << ", telemetry target \""
                  << shownName.toStdString() << "\"\n";
        ++problems;
    }
    // ...the race view draws it to the search's end, and one click on "Until the search's end" fixes it at the
    // run's end
    QQmlExpression rangeEnd(QQmlEngine::contextForObject(root), root,
                            QStringLiteral("evaluationOverlay.windowRange('evaluation', -1)[1]"));
    const double drawnEnd = rangeEnd.evaluate().toDouble();
    const double searchEnd = controller.simulationHorizonMs().toDouble();
    QObject *const scriptedForm = FindVisualItem(panels.value(QStringLiteral("target")),
                                                 QStringLiteral("scriptedTargetEvaluationSettings"));
    QObject *const endMode = scriptedForm != nullptr
            ? scriptedForm->findChild<QObject *>(QStringLiteral("timeWindowEndMode")) : nullptr;
    const bool clicked = endMode != nullptr && endMode->property("enabled").toBool() &&
                         QMetaObject::invokeMethod(endMode, "click");
    QCoreApplication::processEvents();
    const QVariantMap afterClick = controller.evaluationTargetSettings();
    if (drawnEnd != searchEnd || !clicked || afterClick.value(QStringLiteral("maxTimeMode")).toString() != QStringLiteral("fixed") ||
        afterClick.value(QStringLiteral("maxTimeMs")).toDouble() <= 0.0) {
        std::cerr << "layout audit: Entry time + speed with no end: drawn to " << drawnEnd << " (search end "
                  << searchEnd << "); one click on Until the search's end " << clicked << " gives "
                  << afterClick.value(QStringLiteral("maxTimeMode")).toString().toStdString() << " "
                  << afterClick.value(QStringLiteral("maxTimeMs")).toString().toStdString() << '\n';
        ++problems;
    }
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("0"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
    QCoreApplication::processEvents();
    audit(QStringLiteral("target"), QStringLiteral("Entry time + speed"));
    show(QStringLiteral("target"));
    QQuickItem *const triggerList = FindVisualItem(panels.value(QStringLiteral("target")), QStringLiteral("scriptInputTrigger_trigger"));
    QQuickItem *const weight = FindVisualItem(panels.value(QStringLiteral("target")), QStringLiteral("scriptInputSlider_speed_weight"));
    bool boxChosen = false;
    if (triggerList != nullptr && weight != nullptr) {
        int index = -1;
        QMetaObject::invokeMethod(triggerList, "indexOfValue", Q_RETURN_ARG(int, index), Q_ARG(QVariant, lastOf("box")));
        triggerList->setProperty("currentIndex", index);
        QMetaObject::invokeMethod(triggerList, "activated", Q_ARG(int, index));
        QCoreApplication::processEvents();
        boxChosen = index >= 0 && triggerList->property("count").toInt() == controller.entryTriggers().size() &&
                    script().contains(triggerLine(lastOf("box"))) && script().contains(QStringLiteral("\nlet speed_weight = 0.5\n"));
    }
    if (!entered || !shapeTaken || !boxChosen) {
        std::cerr << "layout audit: Entry time + speed: tile " << entered << ", the shape in use " << shapeTaken
                  << ", another box chosen " << boxChosen << " (list " << (triggerList != nullptr) << ", slider "
                  << (weight != nullptr) << ")\n";
        ++problems;
    }
    if (controller.modifierPasses().isEmpty()) controller.addModifierPass(QStringLiteral("random-steering"));
    for (const QString &pass : {QStringLiteral("random-steering"), QStringLiteral("existing-event-perturbation"),
                                QStringLiteral("smooth-steering"), QStringLiteral("input-insertion"),
                                QStringLiteral("input-deletion")}) {
        controller.setModifierPassId(0, pass);
        controller.setModifierPassSetting(0, QStringLiteral("steerEnabled"), QStringLiteral("true"));
        controller.setModifierPassSetting(0, QStringLiteral("steerMode"), QStringLiteral("absolute"));
        audit(QStringLiteral("passes"), pass);
    }
    for (const QVariant &option : controller.searchAlgorithmOptions()) {
        const QString algorithm = option.toMap().value(QStringLiteral("id")).toString();
        controller.setSearchAlgorithmId(algorithm);
        audit(QStringLiteral("search"), algorithm);
    }
    for (const QString &kind : {QStringLiteral("box"), QStringLiteral("shape"), QStringLiteral("pose")}) {
        controller.editTrigger(kind, 0);
        audit(QStringLiteral("triggers"), kind);
    }
    // the Conditions with an anti-trigger, its window open
    controller.renameTrigger(QStringLiteral("box"), 0, QStringLiteral("The long way round the outside wall"));
    controller.addAntiTrigger(QStringLiteral("box"), 0);
    if (QObject *const list = root->findChild<QObject *>(QStringLiteral("antiTriggersEditor"));
        list == nullptr || controller.antiTriggers().isEmpty() || !list->setProperty("openRow", 0)) {
        std::cerr << "layout audit: no anti-trigger in the Conditions panel\n";
        ++problems;
    }
    audit(QStringLiteral("conditions"), QStringLiteral("an anti-trigger"));
    if (const QString directory = qEnvironmentVariable("FOREVERTAS_LAYOUT_CAPTURE_DIR"); !directory.isEmpty()) {
        // (all of it, not only the part that shows without scrolling)
        auto *const scroll = root->findChild<QQuickItem *>(QStringLiteral("conditionsScroll"));
        auto *const flickable = scroll != nullptr ? scroll->property("contentItem").value<QQuickItem *>() : nullptr;
        auto *const whole = flickable != nullptr ? flickable->property("contentItem").value<QQuickItem *>() : nullptr;
        const auto grab = whole != nullptr ? whole->grabToImage() : nullptr;
        if (grab && WaitUntil([&] { return !grab->image().isNull(); }, 5000))
            grab->image().save(directory + QStringLiteral("/conditions.png"));
    }
    // (where the cursor goes before a spoken request adds one)
    QQmlExpression antiRoute(QQmlEngine::contextForObject(root), root, QStringLiteral(
            "(() => { const r = voiceRoute('anti_trigger_v1', {}); return r && r[0] === 'conditions' ? r[1]() : null })()"));
    const auto *const antiVisited = antiRoute.evaluate().value<QObject *>();
    if (antiRoute.hasError() || antiVisited == nullptr ||
        antiVisited->objectName() != QStringLiteral("addAntiTriggerButton")) {
        std::cerr << "layout audit: a spoken anti-trigger request does not visit the Conditions panel's list\n";
        ++problems;
    }
    // Each docked group as side tabs: its panels keep their minimum widths beside the column of tabs, nothing
    // cut off (then tabs again).
    QStringList groups;
    for (QQuickItem *frame : frames) {
        if (!frame->isVisible() || frame->property("floating").toBool()) continue;
        const QString group = frame->property("groupId").toString();
        if (!group.isEmpty() && !groups.contains(group)) groups.append(group);
    }
    groups.sort();
    for (const QString &group : groups) {
        QMetaObject::invokeMethod(dockLayout, "setGroupStyle", Q_ARG(QString, group), Q_ARG(QString, QStringLiteral("side")));
        for (auto it = panels.cbegin(); it != panels.cend(); ++it) {
            QString of;
            QMetaObject::invokeMethod(dockLayout, "groupOf", Q_RETURN_ARG(QString, of), Q_ARG(QString, it.key()));
            QQuickItem *const panel = it.value();
            if (of != group || !panel->property("available").toBool()) continue;
            show(it.key());
            const qreal minimum = panel->property("minimumContentWidth").toReal();
            if (panel->width() + 1.0 < minimum) {
                std::cerr << "layout audit: " << it.key().toStdString() << " as a side tab is " << panel->width()
                          << " px, under its minimum " << minimum << '\n';
                ++problems;
            }
            // (the panel's content follows the new width a few frames later on a busy machine: what stays)
            int visited = 0;
            QStringList found = OverflowsIn(panel, panel->width(), &visited);
            for (int retry = 0; retry < 10 && !found.isEmpty(); ++retry) {
                QEventLoop settle;
                QTimer::singleShot(100, &settle, &QEventLoop::quit);
                settle.exec();
                visited = 0;
                found = OverflowsIn(panel, panel->width(), &visited);
            }
            for (const QString &problem : found) {
                std::cerr << "cut off as a side tab (" << panel->width() << " px) in " << it.key().toStdString()
                          << ": " << problem.toStdString() << '\n';
                ++problems;
            }
            checkSqueezed(panel, it.key(), "as a side tab");
        }
        QMetaObject::invokeMethod(dockLayout, "setGroupStyle", Q_ARG(QString, group), Q_ARG(QString, QStringLiteral("tabs")));
    }
    // A floating group at its narrowest keeps its names whole, a lone tab's too; and a collapsed one (the
    // right group's seven tabs, floated) keeps every row of its tabs.
    const auto settleLayout = [] {
        QEventLoop settle;
        QTimer::singleShot(150, &settle, &QEventLoop::quit);
        settle.exec();
    };
    for (QQuickItem *frame : frames) {
        if (!frame->isVisible() || !frame->property("floating").toBool()) continue;
        const QString group = frame->property("groupId").toString();
        const QPointF at = frame->position();
        QRectF used;
        QMetaObject::invokeMethod(dockLayout, "resizeFloating", Q_RETURN_ARG(QRectF, used), Q_ARG(QString, group),
                                  Q_ARG(QRectF, QRectF(at.x(), at.y(), 40.0, frame->height())),
                                  Q_ARG(int, static_cast<int>(Qt::RightEdge)));
        // (the frames were sized by hand above, which they keep: the layout's width, as the dock space gives it)
        frame->setWidth(used.width());
        settleLayout();
        checkTabs(frame, "a floating group at its narrowest");
    }
    QString rightGroup;
    QMetaObject::invokeMethod(dockLayout, "groupOf", Q_RETURN_ARG(QString, rightGroup), Q_ARG(QString, QStringLiteral("target")));
    QMetaObject::invokeMethod(dockLayout, "toggleFloating", Q_ARG(QString, rightGroup));
    QMetaObject::invokeMethod(dockLayout, "setCollapsed", Q_ARG(QString, rightGroup), Q_ARG(bool, true));
    settleLayout();
    bool collapsedSeen = false;
    for (QQuickItem *panel : panels) {
        auto *const frame = panel->property("frame").value<QQuickItem *>();
        if (frame == nullptr || frame->property("groupId").toString() != rightGroup) continue;
        collapsedSeen = frame->property("collapsed").toBool() && frame->property("floating").toBool();
        for (const QVariant &value : dockLayout->property("groups").toList()) {
            const QVariantMap rect = value.toMap();
            if (rect.value(QStringLiteral("id")).toString() != rightGroup) continue;
            frame->setWidth(rect.value(QStringLiteral("width")).toReal());
            if (std::abs(frame->height() - rect.value(QStringLiteral("height")).toReal()) > 0.5) {
                std::cerr << "layout audit: the collapsed group is " << frame->height() << " px high, its layout "
                          << rect.value(QStringLiteral("height")).toReal() << " px\n";
                ++problems;
            }
        }
        settleLayout();
        checkTabs(frame, "the right group floating and collapsed");
        break;
    }
    if (!collapsedSeen) {
        std::cerr << "layout audit: the right group could not be floated and collapsed\n";
        ++problems;
    }
    QMetaObject::invokeMethod(dockLayout, "resetLayout");
    settleLayout();
    qInstallMessageHandler(auditPreviousHandler);
    if (!auditBindingLoops.isEmpty()) {
        QStringList kinds = auditBindingLoops;
        kinds.removeDuplicates();
        std::cerr << "layout audit: " << auditBindingLoops.size() << " binding loop warnings, e.g. "
                  << kinds.mid(0, 4).join(QStringLiteral(" | ")).toStdString() << '\n';
        problems += static_cast<int>(kinds.size());
    }
    std::cerr << "layout audit: " << problems << " cut off\n";
    return problems == 0;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        std::cerr << "usage: forevertas-viewer-qml-smoke <Packs> <replay>\n";
        return 2;
    }

    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(
            qEnvironmentVariableIsSet("FOREVERTAS_PASS_UI_ONLY")
                    ? QStringLiteral("PassManagementQmlSmoke")
                    : QStringLiteral("ViewerQmlSmoke"));
    QStandardPaths::setTestModeEnabled(true);
    forevertas::app::AppSettings::Instance().clear();
    // (the texts it checks are in milliseconds and normalized steering; the defaults are seconds and native)
    forevertas::app::AppSettings::Instance().setValue(QStringLiteral("timeDisplay/unit"), QStringLiteral("ms"));
    forevertas::app::AppSettings::Instance().setValue(QStringLiteral("steeringDisplay/unit"),
                                                      QStringLiteral("normalized"));
    // a window of the default size, as it was closed (the offscreen screen is 800x600: a first start would
    // maximize the window into it)
    forevertas::app::AppSettings::Instance().setValue(
            QStringLiteral("ui/window"),
            QStringLiteral(R"({"x":0,"y":0,"width":1420,"height":820,"state":"normal"})"));

    // the window's tabs: one, whose search and viewer the test drives
    forevertas::tests::TestTabs testTabs;
    forevertas::app::SearchController &controller = testTabs.controller();
    forevertas::viewer::RaceViewerController &viewer = testTabs.viewer();
    // The preview extent is its own setting: search end edits never move it,
    // and an invalid extent keeps the last valid one.
    const QString savedPreviewHorizon = controller.simulationHorizonMs();
    const QString savedPreviewExtent = controller.previewExtentMs();
    controller.setPreviewExtentMs("4000");
    controller.setSimulationHorizonMs("10");
    const bool previewIndependent = savedPreviewExtent == savedPreviewHorizon &&
            viewer.simulationHorizonMs() == 4000 && controller.simulationHorizonMs() == "10";
    controller.setPreviewExtentMs("4005");
    const bool invalidExtentKept = viewer.simulationHorizonMs() == 4000;
    controller.setPreviewExtentMs("2500");
    if (!previewIndependent || !invalidExtentKept || viewer.simulationHorizonMs() != 2500) {
        std::cerr << "Preview extent did not follow its own setting independently of Search end\n";
        return 1;
    }
    controller.setPreviewExtentMs(savedPreviewExtent);
    controller.setSimulationHorizonMs(savedPreviewHorizon);
#if defined(Q_OS_LINUX)
    const bool nativeBrowseDialogsValid =
            forevertas::app::ActiveSystemFileDialogBackend() ==
            forevertas::app::SystemFileDialogBackend::XdgDesktopPortal;
#elif defined(Q_OS_WIN)
    const bool nativeBrowseDialogsValid =
            forevertas::app::ActiveSystemFileDialogBackend() ==
            forevertas::app::SystemFileDialogBackend::WindowsIFileDialog;
#else
    const bool nativeBrowseDialogsValid = false;
#endif
    if (qEnvironmentVariableIsSet("FOREVERTAS_PASS_UI_ONLY"))
        controller.setAutoRestartTimeEnabled(true);
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    QQmlApplicationEngine engine;
    QObject::connect(
            &engine,
            &QQmlApplicationEngine::warnings,
            [](const QList<QQmlError> &warnings) {
                for (const QQmlError &warning : warnings) {
                    std::cerr << warning.toString().toStdString() << '\n';
                }
            });
    engine.setInitialProperties({
            {QStringLiteral("tabs"), QVariant::fromValue(testTabs.object())}});

    int exitCode = 1;
    bool completed = false;
    bool verificationScheduled = false;
    bool editorStructure = false;
    bool manualActionKeysValid = false;
    bool cameraShortcutKeysValid = false;
    bool freeCameraManualRoutingValid = false;
    bool selectedCarRenderingValid = false;
    QObject::connect(
            &engine,
            &QQmlApplicationEngine::objectCreationFailed,
            &application,
            [&]() {
                completed = true;
                application.quit();
            },
            Qt::QueuedConnection);

    const QUrl mainQml = QUrl::fromLocalFile(
            QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/Main.qml"));
    if (qEnvironmentVariableIsSet("FOREVERTAS_LAYOUT_AUDIT")) auditPreviousHandler = qInstallMessageHandler(AuditMessages);
    engine.load(mainQml);
    if (engine.rootObjects().isEmpty()) {
        std::cerr << "failed to create Main.qml\n";
        return 1;
    }
    QObject *const root = engine.rootObjects().front();
    QObject *const settingsPanel =
            root->findChild<QObject *>(QStringLiteral("settingsPanel"));
    QObject *const whiteboardImportDialog =
            root->findChild<QObject *>(
                    QStringLiteral("whiteboardImportDialog"));
    QObject *const whiteboardExportDialog =
            root->findChild<QObject *>(
                    QStringLiteral("whiteboardExportDialog"));
    QObject *const whiteboardImageExportDialog =
            root->findChild<QObject *>(
                    QStringLiteral("whiteboardImageExportDialog"));
    const auto usesNativeFileDialog =
            [](const QObject *dialog) {
                return dialog != nullptr &&
                       (dialog->property("options").toInt() &
                        static_cast<int>(
                                QFileDialog::DontUseNativeDialog)) == 0;
            };
    const bool nativeFileDialogsValid =
            nativeBrowseDialogsValid &&
            usesNativeFileDialog(whiteboardImportDialog) &&
            usesNativeFileDialog(whiteboardExportDialog) &&
            usesNativeFileDialog(whiteboardImageExportDialog);
    QObject *const initialPlaybackDock =
            root->findChild<QObject *>(QStringLiteral("playbackDock"));
    QObject *const initialStartButton =
            root->findChild<QObject *>(QStringLiteral("startSearchButton"));
    QObject *const initialJumpStartButton =
            root->findChild<QObject *>(QStringLiteral("jumpStartButton"));
    QObject *const initialJumpStartIcon =
            root->findChild<QObject *>(
                    QStringLiteral("jumpStartTransportIcon"));
    QObject *const initialRaceTimeline =
            root->findChild<QObject *>(QStringLiteral("raceTimeline"));
    QList<QObject *> themedControls;
    QStringList unthemedControlTypes;
    for (QObject *const object : root->findChildren<QObject *>()) {
        if (object->property("themedControl").toBool()) {
            themedControls.append(object);
            continue;
        }
        const QByteArray className = object->metaObject()->className();
        const bool concreteButtonLike =
                className.contains("Button") ||
                className.contains("CheckBox") ||
                className.contains("Switch") ||
                className.contains("Slider") ||
                className.contains("ComboBox") ||
                className.contains("ItemDelegate") ||
                className.contains("MenuItem");
        if (concreteButtonLike &&
            !className.contains("IndicatorButton") &&
            object->property("pressed").isValid() &&
            object->property("hovered").isValid()) {
            unthemedControlTypes.append(
                    QString::fromUtf8(className) + QLatin1Char(':') +
                    object->objectName());
        }
    }
    // One look only: dark glass. Disabled controls are faint washes over
    // the glass; panels from the old overlays carry no fill of their own.
    const auto argb = [](const QVariant &value) {
        return value.value<QColor>().name(QColor::HexArgb).toStdString();
    };
    // QML colours go through 16-bit channels: allow one step of rounding.
    const auto near = [](const QVariant &value, const QColor &expected) {
        const QColor color = value.value<QColor>();
        return std::abs(color.red() - expected.red()) <= 1 &&
               std::abs(color.green() - expected.green()) <= 1 &&
               std::abs(color.blue() - expected.blue()) <= 1 &&
               std::abs(color.alpha() - expected.alpha()) <= 1;
    };
    const std::string disabledButton =
            initialStartButton != nullptr
            ? argb(initialStartButton->property("effectiveBackgroundColor"))
            : std::string();
    const std::string disabledButtonBorder =
            initialStartButton != nullptr
            ? argb(initialStartButton->property("effectiveBorderColor"))
            : std::string();
    const std::string playbackDockColor =
            initialPlaybackDock != nullptr
            ? argb(initialPlaybackDock->property("color"))
            : std::string();
    const QColor disabledTransportIcon =
            FirstDescendantColor(initialJumpStartIcon);
    const bool completeControlAudit =
            themedControls.size() >= 20 &&
            unthemedControlTypes.isEmpty() &&
            initialStartButton != nullptr &&
            !initialStartButton->property("enabled").toBool() &&
            near(initialStartButton->property("effectiveBackgroundColor"),
                 QColor(255, 255, 255, 8)) &&
            near(initialStartButton->property("effectiveBorderColor"),
                 QColor(255, 255, 255, 26)) &&
            initialPlaybackDock != nullptr &&
            initialPlaybackDock->property("color").value<QColor>().alpha() == 0 &&
            initialJumpStartButton != nullptr &&
            !initialJumpStartButton->property("enabled").toBool() &&
            disabledTransportIcon == QColor(QStringLiteral("#9ea69f")) &&
            initialRaceTimeline != nullptr &&
            !initialRaceTimeline->property("darkMode").isValid();
    const bool glassShellValid =
            nativeFileDialogsValid &&
            root->property("color").value<QColor>() ==
                    QColor(QStringLiteral("#0f1311")) &&
            settingsPanel != nullptr &&
            settingsPanel->property("color").value<QColor>().alpha() == 0 &&
            application.palette().color(QPalette::Text) ==
                    QColor(QStringLiteral("#f0f3ef")) &&
            application.palette().color(
                    QPalette::Disabled, QPalette::Text) ==
                    QColor(QStringLiteral("#9ea69f")) &&
            controller.metaObject()->indexOfProperty("darkMode") < 0;
    // A switch on its own, to walk through focus, hover and pressed.
    QQmlComponent switchProbeComponent(&engine);
    switchProbeComponent.setData(R"QML(
        import QtQuick
        ThemedSwitch { objectName: "switchProbe"; text: "Probe" }
    )QML", QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/SwitchProbe.qml")));
    std::unique_ptr<QObject> switchProbe(switchProbeComponent.create());
    auto *const switchProbeItem = qobject_cast<QQuickItem *>(switchProbe.get());
    if (switchProbeItem != nullptr) {
        switchProbeItem->setParentItem(
                qobject_cast<QQuickWindow *>(root)->contentItem());
    }
    const auto exerciseControlStates =
            [&](QQuickItem *item) {
                if (item == nullptr) {
                    return false;
                }
                QMetaObject::invokeMethod(item, "forceActiveFocus");
                QCoreApplication::processEvents();
                const bool focusState =
                        item->property("activeFocus").toBool() &&
                        item->property("effectiveBorderColor")
                                        .value<QColor>() ==
                                QColor(QStringLiteral("#73d59d"));
                const QPointF scenePosition = item->mapToScene(
                        QPointF(item->width() * 0.5,
                                item->height() * 0.5));
                QHoverEvent hover(
                        QEvent::HoverEnter,
                        scenePosition,
                        scenePosition,
                        QPointF(-1, -1));
                QCoreApplication::sendEvent(item, &hover);
                QCoreApplication::processEvents();
                const bool hoverState =
                        item->property("hovered").toBool() &&
                        near(item->property("effectiveTrackColor"),
                             QColor(255, 255, 255, 33));
                const bool downWritable =
                        item->setProperty("down", true);
                QCoreApplication::processEvents();
                const bool pressedState =
                        item->property("down").toBool() &&
                        near(item->property("effectiveTrackColor"),
                             QColor(255, 255, 255, 10));
                item->setProperty("down", false);
                QCoreApplication::processEvents();
                return focusState && hoverState && downWritable &&
                        pressedState;
            };
    const bool interactiveControlStates =
            exerciseControlStates(switchProbeItem);
    switchProbe.reset();
    if (!completeControlAudit || !interactiveControlStates ||
        !glassShellValid) {
        std::cerr << "glass theme did not cover the complete UI shell"
                  << " (settings=" << (settingsPanel != nullptr)
                  << ", window="
                  << root->property("color")
                             .value<QColor>()
                             .name()
                             .toStdString()
                  << ", themed-controls=" << themedControls.size()
                  << ", interactive-states="
                  << interactiveControlStates
                  << ", native-dialogs="
                  << nativeFileDialogsValid
                  << ", unthemed="
                  << unthemedControlTypes.join(QLatin1Char(','))
                             .toStdString()
                  << ", disabled-button=" << disabledButton
                  << "/" << disabledButtonBorder
                  << ", playback=" << playbackDockColor
                  << ", disabled-icon="
                  << disabledTransportIcon.name().toStdString()
                  << ")\n";
        return 1;
    }

    auto *const initialGlobalScript =
            qobject_cast<QQuickItem *>(
                    root->findChild<QObject *>(
                            QStringLiteral("baseInputScriptSection")));
    auto *const initialAppearanceControls =
            qobject_cast<QQuickItem *>(
                    root->findChild<QObject *>(
                            QStringLiteral("appearanceControls")));
    // Map source, packs folder, extraction and gamepad live in File.
    QObject *const openMapMenuItem =
            root->findChild<QObject *>(QStringLiteral("openMapMenuItem"));
    QObject *const packsFolderMenuItem =
            root->findChild<QObject *>(QStringLiteral("packsFolderMenuItem"));
    QObject *const extractInputsMenuItem =
            root->findChild<QObject *>(QStringLiteral("extractInputsMenuItem"));
    QObject *const gamepadMenuItem =
            root->findChild<QObject *>(QStringLiteral("preferencesMenuItem"));
    QObject *const dockSpace =
            root->findChild<QObject *>(QStringLiteral("dockSpace"));
    QObject *const dockLayout =
            dockSpace != nullptr
            ? dockSpace->property("layout").value<QObject *>()
            : nullptr;
    // Base, Target, Passes and Search are dock panels (once Bruteforce's
    // tabs): a page is shown by making it its group's current panel.
    const QStringList pageIds{QStringLiteral("base"), QStringLiteral("target"),
                              QStringLiteral("passes"), QStringLiteral("search"),
                              QStringLiteral("triggers"), QStringLiteral("conditions")};
    const auto pagePanel = [&](int page) {
        return qobject_cast<QQuickItem *>(root->findChild<QObject *>(pageIds.value(page) + "Panel"));
    };
    const auto pageCount = [&]() {
        int count = 0;
        for (int page = 0; page < pageIds.size(); ++page) count += pagePanel(page) != nullptr;
        return count;
    };
    const auto selectPage = [&](int page) {
        if (dockLayout == nullptr) return;
        QString group;
        QMetaObject::invokeMethod(dockLayout, "groupOf", Q_RETURN_ARG(QString, group),
                                  Q_ARG(QString, pageIds.value(page)));
        QMetaObject::invokeMethod(dockLayout, "setCurrent", Q_ARG(QString, group),
                                  Q_ARG(QString, pageIds.value(page)));
        QCoreApplication::processEvents();
    };
    const auto currentPage = [&]() {
        for (int page = 0; page < pageIds.size(); ++page) {
            if (pagePanel(page) != nullptr && pagePanel(page)->property("onTop").toBool()) return page;
        }
        return -1;
    };
    // The scroll of the page shown (Base, Target, Passes or Search).
    const auto pageScroll = [&]() -> QObject * {
        const int page = currentPage();
        return page < 0 ? nullptr
                        : root->findChild<QObject *>(pageIds.value(page) + "Scroll");
    };
    auto *const initialBruteforceContent = pagePanel(0);
    // Code's shell is in the dock from the outset; its editor is constructed
    // on actual presentation, not merely because the application started.
    auto *initialDebuggerContent = static_cast<QQuickItem *>(nullptr);
    const bool codeDormant = !root->findChild<QObject *>(QStringLiteral("simulationDebuggerPanel"));
    bool stablePassTabs = pageCount() == 6 &&
            pageCount() == 6;
    if (pageCount() == 6) {
        const int initialCount = pageCount();
        controller.addModifierPass(QStringLiteral("random-steering"));
        QCoreApplication::processEvents();
        stablePassTabs &= pageCount() ==
                initialCount;
        controller.removeModifierPass(controller.modifierPasses().size() - 1);
        QCoreApplication::processEvents();
        stablePassTabs &= pageCount() ==
                initialCount;
    }
    QObject *const passEditor = root->findChild<QObject *>(
            QStringLiteral("modifierComposition"));
    const bool passManagementOnly =
            qEnvironmentVariableIsSet("FOREVERTAS_PASS_UI_ONLY");
    bool passManagementValid = passEditor != nullptr && stablePassTabs;
    {
        // View > Show viewer: hides the race view; the inputs and settings
        // panels stay where they are.
        auto *viewport = root->findChild<QQuickItem *>(QStringLiteral("raceViewport"));
        auto *settings = root->findChild<QQuickItem *>(QStringLiteral("settingsPanel"));
        auto *inputs = root->findChild<QQuickItem *>(QStringLiteral("inputsPanel"));
        auto *show = root->findChild<QObject *>(QStringLiteral("showViewerMenuItem"));
        const auto settleLayout = []() {
            QEventLoop loop;
            QTimer::singleShot(600, &loop, &QEventLoop::quit);
            loop.exec();
        };
        settleLayout();
        const double settingsWidth = settings ? settings->width() : 0;
        const QString script = controller.baseInputScript();
        bool visibilityValid = viewport && settings && inputs && show &&
                viewport->isVisible() && inputs->isVisible();
        if (visibilityValid) {
            QMetaObject::invokeMethod(show, "triggered");
            settleLayout();
            visibilityValid &= !forevertas::app::AppPreferences::Instance().viewerVisible() && !viewport->isVisible() &&
                    inputs->isVisible() && settings->isVisible() &&
                    std::abs(settings->width() - settingsWidth) < 1;
            QMetaObject::invokeMethod(show, "triggered");
            settleLayout();
            visibilityValid &= forevertas::app::AppPreferences::Instance().viewerVisible() && viewport->isVisible() &&
                    inputs->isVisible() &&
                    std::abs(settings->width() - settingsWidth) < 1 &&
                    controller.baseInputScript() == script;
        }
        passManagementValid &= PassCheck(668, visibilityValid);
        if (!visibilityValid) std::cerr << "viewer hide/show or panel restoration failed\n";
    }
    if (passManagementValid && passManagementOnly) {
        const auto settle = []() {
            QCoreApplication::processEvents();
            QCoreApplication::processEvents();
        };
        // the autorestart ticks follow the tab's, and set them
        QObject *timeTick = root->findChild<QObject *>(QStringLiteral("autoRestartTimeCheckBox"));
        QObject *attemptsTick = root->findChild<QObject *>(QStringLiteral("autoRestartAttemptsCheckBox"));
        QObject *attemptsField = root->findChild<QObject *>(QStringLiteral("autoRestartAttemptsField"));
        if (timeTick && attemptsTick && attemptsField) {
            settle();
            passManagementValid &= PassCheck(680, timeTick->property("checked").toBool() &&
                    !attemptsTick->property("checked").toBool() && !attemptsField->property("enabled").toBool());
            QQmlExpression untick(QQmlEngine::contextForObject(timeTick), timeTick,
                                  QStringLiteral("toggle(); toggled()"));
            untick.evaluate();
            passManagementValid &= PassCheck(684, !untick.hasError() && !controller.autoRestartTimeEnabled() &&
                                                  !controller.autoRestarts());
            controller.setAutoRestartAttemptsEnabled(true);
            settle();
            passManagementValid &= PassCheck(688, attemptsTick->property("checked").toBool() &&
                                                  attemptsField->property("enabled").toBool());
            controller.setAutoRestartAttemptsEnabled(false);
        } else {
            passManagementValid = false;
        }
        if (!passManagementValid)
            std::cerr << "autorestart selector/model synchronization regression\n";
        // the Setups window: the tab's own settings and Start wait while it is
        // open, the race view follows the setup's target, a part is edited
        // with the window's own editor and saved to the setup
        {
            auto *const setups = qobject_cast<forevertas::app::SetupLibrary *>(testTabs.tabs().setups());
            QObject *const dialog = root->findChild<QObject *>(QStringLiteral("setupsDialog"));
            QMetaObject::invokeMethod(dialog, "open");
            settle();
            const QString made = setups->createFromTab(0, QStringLiteral("Smoke setup"));
            QMetaObject::invokeMethod(dialog, "choose", Q_ARG(QVariant, made));
            settle();
            // the panels' covers: each panel under one waits (disabled)
            int coverCount = 0;
            bool covered = true;
            std::function<void(QQuickItem *)> covers = [&](QQuickItem *item) {
                if (item->objectName() == QStringLiteral("setupsEditingCover")) {
                    ++coverCount;
                    covered &= item->parentItem() != nullptr && !item->parentItem()->isEnabled();
                }
                for (QQuickItem *child : item->childItems()) covers(child);
            };
            covers(qobject_cast<QQuickWindow *>(root)->contentItem());
            covered &= coverCount == 4;
            QObject *const start = root->findChild<QObject *>(QStringLiteral("startSearchButton"));
            const bool editing = root->property("setupsEditing").toBool() && setups->editable() &&
                    setups->editingId() == made;
            const bool startWaits = start != nullptr && !start->property("enabled").toBool();
            const bool followed = root->property("targetController").value<QObject *>() == setups->editor();
            if (!editing || !covered || !startWaits || !followed)
                std::cerr << "setups window: editing=" << editing << " covered=" << covered << " (" << coverCount
                          << " covers) startWaits="
                          << startWaits << " targetFollows=" << followed << '\n';
            passManagementValid &= PassCheck(699, editing && covered && startWaits && followed);
            auto *const popupItem = qobject_cast<QQuickItem *>(dialog->property("contentItem").value<QObject *>());
            // a part's editor is on its page: the Conditions page (passes, target, conditions, ...)
            dialog->setProperty("pageIndex", 2);
            settle();
            QQuickItem *const conditions = popupItem ? FindVisualItem(popupItem, QStringLiteral("conditionScriptTextArea")) : nullptr;
            passManagementValid &= PassCheck(700, conditions != nullptr);
            if (conditions != nullptr) {
                conditions->setProperty("text", QStringLiteral("car.cps >= 1\ncar.cps < 9"));
                const auto summary = [&] {
                    for (const QVariant &row : setups->setups())
                        if (row.toMap().value(QStringLiteral("id")) == made)
                            return row.toMap().value(QStringLiteral("summaries")).toMap().value(QStringLiteral("conditions")).toString();
                    return QString();
                };
                passManagementValid &= PassCheck(701, WaitUntil([&] { settle(); return summary() == QStringLiteral("2 lines"); }, 3000) &&
                        controller.conditionScript() != QStringLiteral("car.cps >= 1\ncar.cps < 9"));
            }
            // closed by its Close button
            QObject *const closeButton = root->findChild<QObject *>(QStringLiteral("closeSetupsButton"));
            passManagementValid &= PassCheck(703, closeButton != nullptr && closeButton->property("visible").toBool() &&
                    QMetaObject::invokeMethod(closeButton, "clicked"));
            settle();
            // the page's editor goes with the window (deleted later, as the event loop does)
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            settle();
            passManagementValid &= PassCheck(702, !root->property("setupsEditing").toBool() && setups->editor() == nullptr &&
                    start->property("enabled").toBool() == controller.canStart());
            setups->remove(made);
        }
        const auto click = [&](const char *name) {
            QObject *button = root->findChild<QObject *>(
                    QString::fromLatin1(name));
            const bool invoked = button != nullptr &&
                    button->property("enabled").toBool() &&
                    QMetaObject::invokeMethod(button, "clicked");
            settle();
            return invoked;
        };
        QObject *cameraViewport = root->findChild<QObject *>(QStringLiteral("raceViewport"));
        QObject *rasterCamera = root->findChild<QObject *>(QStringLiteral("viewCamera"));
        QObject *rtCamera = root->findChild<QObject *>(QStringLiteral("throughBlocksCamera"));
        if (cameraViewport && rasterCamera && rtCamera) {
            for (const auto &[method, kind, axis] : {
                 std::tuple{"beginCustomInteraction", "custom-depth", "0"},
                 {"beginCustomInteraction", "custom-vertex", "0"}}) {
                for (bool locked : {false, true}) {
                    forevertas::app::AppPreferences::Instance().setTargetMouseEditingLocked(locked);
                    QVariant began;
                    QMetaObject::invokeMethod(cameraViewport, method,
                            Q_RETURN_ARG(QVariant, began), Q_ARG(QVariant, kind),
                            Q_ARG(QVariant, axis), Q_ARG(QVariant, 0), Q_ARG(QVariant, 0));
                    passManagementValid &= PassCheck(729, began.toBool() == !locked);
                    for (const char *scene : {"rasterCuboidEditorScene", "rasterCustomVolumeEditorScene",
                                             "rasterPoseTargetEditorScene", "throughCuboidEditorScene",
                                             "throughCustomVolumeEditorScene", "throughPoseTargetEditorScene"}) {
                        QObject *editor = root->findChild<QObject *>(QString::fromLatin1(scene));
                        passManagementValid &= PassCheck(734, editor && editor->property("interactive").toBool() == !locked);
                    }
                }
            }
            forevertas::app::AppPreferences::Instance().setTargetMouseEditingLocked(false);
            const double distance = cameraViewport->property("orbitDistance").toDouble();
            QMetaObject::invokeMethod(cameraViewport, "enableOrbitalCamera");
            QVariant zoomed;
            QMetaObject::invokeMethod(cameraViewport, "zoomOrbit",
                    Q_RETURN_ARG(QVariant, zoomed), Q_ARG(QVariant, QVariant(120.0)));
            passManagementValid &= PassCheck(744, zoomed.toBool() &&
                    cameraViewport->property("orbitDistance").toDouble() < distance);
            QMetaObject::invokeMethod(cameraViewport, "enableFreeCamera");
            settle();
            const double freeDistance = cameraViewport->property("orbitDistance").toDouble();
            const QVariant freePosition = cameraViewport->property("freeCameraPosition");
            const double rasterNear = rasterCamera->property("clipNear").toDouble();
            const double rtNear = rtCamera->property("clipNear").toDouble();
            const double rasterFar = rasterCamera->property("clipFar").toDouble();
            const double rtFar = rtCamera->property("clipFar").toDouble();
            // (the free camera: the wheel changes its field of view, the camera stays where it is)
            const double fieldOfView = cameraViewport->property("freeCameraFieldOfView").toDouble();
            QMetaObject::invokeMethod(cameraViewport, "zoomOrbit",
                    Q_RETURN_ARG(QVariant, zoomed), Q_ARG(QVariant, QVariant(-240.0)));
            passManagementValid &= PassCheck(756, zoomed.toBool() &&
                    cameraViewport->property("freeCameraFieldOfView").toDouble() > fieldOfView &&
                    cameraViewport->property("orbitDistance").toDouble() == freeDistance &&
                    cameraViewport->property("freeCameraPosition") == freePosition);
            cameraViewport->setProperty("freeCameraFieldOfView", fieldOfView);
            cameraViewport->setProperty("orbitDistance", 999.0);
            settle();
            passManagementValid &= PassCheck(761, rasterCamera->property("clipDistance").toDouble() == 0.0 &&
                    rasterCamera->property("clipNear").toDouble() == rasterNear &&
                    rtCamera->property("clipNear").toDouble() == rtNear &&
                    rasterCamera->property("clipFar").toDouble() == rasterFar &&
                    rtCamera->property("clipFar").toDouble() == rtFar);
            cameraViewport->setProperty("orbitDistance", distance);
            QMetaObject::invokeMethod(cameraViewport, "resetCameraFocus");
        } else {
            passManagementValid = false;
        }
        QObject *conditionEditor = root->findChild<QObject *>(
                QStringLiteral("conditionScriptTextArea"));
        QObject *emptyConditions = root->findChild<QObject *>(
                QStringLiteral("emptyConditionsStatus"));
        selectPage(5);   // the Conditions panel
        if (conditionEditor && emptyConditions) {
            {
                conditionEditor->setProperty("enabled", false);
                settle();
                passManagementValid &= PassCheck(780, conditionEditor->property("placeholderText")
                        .toString().isEmpty() &&
                        conditionEditor->property("text").toString().isEmpty() &&
                        controller.conditionScript().isEmpty() &&
                        emptyConditions->property("visible").toBool());
                conditionEditor->setProperty("text", QStringLiteral("car.speed > 0"));
                settle();
                passManagementValid &= PassCheck(787, !emptyConditions->property("visible").toBool() &&
                        controller.conditionScript() == QStringLiteral("car.speed > 0"));
                conditionEditor->setProperty("text", QString{});
                conditionEditor->setProperty("enabled", true);
                settle();
                passManagementValid &= PassCheck(792, !emptyConditions->property("visible").toBool() &&
                        conditionEditor->property("placeholderText").toString() ==
                                QStringLiteral("No conditions"));
            }
            QObject *reference = root->findChild<QObject *>(QStringLiteral("conditionReference"));
            auto *filter = reference ? reference->findChild<QObject *>(QStringLiteral("conditionReferenceFilter")) : nullptr;
            if (reference && filter) {
                const auto check = [&](const QString &expression, const char *detail) {
                    QQmlExpression evaluated(QQmlEngine::contextForObject(reference), reference, expression);
                    const bool valid = evaluated.evaluate().toBool() && !evaluated.hasError();
                    if (!valid) std::cerr << "condition reference: " << detail << '\n';
                    passManagementValid &= PassCheck(803, valid);
                };
                settle();
                passManagementValid &= PassCheck(806, filter->property("visible").toBool());
                check(QStringLiteral("rows.some(r => r.label === 'car' && r.branch && !r.entry) && "
                                     "!rows.some(r => r.label.indexOf('.') >= 0) && "
                                     // (functions, which insert a call, have no branch to go in)
                                     "rows.filter(r => r.branch || r.entry.insertion.indexOf('(') < 0).length <= 8"),
                      "top level is not a compact list of branches");
                conditionEditor->setProperty("text", QStringLiteral("car.spe > 0"));
                conditionEditor->setProperty("cursorPosition", 7);
                QMetaObject::invokeMethod(reference, "complete");
                check(QStringLiteral("currentPath === 'car' && rows[0].label === 'speed' && (activate(rows[0]), true)"),
                      "Ctrl+Space completion did not pick car.speed first");
                passManagementValid &= PassCheck(815, controller.conditionScript() == QStringLiteral("car.speed > 0"));
                conditionEditor->setProperty("cursorPosition", 7);
                QMetaObject::invokeMethod(reference, "complete");
                check(QStringLiteral("rows[0].label === 'speed' && (activate(rows[0]), true)"),
                      "completion inside a word did not replace the whole word");
                passManagementValid &= PassCheck(820, controller.conditionScript() == QStringLiteral("car.speed > 0"));
                QMetaObject::invokeMethod(conditionEditor, "forceActiveFocus");
                conditionEditor->setProperty("text", QStringLiteral("car.wheels.fr"));
                conditionEditor->setProperty("cursorPosition", 13);
                settle();
                passManagementValid &= PassCheck(825, conditionEditor->property("activeFocus").toBool() &&
                        filter->property("text").toString() == QStringLiteral("car.wheels.fr"));
                check(QStringLiteral("currentPath === 'car.wheels' && rows.length === 2 && "
                                     "rows.every(r => r.branch && r.label.startsWith('front'))"),
                      "search did not follow the word typed in the editor");
                check(QStringLiteral("(openPath('car.wheels.frontleft'), currentPath === 'car.wheels.frontleft') && "
                                     "crumbs.length === 3 && rows.some(r => r.label === 'groundcontact') && "
                                     "(activate(rows.find(r => r.label === 'groundcontact')), true)"),
                      "drilling into a branch did not list only its children");
                passManagementValid &= PassCheck(834, controller.conditionScript() ==
                        QStringLiteral("car.wheels.frontleft.groundcontact"));
                const auto captureReference = [&](const char *name) {
                    const QString directory = qEnvironmentVariable("FOREVERTAS_CONDITION_UI_CAPTURE_DIR");
                    auto *const item = qobject_cast<QQuickItem *>(reference);
                    if (directory.isEmpty() || item == nullptr) return;
                    SettleQuickLayout();
                    const auto grab = item->grabToImage();
                    passManagementValid &= PassCheck(842, grab && WaitUntil([&]() { return !grab->image().isNull(); }, 5000) &&
                            grab->image().save(directory + QLatin1Char('/') + QLatin1String(name)));
                };
                captureReference("condition-reference-branch.png");
                filter->setProperty("text", QString{});
                captureReference("condition-reference-top.png");
                filter->setProperty("text", QStringLiteral("car.x"));
                check(QStringLiteral("rows.length === 1 && rows[0].aliasOf === 'car.position.x'"),
                      "an alias was not offered in its branch");
                filter->setProperty("text", QStringLiteral("car.vel."));
                check(QStringLiteral("currentPath === 'car.velocity' && rows.some(r => r.label === 'x')"),
                      "an alias did not open its branch");
                filter->setProperty("text", QStringLiteral("localspeed"));
                check(QStringLiteral("rows.length === 2 && rows.every(r => r.label.endsWith('.localspeed'))"),
                      "a search without a direct match did not offer deeper matches");
                filter->setProperty("text", QStringLiteral("last"));
                check(QStringLiteral("rows.filter(r => r.path.startsWith('last_improvement')).length === 1 && "
                                     "rows.some(r => r.path === 'last_improvement' && r.branch && !r.entry)"),
                      "the accepted car should have one expandable reference entry");
                const QString lastCondition = QStringLiteral("car.localspeed > LAST_IMPROVEMENT.localspeed");
                conditionEditor->setProperty("text", lastCondition);
                conditionEditor->setProperty("cursorPosition", lastCondition.size());
                filter->setProperty("text", QStringLiteral("LAST_IMPROVEMENT.localspeed"));
                check(QStringLiteral("currentPath === 'last_improvement' && rows.length === 1 && "
                                     "rows[0].entry.name === 'last_improvement.localspeed' && "
                                     "(activate(rows[0]), true)"),
                      "explicit last-improvement search did not complete the exact property");
                passManagementValid &= PassCheck(1101, controller.conditionScript() ==
                        QStringLiteral("car.localspeed > last_improvement.localspeed"));
                filter->setProperty("text", QStringLiteral("car.nothing.x"));
                check(QStringLiteral("rows.length === 0 && !found"),
                      "an unknown branch was not reported");
                const QString originalTarget = controller.evaluationTargetId();
                controller.setEvaluationTargetId(QStringLiteral("point-target"));
                filter->setProperty("text", QString{});
                check(QStringLiteral("entries.some(e => e.name === 'iterations') && entries.some(e => e.name === 'variable') && "
                                     "rows.some(r => r.label === 'iterations') && rows.some(r => r.label === 'variable')"),
                      "condition-only entries are missing");
                reference->setProperty("customTarget", true);
                check(QStringLiteral("!entries.some(e => e.conditionsOnly) && entries.some(e => e.name === 'car.speed') && "
                                     "!rows.some(r => r.label === 'iterations')"),
                      "custom targets offer condition-only entries");
                reference->setProperty("customTarget", false);
                conditionEditor->setProperty("text", QString{});
                filter->setProperty("text", QString{});
                controller.setEvaluationTargetId(originalTarget);
                auto *const inspector = root->findChild<QObject *>(QStringLiteral("graphicsInspector"));
                auto *const targetLock = qobject_cast<QQuickItem *>(
                        root->findChild<QObject *>(QStringLiteral("targetMouseEditingLock")));
                bool lockOnlyOnTargets = inspector != nullptr && targetLock != nullptr;
                const QVariant originalTab = inspector ? inspector->property("currentTab") : QVariant{};
                for (int tab = 0; lockOnlyOnTargets && tab < 3; ++tab) {
                    inspector->setProperty("currentTab", tab);
                    settle();
                    lockOnlyOnTargets &= targetLock->isVisible() == (tab == 2);
                }
                if (inspector) inspector->setProperty("currentTab", originalTab);
                if (!lockOnlyOnTargets) std::cerr << "target drag lock is not limited to the Targets tab\n";
                passManagementValid &= PassCheck(886, lockOnlyOnTargets);
                auto *const resultsPanel = qobject_cast<QQuickItem *>(
                        root->findChild<QObject *>(QStringLiteral("searchInputs")));
                // History is a panel of its own, Results the current best only
                auto *const historyPanel = qobject_cast<QQuickItem *>(
                        root->findChild<QObject *>(QStringLiteral("historyPanel")));
                const bool historyInsideTab = resultsPanel != nullptr && historyPanel != nullptr &&
                        root->findChild<QObject *>(QStringLiteral("bestInputsSourceTabs")) == nullptr &&
                        root->findChild<QObject *>(QStringLiteral("tasesPanel")) != nullptr;
                if (!historyInsideTab) std::cerr << "History and TASes are not panels of their own\n";
                passManagementValid &= PassCheck(896, historyInsideTab);
            } else {
                passManagementValid = false;
            }
        } else {
            passManagementValid = false;
        }
        const auto add = [&](const char *id) {
            const bool invoked = QMetaObject::invokeMethod(
                    passEditor, "addPass",
                    Q_ARG(QVariant, QVariant(QString::fromLatin1(id))));
            settle();
            return invoked;
        };
        const auto selected = [&]() {
            return passEditor->property("activePassIndex").toInt();
        };
        const auto capture = [&](const QString &name) {
            const QString directory = qEnvironmentVariable(
                    "FOREVERTAS_PASS_UI_CAPTURE_DIR");
            if (directory.isEmpty()) return true;
            auto *window = qobject_cast<QQuickWindow *>(root);
            auto *scroll = pageScroll();
            auto *section = root->findChild<QQuickItem *>(
                    QStringLiteral("modifierSection"));
            if (!window || !scroll || !section) return false;
            auto *content = scroll->property("contentItem").value<QObject *>();
            if (!content || !QDir().mkpath(directory)) return false;
            content->setProperty("contentY", 0.0);
            QEventLoop loop;
            QTimer::singleShot(150, &loop, &QEventLoop::quit);
            loop.exec();
            return window->grabWindow().save(directory + "/" + name + ".png");
        };
        // Deleting a pass asks first: Cancel keeps it, Delete deletes it.
        bool deleteConfirmCaptured = false;
        const auto removePass = [&]() {
            const int before = controller.modifierPasses().size();
            const bool cancelled = click("modifierPassRemove") && click("cancelDeletePassButton") &&
                    controller.modifierPasses().size() == before;
            if (!cancelled || !click("modifierPassRemove")) return false;
            if (!deleteConfirmCaptured) {
                deleteConfirmCaptured = true;
                if (!capture(QStringLiteral("02b-delete-pass"))) return false;
            }
            return click("confirmDeletePassButton") && controller.modifierPasses().size() == before - 1;
        };
        selectPage(2);
        settle();
        passManagementValid &= PassCheck(945, click("addModifierButton"));
        QObject *const addMenu = root->findChild<QObject *>(
                QStringLiteral("addModifierMenu"));
        passManagementValid &= PassCheck(948, addMenu != nullptr &&
                addMenu->property("count").toInt() ==
                        controller.modifierOptions().size());
        if (addMenu) QMetaObject::invokeMethod(addMenu, "close");
        passManagementValid &= PassCheck(952, add("random-steering") && selected() == 1);
        QObject *const editHistoryForPass = root->findChild<QObject *>(
                QStringLiteral("editHistory"));
        passManagementValid &= PassCheck(955, editHistoryForPass &&
                QMetaObject::invokeMethod(editHistoryForPass, "reset"));
        QObject *const enabledToggle = FindVisualChild(
                qobject_cast<QQuickItem *>(FindVisualChild(
                        qobject_cast<QQuickItem *>(passEditor), QStringLiteral("modifierPass1"))),
                QStringLiteral("modifierPassEnabled1"));
        if (enabledToggle) {
            QQmlExpression toggle(QQmlEngine::contextForObject(enabledToggle),
                                  enabledToggle, QStringLiteral("checked = false; toggled()"));
            toggle.evaluate();
            passManagementValid &= PassCheck(965, !toggle.hasError());
        } else {
            passManagementValid = false;
        }
        settle();
        passManagementValid &= PassCheck(970, !controller.modifierPasses().at(1).toMap()
                .value("enabled").toBool());
        passManagementValid &= PassCheck(972, editHistoryForPass &&
                QMetaObject::invokeMethod(editHistoryForPass, "undo"));
        settle();
        passManagementValid &= PassCheck(975, controller.modifierPasses().at(1).toMap()
                .value("enabled").toBool());
        passManagementValid &= PassCheck(977, editHistoryForPass &&
                QMetaObject::invokeMethod(editHistoryForPass, "redo"));
        settle();
        passManagementValid &= PassCheck(980, !controller.modifierPasses().at(1).toMap()
                .value("enabled").toBool());
        if (!passManagementValid)
            std::cerr << "modifier enable/undo/redo regression\n";
        passEditor->setProperty("activePassIndex", 1);
        controller.setModifierPassSetting(
                1, QStringLiteral("minTimeMs"), QStringLiteral("1230"));
        settle();
        QVariant movedPass = controller.modifierPasses().at(1);
        passManagementValid &= PassCheck(989, capture(QStringLiteral("01-added-pass")));
        passManagementValid &= PassCheck(990, click("modifierPassUp") && selected() == 0 &&
                controller.modifierPasses().at(0) == movedPass);
        QObject *const movedDelegate = passEditor->property("firstRenderedPass")
                .value<QObject *>();
        QObject *const movedSettings = movedDelegate
                ? movedDelegate->property("settingsItem").value<QObject *>()
                : nullptr;
        QJSValue updateMovedSetting = movedSettings
                ? movedSettings->property("updateSetting").value<QJSValue>()
                : QJSValue();
        passManagementValid &= PassCheck(1000, updateMovedSetting.isCallable() &&
                !updateMovedSetting.call({QJSValue(QStringLiteral("minTimeMs")),
                                          QJSValue(QStringLiteral("2340"))}).isError());
        settle();
        movedPass = controller.modifierPasses().at(0);
        passManagementValid &= PassCheck(1005, movedPass.toMap().value(QStringLiteral("settings"))
                .toMap().value(QStringLiteral("minTimeMs")).toString() ==
                        QStringLiteral("2340"));
        if (!passManagementValid)
            std::cerr << "moved pass editing: callable="
                      << updateMovedSetting.isCallable() << ", index="
                      << (movedDelegate ? movedDelegate->property("index").toInt() : -1)
                      << ", minimum=" << movedPass.toMap()
                              .value(QStringLiteral("settings")).toMap()
                              .value(QStringLiteral("minTimeMs")).toString().toStdString()
                      << "\n";
        passManagementValid &= PassCheck(1016, capture(QStringLiteral("02-reordered-pass")));
        passManagementValid &= PassCheck(1017, click("modifierPassDown") && selected() == 1 &&
                controller.modifierPasses().at(1) == movedPass);
        passManagementValid &= PassCheck(1019, add("input-deletion") && selected() == 2);
        passEditor->setProperty("activePassIndex", 1);
        passManagementValid &= PassCheck(1021, removePass() && selected() == 1 &&
                controller.modifierPasses().at(1).toMap()
                        .value(QStringLiteral("id")).toString() ==
                        QStringLiteral("input-deletion"));
        passManagementValid &= PassCheck(1025, removePass() && selected() == 0);
        passManagementValid &= PassCheck(1026, removePass() && selected() == -1 &&
                controller.modifierPasses().isEmpty());
        passManagementValid &= PassCheck(1028, capture(QStringLiteral("03-empty-passes")));
        passManagementValid &= PassCheck(1029, add("random-steering") && selected() == 0 &&
                currentPage() == 2 &&
                pageCount() == 6);
        for (int index = 0; index < 12; ++index)
            passManagementValid &= PassCheck(1033, add("input-deletion"));
        passManagementValid &= PassCheck(1034, selected() == 12 &&
                pageCount() == 6);
        passManagementValid &= PassCheck(1036, capture(QStringLiteral("04-many-passes")));
        const int passWindowWidth = root->property("width").toInt();
        const int passWindowHeight = root->property("height").toInt();
        root->setProperty("width", 1240);
        root->setProperty("height", 580);
        passManagementValid &= PassCheck(1041, capture(QStringLiteral("05-compact-passes")));
        QObject *const passScroll = pageScroll();
        QObject *const passContent = passScroll
                ? passScroll->property("contentItem").value<QObject *>() : nullptr;
        QObject *const passSelector = root->findChild<QObject *>(
                QStringLiteral("modifierPassSelector"));
        if (passContent && passSelector) {
            // each page scrolls on its own and keeps its place while others show
            passContent->setProperty("contentY", 100.0);
            selectPage(3);
            settle();
            QObject *const searchScroll = pageScroll();
            QObject *const searchContent = searchScroll != nullptr && searchScroll != passScroll
                    ? searchScroll->property("contentItem").value<QObject *>() : nullptr;
            passManagementValid &= PassCheck(1055, searchContent != nullptr);
            if (searchContent) searchContent->setProperty("contentY", 50.0);
            selectPage(1);
            settle();
            selectPage(2);
            settle();
            passManagementValid &= PassCheck(1061, selected() == 12 &&
                    passContent->property("contentY").toDouble() == 100.0);
            selectPage(3);
            settle();
            passManagementValid &= PassCheck(1065, searchContent != nullptr &&
                    searchContent->property("contentY").toDouble() == 50.0);
            selectPage(2);
            settle();
            QQmlExpression selectFirst(
                    QQmlEngine::contextForObject(passSelector), passSelector,
                    QStringLiteral("currentIndex = 0; activated(0)"));
            selectFirst.evaluate();
            passManagementValid &= PassCheck(1073, !selectFirst.hasError());
            settle();
            passManagementValid &= PassCheck(1075, selected() == 0 &&
                    passContent->property("contentY").toDouble() == 0.0);
            passManagementValid &= PassCheck(1077, click("modifierPassDown") && selected() == 1 &&
                    passSelector->property("currentIndex").toInt() == 1);
            passManagementValid &= PassCheck(1079, click("modifierPassUp") && selected() == 0 &&
                    passSelector->property("currentIndex").toInt() == 0);
            passManagementValid &= PassCheck(1081, QMetaObject::invokeMethod(
                    passSelector, "activated", Q_ARG(int, 12)));
            settle();
        } else {
            passManagementValid = false;
        }
        passManagementValid &= PassCheck(1087, click("addModifierButton") &&
                capture(QStringLiteral("06-add-menu")));
        if (addMenu) QMetaObject::invokeMethod(addMenu, "close");
        root->setProperty("width", passWindowWidth);
        root->setProperty("height", passWindowHeight);
        settle();
        for (int index = 0; index < 12; ++index)
            passManagementValid &= PassCheck(1094, removePass());
        selectPage(3);
        controller.addModifierPass(QStringLiteral("random-steering"));
        settle();
        passManagementValid &= PassCheck(1098, currentPage() == 3);
        controller.removeModifierPass(1);
        settle();
        passManagementValid &= PassCheck(1101, currentPage() == 3);
        selectPage(0);
        QObject *const scroll = pageScroll();
        if (scroll) {
            QObject *const content =
                    scroll->property("contentItem").value<QObject *>();
            if (content) content->setProperty("contentY", 0.0);
        }
        if (!passManagementValid)
            std::cerr << "input pass management regression\n";
    }
    stablePassTabs &= passManagementValid;
    if (passManagementOnly) return passManagementValid ? 0 : 1;
    QObject *const sessionHistory = root->findChild<QObject *>(
            QStringLiteral("historyPanel"));
    // The result table: best result first, then any column either way.
    QQmlComponent resultTableComponent(&engine);
    resultTableComponent.setData(R"QML(
        import QtQuick
        import "."
        ResultTable {}
    )QML", QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/ResultTableProbe.qml")));
    std::unique_ptr<QObject> resultTable(resultTableComponent.create());
    bool sessionSorting = sessionHistory != nullptr && resultTable != nullptr;
    if (sessionSorting) {
        const QVariantList columns{QVariantMap{{QStringLiteral("label"), QStringLiteral("Distance")},
                                               {QStringLiteral("kind"), QStringLiteral("distance")},
                                               {QStringLiteral("better"), QStringLiteral("lower")}}};
        const QVariantList rows{
                QVariantMap{{QStringLiteral("restart"), 0},
                            {QStringLiteral("attempts"), 5},
                            {QStringLiteral("elapsedMs"), 300},
                            {QStringLiteral("columns"), columns},
                            {QStringLiteral("metrics"), QVariantList{9.0}}},
                QVariantMap{{QStringLiteral("restart"), 1},
                            {QStringLiteral("attempts"), 10},
                            {QStringLiteral("elapsedMs"), 200},
                            {QStringLiteral("columns"), columns},
                            {QStringLiteral("metrics"), QVariantList{2.0}}}};
        resultTable->setProperty("rows", rows);
        for (const auto &[column, ascending, expectedRestart] :
             {std::tuple{QString(), true, 1}, std::tuple{QStringLiteral("m0"), false, 0},
              std::tuple{QStringLiteral("attempts"), true, 0},
              std::tuple{QStringLiteral("elapsed"), true, 1},
              std::tuple{QStringLiteral("restart"), false, 1}}) {
            resultTable->setProperty("sortColumn", column);
            resultTable->setProperty("sortAscending", ascending);
            const QVariantList body = resultTable->property("body").toList();
            sessionSorting &= body.size() == 2 &&
                    body.front().toMap().value(QStringLiteral("row")).toMap()
                            .value(QStringLiteral("restart")).toInt() == expectedRestart;
        }
        // the best row is marked, and the result reads in its unit with
        // every decimal a distance has
        resultTable->setProperty("sortColumn", QString());
        const QVariantList body = resultTable->property("body").toList();
        sessionSorting &= body.size() == 2 && body.front().toMap().value(QStringLiteral("best")).toBool() &&
                body.front().toMap().value(QStringLiteral("cells")).toList().value(1).toString() ==
                        QStringLiteral("2.000000") &&
                body.back().toMap().value(QStringLiteral("cells")).toList().value(1).toString() ==
                        QStringLiteral("9.000000");
        if (!sessionSorting) std::cerr << "result table sorting regression\n";
    }
    bool globalSettingsVisibleAcrossTabs =
            true;
    QQmlComponent inputsProbeComponent(&engine);
    QQmlComponent timeWindowProbeComponent(&engine);
    timeWindowProbeComponent.setData(R"QML(
        import QtQuick
        import ForeverTAS.Viewer 1.0
        import "settings"
        import "."
        TimeWindowSettings {
            width: 400
            settings: ({ minTimeMs: "0", maxTimeMs: "1230", maxTimeMode: "fixed" })
            updateSetting: function(key, value) {
                const updated = Object.assign({}, settings)
                updated[key] = value
                settings = updated
            }
            readonly property string selectedMode: settings.maxTimeMode
            readonly property string retainedMaximum: settings.maxTimeMs
            function canonical(text) {
                const result = DurationDisplay.parse(text)
                return result.valid ? result.milliseconds : "invalid"
            }
            function displayed(value, unit) {
                DurationDisplay.unit = unit
                return DurationDisplay.format(value)
            }
        }
    )QML", QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/TimeWindowProbe.qml")));
    std::unique_ptr<QObject> timeWindowProbe(timeWindowProbeComponent.create());
    if (!timeWindowProbe) return 1;
    auto *endMode = timeWindowProbe->findChild<QObject *>("timeWindowEndMode");
    auto *maximumTime = timeWindowProbe->findChild<QObject *>("maximumTimeField");
    if (!endMode || !maximumTime) return 1;
    for (const auto &fixture : std::vector<std::pair<QString, QString>>{
            {"0", "0"}, {"3820 ms", "3820"}, {"3.82 s", "3820"},
            {"3.82", "3820"}, {"3,82 s", "3820"}, {"1:00.01", "60010"},
            {"01:00:00.01", "3600010"}, {"2147481040 ms", "2147481040"},
            {"0.001 s", "invalid"}, {"3.821 s", "invalid"}, {"1:60", "invalid"},
            {"-10", "invalid"}, {"10.0001 s", "invalid"},
            {"90071992547409920 ms", "invalid"}, {"1e3", "invalid"}}) {
        QVariant parsed;
        QMetaObject::invokeMethod(timeWindowProbe.get(), "canonical", Q_RETURN_ARG(QVariant, parsed),
                                 Q_ARG(QVariant, fixture.first));
        globalSettingsVisibleAcrossTabs &= parsed.toString() == fixture.second;
        if (parsed.toString() != fixture.second)
            std::cerr << "duration parse failed: " << fixture.first.toStdString() << " => " << parsed.toString().toStdString() << '\n';
    }
    QVariant durationText;
    QMetaObject::invokeMethod(timeWindowProbe.get(), "displayed", Q_RETURN_ARG(QVariant, durationText),
                             Q_ARG(QVariant, QStringLiteral("60010")), Q_ARG(QVariant, QStringLiteral("clock")));
    QEventLoop durationSettingsLoop;
    QTimer::singleShot(1000, &durationSettingsLoop, &QEventLoop::quit);
    durationSettingsLoop.exec();
    globalSettingsVisibleAcrossTabs &= durationText == "01:00.01" &&
            forevertas::app::AppSettings::Instance().value("timeDisplay/unit").toString() == "clock";
    QQmlExpression enterDuration(QQmlEngine::contextForObject(maximumTime), maximumTime,
                                QStringLiteral("text = '3.82 s'; editingFinished()"));
    enterDuration.evaluate();
    globalSettingsVisibleAcrossTabs &= !enterDuration.hasError() &&
            timeWindowProbe->property("retainedMaximum") == "3820";
    QObject *durationEditor = timeWindowProbe->findChild<QObject *>("maximumTimeFieldEditor");
    QQmlExpression invalidDuration(QQmlEngine::contextForObject(maximumTime), maximumTime,
                                  QStringLiteral("text = '3.821 s'; editingFinished()"));
    invalidDuration.evaluate();
    globalSettingsVisibleAcrossTabs &= !invalidDuration.hasError() && durationEditor &&
            durationEditor->property("errorText").toString().contains("10 ms") &&
            timeWindowProbe->property("retainedMaximum") == "3.821 s";
    QMetaObject::invokeMethod(timeWindowProbe.get(), "displayed", Q_RETURN_ARG(QVariant, durationText),
                             Q_ARG(QVariant, QStringLiteral("1230")), Q_ARG(QVariant, QStringLiteral("ms")));
    QQmlExpression resetDuration(QQmlEngine::contextForObject(maximumTime), maximumTime,
                                QStringLiteral("text = '1230'; editingFinished()"));
    resetDuration.evaluate();
    for (const int selection : {1, 0}) {
        // the menu's "Until the search's end" switches it on, then off
        QQmlExpression choose(QQmlEngine::contextForObject(endMode), endMode, QStringLiteral("triggered()"));
        choose.evaluate();
        QCoreApplication::processEvents();
        globalSettingsVisibleAcrossTabs &= !choose.hasError() &&
                timeWindowProbe->property("selectedMode") == (selection == 1 ? "horizon" : "fixed") &&
                timeWindowProbe->property("retainedMaximum") == "1230" &&
                maximumTime->property("visible").toBool() == (selection == 0);
    }
    QQmlComponent unitsProbeComponent(&engine);
    unitsProbeComponent.setData(R"QML(
        import QtQuick
        import ForeverTAS.Viewer 1.0
        import "."
        QtObject {
            Component.onCompleted: SteeringDisplay.unit = "native"
            Component.onDestruction: SteeringDisplay.unit = "normalized"
            function storedValue(value) { return SteeringDisplay.storedValue(value) }
            function displayValue(value) { return SteeringDisplay.displayValue(value) }
        }
    )QML", QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/UnitsProbe.qml")));
    std::unique_ptr<QObject> unitsProbe(unitsProbeComponent.create());
    if (!unitsProbe) return 1;
    for (int native : {-65536, -32768, -1, 0, 1, 32768, 65536}) {
        QVariant stored;
        QVariant displayed;
        QMetaObject::invokeMethod(unitsProbe.get(), "storedValue", Q_RETURN_ARG(QVariant, stored),
                                 Q_ARG(QVariant, QString::number(native)));
        QMetaObject::invokeMethod(unitsProbe.get(), "displayValue", Q_RETURN_ARG(QVariant, displayed),
                                 Q_ARG(QVariant, stored));
        const auto quantized = forevertas::ParseNormalizedAnalogInput(stored.toString().toStdString());
        globalSettingsVisibleAcrossTabs &= quantized && *quantized == native &&
                displayed.toString() == QString::number(native);
    }
    // a number too long for its field: decimals go first, rounded, never the whole part
    {
        using forevertas::app::NumberDisplay;
        const auto width = [](const QString &text) { return 7.0 * text.size(); };
        globalSettingsVisibleAcrossTabs &= NumberDisplay::Fit(QStringLiteral("512.256"), 100.0, width) == QStringLiteral("512.256") &&
                NumberDisplay::Fit(QStringLiteral("512.256"), 42.0, width) == QStringLiteral("512.26") &&
                NumberDisplay::Fit(QStringLiteral("-1234.567 m"), 50.0, width) == QStringLiteral("-1235 m") &&
                NumberDisplay::Fit(QStringLiteral("123456.7"), 10.0, width) == QStringLiteral("123457") &&
                NumberDisplay::Fit(QStringLiteral("6000 ms"), 10.0, width) == QStringLiteral("6000 ms");
        if (NumberDisplay::Fit(QStringLiteral("512.256"), 42.0, width) != QStringLiteral("512.26"))
            std::cerr << "number fit: " << NumberDisplay::Fit(QStringLiteral("512.256"), 42.0, width).toStdString() << '\n';
    }
    QVariant negativeHalf;
    QMetaObject::invokeMethod(unitsProbe.get(), "displayValue", Q_RETURN_ARG(QVariant, negativeHalf),
                             Q_ARG(QVariant, QStringLiteral("-0.00000762939453125")));
    globalSettingsVisibleAcrossTabs &= negativeHalf.toString() == QStringLiteral("-1");
    QVariant emptyNative;
    QMetaObject::invokeMethod(unitsProbe.get(), "displayValue", Q_RETURN_ARG(QVariant, emptyNative),
                             Q_ARG(QVariant, QString{}));
    globalSettingsVisibleAcrossTabs &= emptyNative.toString().isEmpty();
    inputsProbeComponent.setData(R"QML(
        import QtQuick
        import "."
        SearchInputs {
            width: 400
            controller: QtObject {
                property bool running: false
                property string bestInputsText: "current"
                property string selectedInputsText: "history"
            }
        }
    )QML", QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/InputsProbe.qml")));
    std::unique_ptr<QObject> inputsProbe(inputsProbeComponent.create());
    if (!inputsProbe) return 1;
    QObject *const inputsController = inputsProbe->property("controller").value<QObject *>();
    QObject *const copyInputs = inputsProbe->findChild<QObject *>("copyBestInputsButton");
    // Results: the current best, whatever History has chosen
    inputsController->setProperty("running", true);
    inputsController->setProperty("selectedInputsText", "history-new");
    globalSettingsVisibleAcrossTabs &= inputsProbe->property("script") == "current";
    inputsController->setProperty("bestInputsText", "current-new");
    QMetaObject::invokeMethod(copyInputs, "clicked");
    globalSettingsVisibleAcrossTabs &= inputsProbe->property("script") == "current-new" &&
            QApplication::clipboard()->text() == "current-new" &&
            inputsController->property("selectedInputsText") == "history-new";
    // A failure leads with plain words; the exact message is one click away
    // and the copied report holds everything.
    QQmlComponent failureProbeComponent(&engine);
    // Hosted in a window: an item without a parent never counts as visible.
    failureProbeComponent.setData(R"QML(
        import QtQuick
        import "."
        Window {
            width: 320
            height: 240
            FailureNotice { objectName: "probeFailure"; width: 320 }
        }
    )QML", QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/FailureProbe.qml")));
    std::unique_ptr<QObject> failureWindow(failureProbeComponent.create());
    QObject *const failureProbe =
            failureWindow ? failureWindow->findChild<QObject *>(QStringLiteral("probeFailure")) : nullptr;
    if (!failureProbe) return 1;
    const QVariantMap failure = forevertas::app::SearchDiagnostic(
            QStringLiteral("Loading the map"),
            QStringLiteral("opening Packs directory failed: installed pack directory could not be resolved safely"));
    const auto failurePart = [&](const char *suffix) {
        return failureProbe->findChild<QObject *>(QStringLiteral("probeFailure") + QLatin1String(suffix));
    };
    bool failureExplained = !failureProbe->property("visible").toBool();
    failureProbe->setProperty("failure", failure);
    QObject *const failureDetails = failurePart("Details");
    failureExplained &= failureProbe->property("visible").toBool() && failureDetails != nullptr &&
            failurePart("Reason")->property("text") == failure.value("reason") &&
            failurePart("Guidance")->property("text") == failure.value("guidance") &&
            !failurePart("Title")->property("visible").toBool() &&
            !failureDetails->property("visible").toBool();
    QMetaObject::invokeMethod(failurePart("DetailsToggle"), "clicked");
    failureExplained &= failureDetails->property("visible").toBool() &&
            failureDetails->property("text") ==
                    QStringLiteral("Stage: Loading the map\nopening Packs directory failed: "
                                   "installed pack directory could not be resolved safely");
    QMetaObject::invokeMethod(failurePart("Copy"), "clicked");
    failureExplained &= QApplication::clipboard()->text() == failure.value("text").toString() &&
            QApplication::clipboard()->text().startsWith(failure.value("reason").toString());
    failureProbe->setProperty("title", QStringLiteral("Input extraction failed"));
    failureExplained &= failurePart("Title")->property("visible").toBool();
    failureProbe->setProperty("failure", QVariantMap{});
    failureExplained &= !failureProbe->property("visible").toBool() &&
            !failureProbe->property("detailsShown").toBool();
    if (!failureExplained) {
        std::cerr << "a failure notice did not show plain words with copyable details\n";
        return 1;
    }
    globalSettingsVisibleAcrossTabs &=
            initialGlobalScript != nullptr &&
            initialAppearanceControls != nullptr &&
            openMapMenuItem != nullptr &&
            packsFolderMenuItem != nullptr &&
            extractInputsMenuItem != nullptr &&
            gamepadMenuItem != nullptr &&
            dockLayout != nullptr &&
            pageCount() == 6 &&
            initialBruteforceContent != nullptr &&
            codeDormant && stablePassTabs &&
            sessionSorting;
    if (globalSettingsVisibleAcrossTabs) {
        // Bruteforce and Code share a tab group by default: bring Code to
        // the front, then Bruteforce again.
        QString group;
        QMetaObject::invokeMethod(dockLayout, "groupOf",
                                  Q_RETURN_ARG(QString, group),
                                  Q_ARG(QString, QStringLiteral("code")));
        QMetaObject::invokeMethod(dockLayout, "setCurrent",
                                  Q_ARG(QString, group),
                                  Q_ARG(QString, QStringLiteral("code")));
        QCoreApplication::processEvents();
        QElapsedTimer loadCode;
        loadCode.start();
        while (!initialDebuggerContent && loadCode.elapsed() < 5000) {
            SettleQuickLayout();
            initialDebuggerContent = root->findChild<QQuickItem *>(QStringLiteral("simulationDebuggerPanel"));
        }
        globalSettingsVisibleAcrossTabs &=
                !initialGlobalScript->isVisible() &&
                !initialBruteforceContent->isVisible() &&
                initialDebuggerContent != nullptr && initialDebuggerContent->isVisible();
        QMetaObject::invokeMethod(dockLayout, "setCurrent",
                                  Q_ARG(QString, group),
                                  Q_ARG(QString, QStringLiteral("base")));
        QCoreApplication::processEvents();
        globalSettingsVisibleAcrossTabs &=
                initialGlobalScript->isVisible() &&
                initialAppearanceControls->isVisible() &&
                initialBruteforceContent->isVisible() &&
                initialDebuggerContent != nullptr && !initialDebuggerContent->isVisible();
    }
    bool debuggerCombinedNameValid = false;
    if (initialDebuggerContent != nullptr) {
        QVariant decoratedName;
        const QVariantMap combinedEntry{
                {QStringLiteral("name"), QStringLiteral("physics.cpp")},
                {QStringLiteral("modified"), true},
                {QStringLiteral("breakpoint"), true}};
        debuggerCombinedNameValid =
                QMetaObject::invokeMethod(
                        initialDebuggerContent,
                        "sourceName",
                        Q_RETURN_ARG(QVariant, decoratedName),
                        Q_ARG(QVariant, combinedEntry)) &&
                decoratedName.toString().count(
                        QStringLiteral("<font color=")) ==
                        QStringLiteral("physics.cpp").size();
    }
    bool dockDragHeld = false;
    if (dockLayout != nullptr) {
        // Drag the docked Inputs panel by its header, hold it a while (its
        // frame must survive a long drag), then push the pointer
        // against the right window edge: it docks there.
        auto *const quickWindow = qobject_cast<QQuickWindow *>(root);
        auto *const space = qobject_cast<QQuickItem *>(dockSpace);
        const auto groupRect = [&](const QString &panel) {
            QString id;
            QMetaObject::invokeMethod(dockLayout, "groupOf",
                                      Q_RETURN_ARG(QString, id),
                                      Q_ARG(QString, panel));
            for (const QVariant &entry :
                 dockLayout->property("groups").toList()) {
                const QVariantMap group = entry.toMap();
                if (group.value(QStringLiteral("id")).toString() == id) {
                    return QRectF(group.value(QStringLiteral("x")).toDouble(),
                                  group.value(QStringLiteral("y")).toDouble(),
                                  group.value(QStringLiteral("width")).toDouble(),
                                  group.value(QStringLiteral("height")).toDouble());
                }
            }
            return QRectF();
        };
        const auto send = [&](QEvent::Type type, QPointF point,
                              Qt::MouseButtons buttons) {
            const QPointF scene = space->mapToScene(point);
            QMouseEvent event(type, scene, scene,
                              quickWindow->mapToGlobal(scene.toPoint()),
                              type == QEvent::MouseMove ? Qt::NoButton
                                                        : Qt::LeftButton,
                              buttons, Qt::NoModifier);
            QCoreApplication::sendEvent(quickWindow, &event);
        };
        const auto wait = [](int milliseconds) {
            QEventLoop loop;
            QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
            loop.exec();
        };
        const QRectF start = groupRect(QStringLiteral("inputs"));
        if (quickWindow != nullptr && space != nullptr && !start.isEmpty()) {
            QPointF point = start.topLeft() + QPointF(60, 16);
            send(QEvent::MouseButtonPress, point, Qt::LeftButton);
            for (int step = 1; step <= 10; ++step) {
                send(QEvent::MouseMove, point + QPointF(step * 20, step * 20),
                     Qt::LeftButton);
                QCoreApplication::processEvents();
            }
            wait(400);
            send(QEvent::MouseMove, point + QPointF(230, 210), Qt::LeftButton);
            wait(50);
            dockDragHeld = dockLayout->property("dragging").toBool() &&
                    dockSpace->property("dragFrame").value<QObject *>() !=
                            nullptr;
            point = QPointF(space->width() - 3, space->height() / 2);
            send(QEvent::MouseMove, point, Qt::LeftButton);
            wait(50);
            send(QEvent::MouseButtonRelease, point, Qt::NoButton);
            wait(50);
            const QRectF landed = groupRect(QStringLiteral("inputs"));
            bool floating = true;
            QString id;
            QMetaObject::invokeMethod(dockLayout, "groupOf",
                                      Q_RETURN_ARG(QString, id),
                                      Q_ARG(QString, QStringLiteral("inputs")));
            QMetaObject::invokeMethod(dockLayout, "isFloating",
                                      Q_RETURN_ARG(bool, floating),
                                      Q_ARG(QString, id));
            dockDragHeld &= !dockLayout->property("dragging").toBool() &&
                    !floating &&
                    landed.right() >= space->width() - 12 &&
                    landed.top() <= 12;
            QMetaObject::invokeMethod(dockSpace, "resetLayout");
            wait(50);
        }
    }
    if (!dockDragHeld) {
        std::cerr << "a docked panel did not stay dragged or did not dock at the window edge\n";
        return 1;
    }

    QObject::connect(
            &viewer,
            &forevertas::viewer::RaceViewerController::stateChanged,
            &application,
            [&]() {
                if (completed || verificationScheduled || viewer.loading() ||
                    !viewer.loaded() || viewer.runCount() == 0) {
                    return;
                }
                verificationScheduled = true;
                QTimer::singleShot(500, &application, [&]() {
                    if (completed) {
                        return;
                    }
                    // FOREVERTAS_LAYOUT_AUDIT: every panel, every target, pass, search and trigger editor, at
                    // its width and narrow: nothing may stick out past the panel's edge (it would be cut off)
                    if (qEnvironmentVariableIsSet("FOREVERTAS_LAYOUT_AUDIT")) {
                        completed = true;
                        exitCode = RunLayoutAudit(root, controller) ? 0 : 1;
                        application.quit();
                        return;
                    }
                    QObject *const filled = root->findChild<QObject *>(
                            QStringLiteral("trackFilledModel"));
                    QObject *const wire = root->findChild<QObject *>(
                            QStringLiteral("trackWireModel"));
                    auto *const renderModeSelector =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "renderModeSelector")));
                    QObject *const rasterMapView =
                            root->findChild<QObject *>(
                                    QStringLiteral("rasterMapView"));
                    QObject *const viewCamera = root->findChild<QObject *>(
                            QStringLiteral("viewCamera"));
                    QObject *const mapEnvironment =
                            root->findChild<QObject *>(
                                    QStringLiteral("mapEnvironment"));
                    QObject *const daySkyTexture =
                            root->findChild<QObject *>(
                                    QStringLiteral("daySkyTexture"));
                    QObject *const mainMapLight = root->findChild<QObject *>(
                            QStringLiteral("mainMapLight"));
                    QObject *const fillMapLight = root->findChild<QObject *>(
                            QStringLiteral("fillMapLight"));
                    auto *const timeline = root->findChild<
                            forevertas::viewer::RaceTimelineItem *>(
                            QStringLiteral("raceTimeline"));
                    auto *const timelinePanel = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("timelinePanel")));
                    auto *const graphicsInspector = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("graphicsInspector")));
                    auto *const viewport = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("raceViewport")));
                    auto *const raceViewerHeader = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("raceViewerHeader")));
                    auto *const headerControlsRow =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "headerControlsRow")));
                    auto *const raceViewerTitleBlock =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "raceViewerTitleBlock")));
                    auto *const runSelector = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("runSelector")));
                    auto *const trajectoryVisibilityToggle =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "trajectoryVisibilityToggle")));
                    auto *const clearPreviewTrajectoriesButton =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "clearPreviewTrajectoriesButton")));
                    auto *const resetViewButton =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "resetViewButton")));
                    auto *const playbackDock = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("playbackDock")));
                    QObject *const playPause = root->findChild<QObject *>(
                            QStringLiteral("playPauseButton"));
                    auto *const playIcon = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("playTransportIcon")));
                    auto *const pauseIcon = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("pauseTransportIcon")));
                    QObject *const jumpStart = root->findChild<QObject *>(
                            QStringLiteral("jumpStartButton"));
                    auto *const jumpStartIcon = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("jumpStartTransportIcon")));
                    QObject *const jumpEnd = root->findChild<QObject *>(
                            QStringLiteral("jumpEndButton"));
                    auto *const jumpEndIcon = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("jumpEndTransportIcon")));
                    auto *const rewindButton = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("rewindButton")));
                    auto *const speedControls = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("speedControls")));
                    auto *const manualDriveStatus =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "manualDriveStatus")));
                    auto *const manualInputFocus =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "manualInputFocus")));
                    auto *const cameraFocusToolbar =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "cameraFocusToolbar")));
                    QObject *const freeCameraButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("freeCameraButton"));
                    QObject *const orbitalCameraButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("orbitalCameraButton"));
                    QObject *const focusCarButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("focusCarButton"));
                    QObject *const nearCameraButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("nearCameraButton"));
                    QObject *const internalCameraButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("internalCameraButton"));
                    QObject *const focusObjectButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("focusObjectButton"));
                    auto *const scriptedTelemetry =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "scriptedTelemetry")));
                    QObject *const scriptedTelemetryText =
                            root->findChild<QObject *>(
                                    QStringLiteral(
                                            "scriptedTelemetryText"));
                    QObject *const editTelemetryButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "editTelemetryButton"));
                    QObject *const telemetryEditorDialog =
                            root->findChild<QObject *>(QStringLiteral(
                                    "telemetryEditorDialog"));
                    QObject *const telemetryScriptEditor =
                            root->findChild<QObject *>(QStringLiteral(
                                    "telemetryScriptEditor"));
                    QObject *const telemetryScriptPreview =
                            root->findChild<QObject *>(QStringLiteral(
                                    "telemetryScriptPreview"));
                    QObject *const raceControls = root->findChild<QObject *>(
                            QStringLiteral("raceControls"));
                    QObject *const autoPacksSuggestion =
                            root->findChild<QObject *>(
                                    QStringLiteral("autoPacksSuggestion"));
                    QObject *const autoPacksSuggestionText =
                            root->findChild<QObject *>(QStringLiteral(
                                    "autoPacksSuggestionText"));
                    QObject *const applyAutoPacks = root->findChild<QObject *>(
                            QStringLiteral("applyAutoPacksButton"));
                    QObject *const searchAlgorithmCombo =
                            root->findChild<QObject *>(
                                    QStringLiteral("searchAlgorithmCombo"));
                    QObject *const searchDevices =
                            root->findChild<QObject *>(
                                    QStringLiteral("searchDevices"));
                    QObject *const simulationHorizonField =
                            root->findChild<QObject *>(QStringLiteral(
                                    "simulationHorizonField"));
                    auto *const randomizeSeedsOnStartCheckBox =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "randomizeSeedsOnStartCheckBox")));
                    QObject *const settingsWheelRedirector =
                            root->property("settingsWheelRedirectorObject")
                                    .value<QObject *>();
                    auto *const bruteforceTabContent =
                            qobject_cast<QQuickItem *>(pagePanel(0));
                    auto *const simulationDebuggerPanel =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "simulationDebuggerPanel")));
                    auto *const settingsPanel =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "settingsPanel")));
                    QObject *const toggleCodeEditorExpansionButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "toggleCodeEditorExpansionButton"));
                    auto *const referenceLoadingWarning =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "referenceLoadingWarning")));
                    QObject *const referenceLoadingWarningText =
                            root->findChild<QObject *>(QStringLiteral(
                                    "referenceLoadingWarningText"));
                    QObject *const simulationDebuggerStatusText =
                            root->findChild<QObject *>(QStringLiteral(
                                    "simulationDebuggerStatusText"));
                    QObject *const simulationSourceTree =
                            root->findChild<QObject *>(
                                    QStringLiteral("simulationSourceTree"));
                    QObject *const simulationSourceTreeScrollBar =
                            root->findChild<QObject *>(QStringLiteral(
                                    "simulationSourceTreeScrollBar"));
                    auto *const simulationCodeViewer =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "simulationCodeViewer")));
                    auto *const debuggerWaitingForPauseOverlay =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "debuggerWaitingForPauseOverlay")));
                    QObject *const debuggerWaitingForPauseText =
                            root->findChild<QObject *>(QStringLiteral(
                                    "debuggerWaitingForPauseText"));
                    QObject *const simulationVariables =
                            root->findChild<QObject *>(
                                    QStringLiteral("simulationVariables"));
                    QObject *const simulationDebugOutput =
                            root->findChild<QObject *>(
                                    QStringLiteral("simulationDebugOutput"));
                    QObject *const simulationDebugOutputEmptyState =
                            root->findChild<QObject *>(QStringLiteral(
                                    "simulationDebugOutputEmptyState"));
                    QObject *const clearSimulationDebugOutputButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "clearSimulationDebugOutputButton"));
                    QObject *const restartLiveSimulationButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "restartLiveSimulationButton"));
                    QObject *const resetLiveEditsButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("resetLiveEditsButton"));
                    QObject *const debuggerSubstepForwardButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "debuggerSubstepForwardButton"));
                    QObject *const debuggerSourceLineStepButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "debuggerSourceLineStepButton"));
                    QObject *const debuggerTickStepButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("debuggerTickStepButton"));
                    auto *const evaluationSection = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("evaluationSection")));
                    auto *const conditionsSection = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("conditionsSection")));
                    QObject *const conditionScriptTextArea =
                            root->findChild<QObject *>(
                                    QStringLiteral("conditionScriptTextArea"));
                    auto *const modifierSection = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("modifierSection")));
                    auto *const searchSection = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(
                                    QStringLiteral("searchSection")));
                    QObject *const evaluationTargetSelector =
                            root->findChild<QObject *>(
                                    QStringLiteral("evaluationTargetSelector"));
                    QObject *const modifierComposition =
                            root->findChild<QObject *>(
                                    QStringLiteral("modifierComposition"));
                    QObject *const modifierPassSelector =
                            root->findChild<QObject *>(
                                    QStringLiteral("modifierPassSelector"));
                    QObject *const addModifierButton =
                            root->findChild<QObject *>(
                                    QStringLiteral("addModifierButton"));
                    QObject *const evaluationTargetCombo =
                            root->findChild<QObject *>(
                                    QStringLiteral("evaluationTargetCombo"));
                    auto *const evaluationTargetIconRow =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral("evaluationTargetIconRow")));
                    QObject *const firstTargetIcon =
                            FindVisualChild(evaluationTargetIconRow,
                                    QStringLiteral("evaluationTargetIcon0"));
                    QObject *const customTargetIcon =
                            FindVisualChild(evaluationTargetIconRow,
                                    QStringLiteral("evaluationTargetIcon8"));
                    QObject *const evaluationRaceOverlay =
                            root->findChild<QObject *>(
                                    QStringLiteral("evaluationRaceOverlay"));
                    QObject *const evaluationOverlayShapes =
                            root->findChild<QObject *>(
                                    QStringLiteral("evaluationOverlayShapes"));
                    QObject *const evaluationWindowPath =
                            root->findChild<QObject *>(
                                    QStringLiteral("evaluationWindowPath"));
                    if (evaluationRaceOverlay == nullptr || evaluationOverlayShapes == nullptr ||
                        evaluationWindowPath == nullptr) {
                        std::cerr << "Missing evaluation overlay objects: evaluationRaceOverlay="
                                  << (evaluationRaceOverlay != nullptr)
                                  << ", evaluationOverlayShapes="
                                  << (evaluationOverlayShapes != nullptr)
                                  << ", evaluationWindowPath="
                                  << (evaluationWindowPath != nullptr) << '\n';
                        application.exit(1);
                        return;
                    }
                    auto *const graphicsWidthField =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral("graphicsWidthField")));
                    QObject *const basicBruteForceSettings =
                            root->findChild<QObject *>(QStringLiteral(
                                    "basicBruteForceSearchSettings"));
                    QObject *const autoPromoteBestSwitch =
                            root->findChild<QObject *>(QStringLiteral(
                                    "autoPromoteBestSwitch"));
                    QObject *const velocitySettings =
                            root->findChild<QObject *>(QStringLiteral(
                                    "velocityEvaluationSettings"));
                    auto *const velocityModeCombo =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "velocityModeCombo")));
                    // (Speed's measure: a choice strip, Total speed lit)
                    QObject *const velocityModeComboContent =
                            FindVisualItem(velocityModeCombo, QStringLiteral("velocityModeCombo_total"));
                    QObject *const bestInputsScrollView =
                            root->findChild<QObject *>(QStringLiteral(
                                    "bestInputsScrollView"));
                    QObject *const bestInputsTextArea =
                            root->findChild<QObject *>(QStringLiteral(
                                    "bestInputsTextArea"));
                    QObject *const copyBestInputsButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "copyBestInputsButton"));
                    auto *const baseInputScriptSection =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "baseInputScriptSection")));
                    auto *const packsDirectorySection =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "packsDirectorySection")));
                    auto *const replaySection =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "replayInputStatusSection")));
                    auto *const appearanceControls =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "appearanceControls")));
                    QObject *const baseInputScriptScrollView =
                            root->findChild<QObject *>(QStringLiteral(
                                    "baseInputScriptScrollView"));
                    QObject *const baseInputScriptTextArea =
                            root->findChild<QObject *>(QStringLiteral(
                                    "baseInputScriptTextArea"));
                    QObject *const baseInputScriptErrorLabel =
                            root->findChild<QObject *>(QStringLiteral(
                                    "baseInputScriptErrorLabel"));
                    QObject *const saveBaseInputScriptShortcut =
                            root->findChild<QObject *>(QStringLiteral(
                                    "saveBaseInputScriptShortcut"));
                    QObject *const undoBaseInputScriptShortcut =
                            root->findChild<QObject *>(QStringLiteral(
                                    "undoBaseInputScriptShortcut"));
                    QObject *const copyCurrentRaceInputsButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "copyCurrentRaceInputsButton"));
                    QObject *const replaceBaseInputScriptDialog =
                            root->findChild<QObject *>(QStringLiteral(
                                    "replaceBaseInputScriptDialog"));
                    QObject *const startSearchButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "startSearchButton"));
                    QObject *const stopSearchButton =
                            root->findChild<QObject *>(QStringLiteral(
                                    "stopSearchButton"));
                    auto *const searchMetricsRow = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(QStringLiteral(
                                    "searchMetricsRow")));
                    auto *const iterationsMetricCard =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "iterationsMetricCard")));
                    QObject *const iterationsMetricValue =
                            root->findChild<QObject *>(QStringLiteral(
                                    "iterationsMetricValue"));
                    auto *const throughputMetricCard =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "throughputMetricCard")));
                    QObject *const throughputMetricValue =
                            root->findChild<QObject *>(QStringLiteral(
                                    "throughputMetricValue"));
                    auto *const elapsedMetricCard = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(QStringLiteral(
                                    "elapsedMetricCard")));
                    QObject *const elapsedMetricValue =
                            root->findChild<QObject *>(QStringLiteral(
                                    "elapsedMetricValue"));
                    // The race's keys: one action each, TMTAS layout.
                    const auto raceAction =
                            [raceControls](Qt::Key key,
                                           Qt::KeyboardModifiers modifiers =
                                                   Qt::NoModifier) {
                                QString result;
                                const bool invoked =
                                        raceControls != nullptr &&
                                        QMetaObject::invokeMethod(
                                                raceControls, "actionForKey",
                                                Q_RETURN_ARG(QString, result),
                                                Q_ARG(int, static_cast<int>(key)),
                                                Q_ARG(int, static_cast<int>(modifiers)),
                                                Q_ARG(bool, true));
                                return invoked ? result
                                               : QStringLiteral("<invoke failed>");
                            };
                    const bool keyboardStepping =
                            raceAction(Qt::Key_D) == QStringLiteral("stepBack") &&
                            raceAction(Qt::Key_F) == QStringLiteral("stepForward") &&
                            raceAction(Qt::Key_Space) == QStringLiteral("pause") &&
                            raceAction(Qt::Key_R) == QStringLiteral("rewind") &&
                            raceAction(forevertas::app::AppPreferences::Instance().keyboardIsAzerty() ? Qt::Key_A : Qt::Key_Q) ==
                                    QStringLiteral("slower") &&
                            raceAction(Qt::Key_E) == QStringLiteral("faster") &&
                            raceAction(Qt::Key_F1) == QStringLiteral("load1") &&
                            raceAction(Qt::Key_F1, Qt::ShiftModifier) == QStringLiteral("save1") &&
                            raceAction(Qt::Key_F4) == QStringLiteral("load4") &&
                            raceAction(Qt::Key_Left, Qt::ShiftModifier) == QStringLiteral("left");
                    const auto sendMouseClick =
                            [root](QQuickItem *item) {
                                auto *const quickWindow =
                                        qobject_cast<QQuickWindow *>(root);
                                if (quickWindow == nullptr ||
                                    item == nullptr) {
                                    return false;
                                }
                                const QPointF position = item->mapToScene(
                                        QPointF(item->width() * 0.5,
                                                item->height() * 0.5));
                                const QPointF global =
                                        quickWindow->mapToGlobal(
                                                position.toPoint());
                                QMouseEvent press(
                                        QEvent::MouseButtonPress,
                                        position,
                                        position,
                                        global,
                                        Qt::LeftButton,
                                        Qt::LeftButton,
                                        Qt::NoModifier);
                                QCoreApplication::sendEvent(
                                        quickWindow, &press);
                                QMouseEvent release(
                                        QEvent::MouseButtonRelease,
                                        position,
                                        position,
                                        global,
                                        Qt::LeftButton,
                                        Qt::NoButton,
                                        Qt::NoModifier);
                                QCoreApplication::sendEvent(
                                        quickWindow, &release);
                                QCoreApplication::processEvents();
                                return press.isAccepted() &&
                                        release.isAccepted();
                            };
                    (void)sendMouseClick;
                    const auto sendMouseClickAt =
                            [root](QQuickItem *item, QPointF scenePosition) {
                                auto *const quickWindow =
                                        qobject_cast<QQuickWindow *>(root);
                                if (quickWindow == nullptr ||
                                    item == nullptr) {
                                    return false;
                                }
                                const QPointF global = quickWindow->mapToGlobal(
                                        scenePosition.toPoint());
                                QMouseEvent press(QEvent::MouseButtonPress,
                                                  scenePosition, scenePosition,
                                                  global, Qt::LeftButton,
                                                  Qt::LeftButton,
                                                  Qt::NoModifier);
                                QCoreApplication::sendEvent(quickWindow,
                                                            &press);
                                QMouseEvent release(
                                        QEvent::MouseButtonRelease,
                                        scenePosition, scenePosition, global,
                                        Qt::LeftButton, Qt::NoButton,
                                        Qt::NoModifier);
                                QCoreApplication::sendEvent(quickWindow,
                                                            &release);
                                QCoreApplication::processEvents();
                                return press.isAccepted() &&
                                        release.isAccepted();
                            };
                    const auto freeAreaCenter = [dockSpace, dockLayout]() {
                        auto *const space =
                                qobject_cast<QQuickItem *>(dockSpace);
                        const QRectF center =
                                dockLayout->property("center").toRectF();
                        return space != nullptr
                                ? space->mapToScene(center.center())
                                : QPointF();
                    };
                    // No Drive button or takeover box: a driving key
                    // takes over the race that plays.
                    bool takeoverControlValid =
                            root->findChild<QObject *>(QStringLiteral("manualDriveButton")) == nullptr &&
                            root->findChild<QObject *>(QStringLiteral("takeOverOnInputCheckBox")) == nullptr &&
                            rewindButton != nullptr && speedControls != nullptr &&
                            playbackDock != nullptr &&
                            playbackDock->width() >= 429.0 &&
                            viewer.takeOverOnInput();
                    // The speed buttons' tips name their keys (bound once the race keys load).
                    for (const auto &[button, action, words] :
                         {std::tuple{"slowerButton", "slower", "Slower"}, std::tuple{"fasterButton", "faster", "Faster"}}) {
                        QObject *const item = root->findChild<QObject *>(QString::fromLatin1(button));
                        QQmlExpression key(QQmlEngine::contextForObject(root), root,
                                           QStringLiteral("raceControls.keyText('%1')").arg(QLatin1String(action)));
                        const QString keyName = key.evaluate().toString();
                        QString tip;
                        if (item != nullptr) {
                            QQmlExpression text(QQmlEngine::contextForObject(item), item, QStringLiteral("ToolTip.text"));
                            tip = text.evaluate().toString();
                        }
                        if (keyName.isEmpty() || tip != QStringLiteral("%1 (%2)").arg(QLatin1String(words), keyName)) {
                            std::cerr << button << " tip \"" << tip.toStdString() << "\", its key \""
                                      << keyName.toStdString() << "\"\n";
                            takeoverControlValid = false;
                        }
                    }
                    // ...and follow a key changed in Preferences
                    if (QObject *const faster = root->findChild<QObject *>(QStringLiteral("fasterButton"))) {
                        QQmlExpression rebind(QQmlEngine::contextForObject(root), root, QStringLiteral(
                                "(() => { const kept = raceControls.bindings['faster'][0];"
                                " raceControls.setBinding('faster', 0, {key: Qt.Key_W, modifiers: 0}); return kept })()"));
                        const QVariant kept = rebind.evaluate();
                        QCoreApplication::processEvents();
                        QQmlExpression text(QQmlEngine::contextForObject(faster), faster, QStringLiteral("ToolTip.text"));
                        const QString changed = text.evaluate().toString();
                        QQmlExpression restore(QQmlEngine::contextForObject(root), root,
                                               QStringLiteral("(kept => raceControls.setBinding('faster', 0, kept))"));
                        QJSValue restoreFunction = restore.evaluate().value<QJSValue>();
                        restoreFunction.call({qmlEngine(root)->toScriptValue(kept)});
                        if (rebind.hasError() || changed != QStringLiteral("Faster (W)")) {
                            std::cerr << "fasterButton tip after a new key: \"" << changed.toStdString() << "\"\n";
                            takeoverControlValid = false;
                        }
                    }
                    if (takeoverControlValid) {
                        viewer.play();
                        QCoreApplication::processEvents();
                        takeoverControlValid &= viewer.playing();
                        // The race view fills the window; click the free
                        // area between the panels.
                        takeoverControlValid &=
                                sendMouseClickAt(manualInputFocus,
                                                 freeAreaCenter()) &&
                                manualInputFocus
                                        ->property("activeFocus")
                                        .toBool();
                        viewer.pause();
                        QCoreApplication::processEvents();
                    }
                    bool freeCameraUiValid =
                            viewer.loaded() &&
                            viewer.carCameraAvailable() &&
                            viewer.cameraPreset() == 1 &&
                            viewport != nullptr &&
                            cameraFocusToolbar != nullptr &&
                            cameraFocusToolbar->isVisible() &&
                            scriptedTelemetry != nullptr &&
                            scriptedTelemetry->isVisible() &&
                            scriptedTelemetryText != nullptr &&
                            editTelemetryButton != nullptr &&
                            telemetryEditorDialog != nullptr &&
                            telemetryScriptEditor != nullptr &&
                            telemetryScriptPreview != nullptr &&
                            freeCameraButton != nullptr &&
                            orbitalCameraButton != nullptr &&
                            focusCarButton != nullptr &&
                            nearCameraButton != nullptr &&
                            internalCameraButton != nullptr &&
                            focusObjectButton != nullptr &&
                            !viewport->property("freeCamera").toBool() &&
                            !viewport->property("orbitalCamera").toBool() &&
                            viewport->property("carCameraActive").toBool() &&
                            viewport->property("cameraFocusMode")
                                            .toString() ==
                                    QStringLiteral("preset") &&
                            !freeCameraButton->property("highlighted").toBool() &&
                            orbitalCameraButton->property("enabled").toBool() &&
                            !orbitalCameraButton->property("highlighted").toBool() &&
                            focusCarButton->property("enabled").toBool() &&
                            focusCarButton->property("highlighted").toBool() &&
                            nearCameraButton->property("enabled").toBool() &&
                            internalCameraButton->property("enabled").toBool() &&
                            freeCameraButton->property("text").toString() ==
                                    QStringLiteral("Free") &&
                            orbitalCameraButton->property("text").toString() ==
                                    QStringLiteral("Orbital") &&
                            focusCarButton->property("text").toString() ==
                                    QStringLiteral("Far") &&
                            nearCameraButton->property("text").toString() ==
                                    QStringLiteral("Near") &&
                            internalCameraButton->property("text").toString() ==
                                    QStringLiteral("Internal") &&
                            internalCameraButton->property("width").toDouble() +
                                            0.5 >=
                                    internalCameraButton
                                            ->property("implicitWidth")
                                            .toDouble() &&
                            !focusObjectButton->property("enabled").toBool();
                    const auto cameraTelemetryText = [](QVector3D position) {
                        const auto coordinate = [](float value) {
                            const double normalized =
                                    std::abs(value) < 0.005f ? 0.0 : value;
                            return QString::number(normalized, 'f', 2);
                        };
                        return QStringLiteral("Camera pos: X %1   Y %2   Z %3")
                                .arg(coordinate(position.x()),
                                     coordinate(position.y()),
                                     coordinate(position.z()));
                    };
                    freeCameraUiValid &=
                            viewCamera != nullptr &&
                            scriptedTelemetryText != nullptr &&
                            scriptedTelemetryText->property("text")
                                            .toString().startsWith(
                                    cameraTelemetryText(
                                            viewCamera
                                                    ->property("scenePosition")
                                                    .value<QVector3D>())) &&
                            scriptedTelemetryText->property("text")
                                    .toString().contains(
                                            QStringLiteral("Target: "));
                    const QString customTelemetryScript =
                            QStringLiteral("Camera X {camera.x:1}");
                    const qreal telemetryOriginalWidth =
                            root->property("width").toReal();
                    const qreal telemetryOriginalHeight =
                            root->property("height").toReal();
                    root->setProperty("width", 1240);
                    root->setProperty("height", 580);
                    QCoreApplication::processEvents();
                    bool telemetryEditorValid =
                            QMetaObject::invokeMethod(
                                    editTelemetryButton, "clicked");
                    QCoreApplication::processEvents();
                    bool telemetryComboCompactValid = telemetryEditorValid;
                    root->setProperty("width", telemetryOriginalWidth);
                    root->setProperty("height", telemetryOriginalHeight);
                    QCoreApplication::processEvents();
                    telemetryEditorValid &=
                            telemetryComboCompactValid &&
                            telemetryEditorDialog->property("visible")
                                    .toBool() &&
                            telemetryScriptEditor->property("text")
                                            .toString() ==
                                    viewer.defaultTelemetryScript() &&
                            telemetryScriptEditor->setProperty(
                                    "text", customTelemetryScript);
                    QCoreApplication::processEvents();
                    // the caret moving (a selection dragged) never moves
                    // the editor: the reference below follows the word at
                    // the caret, in a place of fixed size
                    {
                        auto *const editorItem = qobject_cast<QQuickItem *>(telemetryScriptEditor);
                        const auto editorY = [editorItem] { return editorItem->mapToScene(QPointF(0, 0)).y(); };
                        const qreal before = editorY();
                        bool still = true;
                        const int length = telemetryScriptEditor->property("text").toString().size();
                        for (int at = 0; at <= length; at += std::max(1, length / 12)) {
                            telemetryScriptEditor->setProperty("cursorPosition", at);
                            QCoreApplication::processEvents();
                            still &= std::abs(editorY() - before) < 0.5;
                        }
                        if (!still) std::cerr << "the telemetry editor moved as the caret moved\n";
                        telemetryEditorValid &= still;
                    }
                    const QVector3D telemetryCameraPosition =
                            viewCamera->property("scenePosition")
                                    .value<QVector3D>();
                    telemetryEditorValid &=
                            telemetryScriptPreview->property("text")
                                            .toString() ==
                                    viewer.renderTelemetry(
                                            customTelemetryScript,
                                            telemetryCameraPosition) &&
                            QMetaObject::invokeMethod(
                                    telemetryEditorDialog, "accept");
                    QCoreApplication::processEvents();
                    telemetryEditorValid &=
                            viewer.telemetryScript() ==
                                    customTelemetryScript &&
                            scriptedTelemetryText->property("text")
                                            .toString() ==
                                    viewer.renderTelemetry(
                                            customTelemetryScript,
                                            telemetryCameraPosition);
                    viewer.setTelemetryScript(
                            viewer.defaultTelemetryScript());
                    QCoreApplication::processEvents();
                    freeCameraUiValid &= telemetryEditorValid &&
                            scriptedTelemetryText->property("text")
                                            .toString().startsWith(
                                    cameraTelemetryText(
                                            viewCamera
                                                    ->property("scenePosition")
                                                    .value<QVector3D>())) &&
                            scriptedTelemetryText->property("text")
                                    .toString().contains(
                                            QStringLiteral("Target: "));
                    const QString previousCondition =
                            controller.conditionScript();
                    controller.setConditionScript(
                            QStringLiteral("car.x >= -10000000"));
                    QCoreApplication::processEvents();
                    const QString acceptedTelemetry =
                            scriptedTelemetryText->property("text").toString();
                    controller.setConditionScript(
                            QStringLiteral("car.x < -10000000"));
                    QCoreApplication::processEvents();
                    const QString rejectedTelemetry =
                            scriptedTelemetryText->property("text").toString();
                    controller.setConditionScript(previousCondition);
                    QCoreApplication::processEvents();
                    const auto conditionColor = [](const QString &text) {
                        const qsizetype start = text.indexOf(
                                QStringLiteral("<span style=\"color:"));
                        if (start < 0) return QString{};
                        const qsizetype colorStart = start + 19;
                        const qsizetype end = text.indexOf(
                                QStringLiteral("\">"), colorStart);
                        return end < 0 ? QString{}
                                       : text.mid(colorStart, end - colorStart);
                    };
                    freeCameraUiValid &=
                            acceptedTelemetry.contains(
                                    QStringLiteral("Conditions: ")) &&
                            rejectedTelemetry.contains(
                                    QStringLiteral("Conditions: ")) &&
                            !conditionColor(acceptedTelemetry).isEmpty() &&
                            !conditionColor(rejectedTelemetry).isEmpty() &&
                            conditionColor(acceptedTelemetry) !=
                                    conditionColor(rejectedTelemetry);
                    if (!freeCameraUiValid) {
                        std::cerr
                                << "camera UI initial state: loaded="
                                << viewer.loaded()
                                << ", available="
                                << viewer.carCameraAvailable()
                                << ", preset=" << viewer.cameraPreset()
                                << ", free="
                                << (viewport != nullptr
                                            ? viewport->property("freeCamera")
                                                      .toBool()
                                            : false)
                                << ", active="
                                << (viewport != nullptr
                                            ? viewport->property("carCameraActive")
                                                      .toBool()
                                            : false)
                                << ", mode="
                                << (viewport != nullptr
                                            ? viewport->property("cameraFocusMode")
                                                      .toString()
                                                      .toStdString()
                                            : std::string("missing"))
                                << ", buttons="
                                << (freeCameraButton != nullptr) << '/'
                                << (orbitalCameraButton != nullptr) << '/'
                                << (focusCarButton != nullptr) << '/'
                                << (nearCameraButton != nullptr) << '/'
                                << (internalCameraButton != nullptr)
                                << ", highlights="
                                << (freeCameraButton != nullptr
                                            ? freeCameraButton
                                                      ->property("highlighted")
                                                      .toBool()
                                            : false)
                                << '/'
                                << (focusCarButton != nullptr
                                            ? focusCarButton
                                                      ->property("highlighted")
                                                      .toBool()
                                            : false)
                                << '\n';
                    }
                    if (freeCameraUiValid) {
                        const qint64 rewindTick = viewer.currentTick();
                        const bool rewindPlaying = viewer.playing();
                        for (const char *mode : {"enableFreeCamera",
                                                 "enableOrbitalCamera",
                                                 "focusCurrentCar"}) {
                            viewer.setCurrentTick(100);
                            QMetaObject::invokeMethod(viewport, mode);
                            viewport->setProperty("hasObjectFocus", true);
                            viewer.jumpToStart();
                            freeCameraUiValid &= viewport->property("hasObjectFocus").toBool();
                            viewer.setCurrentTick(100);
                            freeCameraUiValid &= jumpStart &&
                                    QMetaObject::invokeMethod(jumpStart, "clicked") &&
                                    viewer.currentTick() == 0 && !viewer.playing() &&
                                    !viewport->property("freeCamera").toBool() &&
                                    !viewport->property("orbitalCamera").toBool() &&
                                    !viewport->property("hasObjectFocus").toBool() &&
                                    viewport->property("cameraTarget").value<QVector3D>() ==
                                            viewer.carCameraTarget();
                        }
                        viewer.setCurrentTick(rewindTick);
                        if (rewindPlaying) viewer.play();
                        const double orbitalYawBefore =
                                viewport->property("orbitYaw").toDouble();
                        const double orbitalPitchBefore =
                                viewport->property("orbitPitch").toDouble();
                        const double orbitalDistanceBefore =
                                viewport->property("orbitDistance").toDouble();
                        QVariant zoomed;
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        orbitalCameraButton, "clicked") &&
                                viewport->property("orbitalCamera").toBool() &&
                                !viewport->property("freeCamera").toBool() &&
                                !viewport->property("carCameraActive").toBool() &&
                                viewport->property("cameraFocusMode")
                                                .toString() ==
                                        QStringLiteral("orbital") &&
                                orbitalCameraButton
                                        ->property("highlighted").toBool() &&
                                viewport->property("cameraTarget")
                                                .value<QVector3D>() ==
                                        viewer.carPosition() &&
                                QMetaObject::invokeMethod(
                                        viewport, "beginViewRotation") &&
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "updateViewRotation",
                                        Q_ARG(QVariant, QVariant(12.0)),
                                        Q_ARG(QVariant, QVariant(-7.0))) &&
                                std::abs(viewport->property("orbitYaw").toDouble()
                                         - (orbitalYawBefore - 12.0)) < 0.001 &&
                                std::abs(viewport->property("orbitPitch").toDouble()
                                         - (orbitalPitchBefore + 7.0)) < 0.001 &&
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "zoomOrbit",
                                        Q_RETURN_ARG(QVariant, zoomed),
                                        Q_ARG(QVariant, QVariant(120.0))) &&
                                zoomed.toBool() &&
                                viewport->property("orbitDistance").toDouble() <
                                        orbitalDistanceBefore &&
                                QMetaObject::invokeMethod(
                                        focusCarButton, "clicked") &&
                                !viewport->property("orbitalCamera").toBool() &&
                                viewport->property("carCameraActive").toBool() &&
                                viewport->property("cameraFocusMode")
                                                .toString() ==
                                        QStringLiteral("preset");
                    }
                    if (freeCameraUiValid) {
                        const QVector3D carTargetBeforeFree =
                                viewport->property("cameraTarget")
                                        .value<QVector3D>();
                        const QVector3D carCameraPositionBeforeFree =
                                viewer.carCameraPosition();
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "enableFreeCamera") &&
                                viewport->property("freeCamera").toBool() &&
                                viewport->property("cameraFocusMode")
                                                .toString() ==
                                        QStringLiteral("free") &&
                                (viewport->property("cameraTarget")
                                         .value<QVector3D>() -
                                 carTargetBeforeFree)
                                                .lengthSquared() <
                                        0.0001f &&
                                (viewport->property("freeCameraPosition")
                                         .value<QVector3D>() -
                                 carCameraPositionBeforeFree)
                                                .lengthSquared() <
                                        0.0001f;
                        const QVector3D freePositionBeforeLook =
                                viewport->property("freeCameraPosition")
                                        .value<QVector3D>();
                        const QVector3D freeTargetBeforeLook =
                                viewport->property("cameraTarget")
                                        .value<QVector3D>();
                        const double yawBeforeFreeLook =
                                viewport->property("orbitYaw").toDouble();
                        viewport->setProperty(
                                "orbitYaw", yawBeforeFreeLook + 20.0);
                        QCoreApplication::processEvents();
                        freeCameraUiValid &=
                                viewport->property("freeCameraPosition")
                                                .value<QVector3D>() ==
                                        freePositionBeforeLook &&
                                (viewCamera->property("scenePosition")
                                         .value<QVector3D>() -
                                 freePositionBeforeLook)
                                                .lengthSquared() <
                                        0.0001f &&
                                scriptedTelemetryText
                                                ->property("text")
                                                .toString().startsWith(
                                        cameraTelemetryText(
                                                freePositionBeforeLook)) &&
                                (viewport->property("cameraTarget")
                                         .value<QVector3D>() -
                                 freeTargetBeforeLook)
                                                .lengthSquared() >
                                        0.0001f;
                        viewport->setProperty(
                                "orbitYaw", yawBeforeFreeLook);
                        QCoreApplication::processEvents();
                        const double pitchBeforeFreeLook =
                                viewport->property("orbitPitch").toDouble();
                        QVariant rotationUpdated;
                        QVariant rotationStepped;
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport, "beginViewRotation") &&
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "updateViewRotation",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                rotationUpdated),
                                        Q_ARG(QVariant, QVariant(20.0)),
                                        Q_ARG(QVariant, QVariant(10.0))) &&
                                std::abs(
                                        viewport
                                                        ->property(
                                                                "viewRotationTargetYaw")
                                                        .toDouble() -
                                        (yawBeforeFreeLook - 10.0)) < 0.001 &&
                                std::abs(
                                        viewport
                                                        ->property(
                                                                "viewRotationTargetPitch")
                                                        .toDouble() -
                                        (pitchBeforeFreeLook - 5.0)) < 0.001 &&
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "stepViewRotation",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                rotationStepped),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(1.0 / 60.0))) &&
                                rotationStepped.toBool() &&
                                viewport->property("orbitYaw").toDouble() <
                                        yawBeforeFreeLook &&
                                viewport->property("orbitYaw").toDouble() >
                                        yawBeforeFreeLook - 10.0;
                        viewport->setProperty(
                                "orbitYaw", yawBeforeFreeLook);
                        viewport->setProperty(
                                "orbitPitch", pitchBeforeFreeLook);
                        QMetaObject::invokeMethod(
                                viewport, "beginViewRotation");
                        QVariant movementAccepted;
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "setFreeMovement",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                movementAccepted),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(
                                                        QStringLiteral(
                                                                "forward"))),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(true))) &&
                                movementAccepted.toBool();
                        const double movementStart =
                                viewport->property("freeMoveStartedAt")
                                        .toDouble();
                        const QVector3D movementTarget =
                                viewport->property("freeCameraTarget")
                                        .value<QVector3D>();
                        QVariant movementStepped;
                        freeCameraUiValid &=
                                movementStart > 0.0 &&
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "stepFreeCameraMovement",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                movementStepped),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(
                                                        movementStart +
                                                        1000.0))) &&
                                movementStepped.toBool();
                        const double firstMovementSpeed =
                                viewport->property("freeMoveSpeed")
                                        .toDouble();
                        const QVector3D movedTarget =
                                viewport->property("freeCameraTarget")
                                        .value<QVector3D>();
                        freeCameraUiValid &=
                                firstMovementSpeed >= 38.9 &&
                                (movedTarget - movementTarget)
                                                .lengthSquared() >
                                        0.000001f;
                        QVariant movementChanged;
                        QVariant movementReleased;
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "setFreeMovement",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                movementChanged),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(
                                                        QStringLiteral(
                                                                "right"))),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(true))) &&
                                movementChanged.toBool() &&
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "setFreeMovement",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                movementReleased),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(
                                                        QStringLiteral(
                                                                "forward"))),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(false))) &&
                                movementReleased.toBool() &&
                                viewport->property("freeMoveSpeed")
                                                .toDouble() ==
                                        firstMovementSpeed &&
                                viewport->property("freeMoveStartedAt")
                                                .toDouble() ==
                                        movementStart;
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "stepFreeCameraMovement",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                movementStepped),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(
                                                        movementStart +
                                                        2000.0))) &&
                                viewport->property("freeMoveSpeed")
                                                .toDouble() >
                                        firstMovementSpeed;
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "setFreeMovement",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                movementReleased),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(
                                                        QStringLiteral(
                                                                "right"))),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(false))) &&
                                !viewport->property("freeMoveRight")
                                         .toBool() &&
                                viewport->property("freeMoveSpeed")
                                                .toDouble() == 0.0;

                        const QVector3D objectCenter(
                                17.0f, 9.0f, -6.0f);
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "focusCuboid",
                                        Q_ARG(
                                                QVariant,
                                                QVariant::fromValue(
                                                        objectCenter)),
                                        Q_ARG(
                                                QVariant,
                                                QVariant::fromValue(
                                                        QVector3D(
                                                                4.0f,
                                                                5.0f,
                                                                6.0f)))) &&
                                viewport->property("cuboidFocused")
                                        .toBool() &&
                                viewport->property("hasObjectFocus")
                                        .toBool() &&
                                viewport->property("cameraTarget")
                                                .value<QVector3D>() ==
                                        objectCenter &&
                                focusObjectButton->property("enabled")
                                        .toBool();
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "enableFreeCamera") &&
                                (viewport->property("cameraTarget")
                                         .value<QVector3D>() -
                                 objectCenter)
                                                .lengthSquared() <
                                        0.0001f;
                        const QVector3D independentFreeTarget =
                                viewport->property("cameraTarget")
                                        .value<QVector3D>();
                        const qint64 tickBeforeFreeCameraCheck =
                                viewer.currentTick();
                        if (viewer.tickCount() > 1) {
                            viewer.setCurrentTick(
                                    tickBeforeFreeCameraCheck == 0 ? 1 : 0);
                            QCoreApplication::processEvents();
                            freeCameraUiValid &=
                                    (viewport->property("cameraTarget")
                                             .value<QVector3D>() -
                                     independentFreeTarget)
                                                    .lengthSquared() <
                                            0.0001f;
                            viewer.setCurrentTick(
                                    tickBeforeFreeCameraCheck);
                            QCoreApplication::processEvents();
                        }
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "setFreeMovement",
                                        Q_RETURN_ARG(
                                                QVariant,
                                                movementChanged),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(
                                                        QStringLiteral(
                                                                "up"))),
                                        Q_ARG(
                                                QVariant,
                                                QVariant(true))) &&
                                movementChanged.toBool() &&
                                viewport->property("freeMoveUp").toBool() &&
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "focusLastObject") &&
                                !viewport->property("freeMoveForward")
                                         .toBool() &&
                                !viewport->property("freeMoveBackward")
                                         .toBool() &&
                                !viewport->property("freeMoveLeft").toBool() &&
                                !viewport->property("freeMoveRight").toBool() &&
                                !viewport->property("freeMoveUp").toBool() &&
                                !viewport->property("freeMoveDown").toBool() &&
                                viewport->property("freeMoveSpeed")
                                                .toDouble() == 0.0 &&
                                viewport->property("cameraTarget")
                                                .value<QVector3D>() ==
                                        objectCenter &&
                                QMetaObject::invokeMethod(
                                        viewport,
                                        "focusCurrentCar") &&
                                !viewport->property("freeCamera").toBool() &&
                                !viewport->property("cuboidFocused")
                                         .toBool() &&
                                !viewport->property("orbitalCamera")
                                         .toBool() &&
                                viewport->property("cameraFocusMode")
                                                .toString() ==
                                        QStringLiteral("preset") &&
                                viewport->property("cameraTarget")
                                                .value<QVector3D>() ==
                                        viewer.carCameraTarget();
                    }
                    if (freeCameraUiValid) {
                        freeCameraUiValid &=
                                QMetaObject::invokeMethod(
                                        viewport, "enableFreeCamera") &&
                                viewport->property("freeCamera").toBool();
                        viewport->setProperty("orbitYaw", 35.0);
                        viewport->setProperty("orbitPitch", -20.0);
                        viewport->setProperty("orbitDistance", 38.0);
                        QMetaObject::invokeMethod(
                                viewport, "beginViewRotation");
                        QCoreApplication::processEvents();
                    }
                    const bool manualDrivingUi =
                            playbackDock != nullptr &&
                            playbackDock->width() >= 285.0 &&
                            takeoverControlValid &&
                            manualDriveStatus != nullptr &&
                            !manualDriveStatus->isVisible() &&
                            manualInputFocus != nullptr &&
                            raceAction(Qt::Key_Left) == QStringLiteral("left") &&
                            raceAction(Qt::Key_Right) == QStringLiteral("right") &&
                            raceAction(Qt::Key_Up) == QStringLiteral("accelerate") &&
                            raceAction(Qt::Key_Down) == QStringLiteral("brake") &&
                            raceAction(Qt::Key_Escape).isEmpty() &&
                            raceAction(Qt::Key_Delete) == QStringLiteral("restart") &&
                            raceAction(Qt::Key_Return) == QStringLiteral("respawn") &&
                            raceAction(Qt::Key_Enter) == QStringLiteral("respawn") &&
                            raceAction(Qt::Key_Backspace) == QStringLiteral("respawn") &&
                            freeCameraUiValid;
                    const qreal originalWindowWidth =
                            root->property("width").toReal();
                    root->setProperty("width", 1240);
                    QCoreApplication::processEvents();
                    bool renderPickerInInspector = false;
                    for (QQuickItem *item = renderModeSelector;
                         item != nullptr; item = item->parentItem()) {
                        if (item == graphicsInspector)
                            renderPickerInInspector = true;
                    }
                    const bool compactViewerHeader =
                            raceViewerHeader != nullptr &&
                            headerControlsRow != nullptr &&
                            runSelector != nullptr &&
                            renderModeSelector != nullptr &&
                            renderPickerInInspector &&
                            resetViewButton != nullptr &&
                            raceViewerTitleBlock != nullptr &&
                            (!raceViewerTitleBlock->isVisible() ||
                             runSelector->x() >=
                                     raceViewerTitleBlock->x() +
                                             raceViewerTitleBlock->width()) &&
                            resetViewButton->x() >=
                                    runSelector->x() + runSelector->width() &&
                            resetViewButton->x() +
                                            resetViewButton->width() <=
                                    headerControlsRow->width() + 0.1;
                    root->setProperty("width", originalWindowWidth);
                    QCoreApplication::processEvents();
                    const auto rowCenter =
                            [](const QQuickItem *item) {
                                return item != nullptr
                                        ? item->y() + item->height() * 0.5
                                        : -1.0;
                            };
                    const bool runSelectorValid =
                            raceViewerHeader != nullptr &&
                            headerControlsRow != nullptr &&
                            raceViewerTitleBlock != nullptr &&
                            trajectoryVisibilityToggle == nullptr &&
                            runSelector != nullptr &&
                            renderModeSelector != nullptr &&
                            resetViewButton != nullptr &&
                            headerControlsRow->parentItem() ==
                                    raceViewerHeader &&
                            raceViewerTitleBlock->parentItem() ==
                                    headerControlsRow &&
                            runSelector->parentItem() ==
                                    headerControlsRow &&
                            renderPickerInInspector &&
                            resetViewButton->parentItem() ==
                                    headerControlsRow &&
                            std::abs(rowCenter(raceViewerTitleBlock) -
                                     rowCenter(runSelector)) < 0.6 &&
                            std::abs(rowCenter(runSelector) -
                                     rowCenter(resetViewButton)) < 0.6 &&
                            renderModeSelector->width() >= 180.0 &&
                            runSelector->property("count").toInt() == 1 &&
                            runSelector->property("enabled").toBool();
                    viewer.setVisualStyle(
                            QStringLiteral("evaluation:window"),
                            QStringLiteral("width"), 11.83125);
                    QCoreApplication::processEvents();
                    const bool compactWidthVisible =
                            graphicsWidthField != nullptr &&
                            graphicsWidthField->property("text")
                                            .toString() == QStringLiteral("11.83");
                    if (graphicsWidthField != nullptr)
                        QMetaObject::invokeMethod(
                                graphicsWidthField, "forceActiveFocus");
                    QCoreApplication::processEvents();
                    const bool exactWidthOnFocus =
                            graphicsWidthField != nullptr &&
                            graphicsWidthField->property("text")
                                            .toString() ==
                                    QStringLiteral("11.83125");
                    viewer.setVisualStyle(
                            QStringLiteral("evaluation:window"),
                            QStringLiteral("width"), 4.0);
                    if (runSelector != nullptr)
                        QMetaObject::invokeMethod(
                                runSelector, "forceActiveFocus");
                    const bool widthFieldShowsLeadingDigits =
                            compactWidthVisible && exactWidthOnFocus;
                    // a pass never shown or hidden is like the pass before it
                    const auto passVisible = [&](int pass) {
                        return viewer.visualStyle(QStringLiteral("modifier:%1").arg(pass))
                                .value(QStringLiteral("visible"), true).toBool();
                    };
                    viewer.setVisualStyle(QStringLiteral("modifier:0"), QStringLiteral("visible"), false);
                    const bool laterPassesHidden = !passVisible(1) && !passVisible(5);
                    viewer.setVisualStyle(QStringLiteral("modifier:3"), QStringLiteral("visible"), true);
                    const bool passesFollowNearest = !passVisible(2) && passVisible(3) && passVisible(5);
                    viewer.setVisualStyle(QStringLiteral("modifier:0"), QStringLiteral("visible"), true);
                    const bool newPassesFollowPrevious =
                            laterPassesHidden && passesFollowNearest && passVisible(1) && passVisible(5);
                    const int placementTab =
                            currentPage();
                    selectPage(0);
                    QCoreApplication::processEvents();
                    // Packs folder: File > Set packs folder (a dialog).
                    // Extraction result, base script and preferences: Base,
                    // top to bottom.
                    QObject *const packsDialog = root->findChild<QObject *>(
                            QStringLiteral("packsDialog"));
                    bool globalSettingsPlacement =
                            globalSettingsVisibleAcrossTabs &&
                            packsDirectorySection != nullptr &&
                            replaySection != nullptr &&
                            baseInputScriptSection != nullptr &&
                            appearanceControls != nullptr &&
                            bruteforceTabContent != nullptr &&
                            simulationDebuggerPanel != nullptr &&
                            packsDialog != nullptr &&
                            packsDirectorySection->parent() != nullptr &&
                            root->findChildren<QObject *>(
                                        QStringLiteral(
                                                "baseInputScriptSection"))
                                            .size() == 1 &&
                            root->findChildren<QObject *>(
                                        QStringLiteral(
                                                "replayInputStatusSection"))
                                            .size() == 1 &&
                            root->findChildren<QObject *>(
                                        QStringLiteral("appearanceControls"))
                                            .size() == 1 &&
                            root->findChildren<QObject *>(
                                        QStringLiteral("openMapMenuItem"))
                                            .size() == 1 &&
                            root->findChildren<QObject *>(
                                        QStringLiteral(
                                                "extractInputsMenuItem"))
                                            .size() == 1 &&
                            root->findChild<QObject *>(
                                        QStringLiteral("replayPathField")) ==
                                    nullptr &&
                            root->findChild<QObject *>(
                                        QStringLiteral("loadMapButton")) ==
                                    nullptr &&
                            replaySection->parentItem() ==
                                    baseInputScriptSection->parentItem() &&
                            baseInputScriptSection->parentItem() ==
                                    appearanceControls->parentItem() &&
                            replaySection->y() <= baseInputScriptSection->y() &&
                            baseInputScriptSection->y() +
                                            baseInputScriptSection->height() <=
                                    appearanceControls->y();
                    selectPage(placementTab);
                    QCoreApplication::processEvents();
                    const bool baseInputScriptUiValid =
                            baseInputScriptSection != nullptr &&
                            baseInputScriptScrollView != nullptr &&
                            baseInputScriptTextArea != nullptr &&
                            baseInputScriptErrorLabel != nullptr &&
                            saveBaseInputScriptShortcut != nullptr &&
                            undoBaseInputScriptShortcut != nullptr &&
                            copyCurrentRaceInputsButton != nullptr &&
                            copyCurrentRaceInputsButton
                                     ->property("enabled").toBool() &&
                            root->findChild<QObject *>(
                                    QStringLiteral(
                                            "saveInputTrajectoryButton")) ==
                                    nullptr &&
                            root->findChild<QObject *>(
                                    QStringLiteral(
                                            "saveInputTrajectoryShortcut")) ==
                                    nullptr &&
                            !ContainsText(
                                    root,
                                    QStringLiteral("Save trajectory")) &&
                            openMapMenuItem != nullptr &&
                            extractInputsMenuItem != nullptr &&
                            replaceBaseInputScriptDialog != nullptr &&
                            !baseInputScriptTextArea
                                     ->property("readOnly")
                                     .toBool() &&
                            baseInputScriptTextArea
                                    ->property("enabled")
                                    .toBool() &&
                            baseInputScriptErrorLabel
                                    ->property("text")
                                    .toString()
                                    .isEmpty() &&
                            openMapMenuItem->property("text").toString() ==
                                    QStringLiteral("Open map or replay...") &&
                            extractInputsMenuItem
                                            ->property("text")
                                            .toString() ==
                                    QStringLiteral("Extract inputs from replay");
                    const bool bestInputsUiValid =
                            bestInputsScrollView != nullptr &&
                            bestInputsTextArea != nullptr &&
                            copyBestInputsButton != nullptr &&
                            bestInputsTextArea->property("readOnly").toBool() &&
                            copyBestInputsButton->property("text").toString() ==
                                    QStringLiteral("Copy all");
                    const bool searchControlsValid =
                            startSearchButton != nullptr &&
                            stopSearchButton != nullptr &&
                            startSearchButton->property("text").toString() ==
                                    QStringLiteral("Start") &&
                            stopSearchButton->property("text").toString() ==
                                    QStringLiteral("Stop") &&
                            !stopSearchButton->property("enabled").toBool();
                    const bool searchMetricsUiValid =
                            searchMetricsRow != nullptr &&
                            iterationsMetricCard != nullptr &&
                            iterationsMetricValue != nullptr &&
                            throughputMetricCard != nullptr &&
                            throughputMetricValue != nullptr &&
                            elapsedMetricCard != nullptr &&
                            elapsedMetricValue != nullptr &&
                            !searchMetricsRow->isVisible() &&
                            std::abs(iterationsMetricCard->height() -
                                     throughputMetricCard->height()) < 0.1 &&
                            std::abs(throughputMetricCard->height() -
                                     elapsedMetricCard->height()) < 0.1 &&
                            iterationsMetricValue->property("text")
                                    .toString().isEmpty() &&
                            throughputMetricValue->property("text")
                                    .toString().isEmpty() &&
                            elapsedMetricValue->property("text")
                                    .toString().isEmpty();
                    const bool removedSectionDescriptions =
                            !ContainsText(
                                    root,
                                    QStringLiteral("Build an ordered pipeline")) &&
                            !ContainsText(
                                    root,
                                    QStringLiteral("Choose what makes one")) &&
                            !ContainsText(
                                    root,
                                    QStringLiteral("Choose how iterations")) &&
                            !ContainsText(
                                    root,
                                    QStringLiteral("Runs continuously until"));
                    const bool automaticPacksUi =
                            autoPacksSuggestion != nullptr &&
                            autoPacksSuggestionText != nullptr &&
                            autoPacksSuggestionText->property("text")
                                    .toString() ==
                                    QStringLiteral(
                                            "This location was found "
                                            "automatically and should work. "
                                            "Apply?") &&
                            applyAutoPacks != nullptr &&
                            applyAutoPacks->property("text").toString() ==
                                    QStringLiteral("Apply");
                    selectPage(3);
                    QCoreApplication::processEvents();
                    // Devices: a row each (the CPU first), its settings opened from its row
                    const auto deviceItem = [root](const QString &name) {
                        return FindVisualItem(qobject_cast<QQuickWindow *>(root)->contentItem(), name);
                    };
                    QQuickItem *const cpuRow = deviceItem(QStringLiteral("searchDevice_cpu"));
                    QQuickItem *const cpuName = deviceItem(QStringLiteral("searchDeviceName_cpu"));
                    QQuickItem *const cpuSummary = deviceItem(QStringLiteral("searchDeviceSummary_cpu"));
                    QQuickItem *const cpuCheck = deviceItem(QStringLiteral("searchDeviceCheck_cpu"));
                    bool backendSelectorValid =
                            searchDevices != nullptr && cpuRow != nullptr && cpuRow->isVisible() &&
                            cpuName != nullptr && !cpuName->property("text").toString().isEmpty() &&
                            cpuCheck != nullptr &&
                            cpuCheck->property("checked").toBool() ==
                                    controller.searchDeviceIds().split(',').contains(QStringLiteral("cpu")) &&
                            randomizeSeedsOnStartCheckBox != nullptr &&
                            randomizeSeedsOnStartCheckBox
                                    ->property("checked")
                                    .toBool() &&
                            simulationHorizonField != nullptr &&
                            simulationHorizonField
                                            ->property("dragStep")
                                            .toDouble() == 10.0 &&
                            !simulationHorizonField
                                     ->property("liveScrub")
                                     .toBool();
                    if (!backendSelectorValid)
                        std::cerr << "devices: the CPU row is missing or wrong: list " << (searchDevices != nullptr)
                                  << ", row " << (cpuRow != nullptr) << (cpuRow && cpuRow->isVisible())
                                  << ", name " << (cpuName ? qPrintable(cpuName->property("text").toString()) : "none")
                                  << ", tick " << (cpuCheck ? cpuCheck->property("checked").toBool() : false)
                                  << " devices " << qPrintable(controller.searchDeviceIds()) << '\n';
                    if (backendSelectorValid) {
                        controller.setSimulationBackendId(
                                QStringLiteral("multi-threaded-cpu"));
                        forevertas::app::AppPreferences::Instance().setCpuWorkerCount(
                                QStringLiteral("2"));
                        searchDevices->setProperty("openId", QStringLiteral("cpu"));
                        SettleQuickLayout();
                        QQuickItem *const cpuWorkerSettings = deviceItem(QStringLiteral("cpuWorkerSettings"));
                        QQuickItem *const cpuWorkerCountField = deviceItem(QStringLiteral("cpuWorkerCountField"));
                        backendSelectorValid =
                                cpuCheck->property("checked").toBool() &&
                                cpuSummary != nullptr &&
                                cpuSummary->property("text").toString().contains(QStringLiteral("2 threads")) &&
                                cpuWorkerSettings != nullptr &&
                                cpuWorkerSettings->isVisible() &&
                                cpuWorkerCountField != nullptr &&
                                cpuWorkerCountField->property("text").toString() ==
                                        QStringLiteral("2");
                        if (!backendSelectorValid)
                            std::cerr << "devices: the CPU row's settings: summary "
                                      << (cpuSummary ? qPrintable(cpuSummary->property("text").toString()) : "none")
                                      << ", workers shown " << (cpuWorkerSettings && cpuWorkerSettings->isVisible())
                                      << ", tick " << cpuCheck->property("checked").toBool() << ", field "
                                      << (cpuWorkerCountField ? qPrintable(cpuWorkerCountField->property("text").toString()) : "none")
                                      << '\n';
                        // Reference: one thread, no thread setting
                        controller.setCpuReference(true);
                        SettleQuickLayout();
                        backendSelectorValid &=
                                cpuSummary->property("text").toString().contains(QStringLiteral("Reference")) &&
                                !cpuWorkerSettings->isVisible();
                        if (!backendSelectorValid) std::cerr << "devices: Reference on the CPU row\n";
                        controller.setCpuReference(false);
                        // unticked: no search
                        controller.setDeviceUsed(QStringLiteral("cpu"), false);
                        QCoreApplication::processEvents();
                        backendSelectorValid &= !cpuCheck->property("checked").toBool() && !controller.canStart();
                        if (!backendSelectorValid) std::cerr << "devices: unticking the CPU\n";
                        controller.setDeviceUsed(QStringLiteral("cpu"), true);
                        QCoreApplication::processEvents();
#if FOREVERVALIDATOR_HAS_CUDA
                        if (backendSelectorValid) {
                            controller.setSimulationBackendId(
                                    QStringLiteral("cuda"));
                            searchDevices->setProperty("openId", QStringLiteral("cuda"));
                            // The settings shown for CUDA are placed at the
                            // next polish: the field's place below the
                            // checkbox is read after it.
                            SettleQuickLayout();
                            QQuickItem *const cudaParallelSampleSettings =
                                    deviceItem(QStringLiteral("cudaParallelSampleSettings"));
                            QQuickItem *const cudaParallelSampleCountField =
                                    deviceItem(QStringLiteral("cudaParallelSampleCountField"));
                            QQuickItem *const cudaCalibrationCheckBox = deviceItem(QStringLiteral("cudaCalibrationCheckBox"));
                            backendSelectorValid =
                                    cudaParallelSampleSettings != nullptr &&
                                    cudaParallelSampleSettings->isVisible() &&
                                    cudaParallelSampleCountField != nullptr &&
                                    cudaParallelSampleCountField
                                                    ->property("text")
                                                    .toString() ==
                                            QStringLiteral("256") &&
                                    cudaCalibrationCheckBox != nullptr &&
                                    cudaCalibrationCheckBox->isVisible() &&
                                    cudaParallelSampleSettings->y() >=
                                            cudaCalibrationCheckBox->y() +
                                                    cudaCalibrationCheckBox->height() &&
                                    !cudaCalibrationCheckBox
                                             ->property("checked")
                                             .toBool();
                            forevertas::app::AppPreferences::Instance().setCudaCalibrationEnabled(true);
                            forevertas::app::AppPreferences::Instance().setCudaParallelSampleCount(
                                    QStringLiteral("512"));
                            QCoreApplication::processEvents();
                            backendSelectorValid &=
                                    cudaCalibrationCheckBox
                                            ->property("checked")
                                            .toBool() &&
                                    !cudaParallelSampleSettings->isEnabled() &&
                                    cudaParallelSampleCountField
                                                    ->property("text")
                                                    .toString() ==
                                            QStringLiteral("512");
                        }
#endif
#if FOREVERVALIDATOR_HAS_HIP
                        controller.setSimulationBackendId(
                                QStringLiteral("hip"));
                        searchDevices->setProperty("openId", QStringLiteral("hip"));
                        forevertas::app::AppPreferences::Instance().setHipParallelSampleCount(
                                QStringLiteral("128"));
                        SettleQuickLayout();
                        auto *const hipBatch = deviceItem(QStringLiteral("hipParallelSampleSettings"));
                        auto *const hipCalibration = deviceItem(QStringLiteral("hipCalibrationCheckBox"));
                        auto *const hipBatchField = deviceItem(QStringLiteral("hipParallelSampleCountField"));
                        backendSelectorValid &=
                                hipBatch && hipBatch->isVisible() &&
                                hipBatchField &&
                                hipBatchField->property("text").toString() ==
                                        QStringLiteral("128") &&
                                hipCalibration && hipCalibration->isVisible();
                        if (hipCalibration) {
                            forevertas::app::AppPreferences::Instance().setHipCalibrationEnabled(true);
                            QCoreApplication::processEvents();
                            backendSelectorValid &= hipCalibration
                                                            ->property("checked")
                                                            .toBool();
                            forevertas::app::AppPreferences::Instance().setHipCalibrationEnabled(false);
                        }
#endif
                        searchDevices->setProperty("openId", QString());
                        controller.setSimulationBackendId(
                                QStringLiteral("reference"));
                        QCoreApplication::processEvents();
                    }
                    const bool algorithmSelectorsValid =
                            searchAlgorithmCombo != nullptr &&
                            modifierComposition != nullptr &&
                            modifierPassSelector != nullptr &&
                            addModifierButton != nullptr &&
                            evaluationTargetCombo != nullptr &&
                            firstTargetIcon != nullptr &&
                            customTargetIcon != nullptr &&
                            firstTargetIcon->property("text").toString() ==
                                    QStringLiteral("Speed") &&
                            customTargetIcon->property("text").toString() ==
                                    QStringLiteral("Custom") &&
                            evaluationRaceOverlay != nullptr &&
                            evaluationOverlayShapes != nullptr &&
                            evaluationWindowPath != nullptr &&
                            !evaluationOverlayShapes
                                     ->property("asynchronous").toBool() &&
                            scriptedTelemetryText->property("text")
                                    .toString().contains(
                                            QStringLiteral("Target: ")) &&
                            !evaluationTargetCombo->property("visible")
                                     .toBool() &&
                            searchAlgorithmCombo->property("count").toInt() ==
                                    3 &&
                            modifierComposition
                                            ->property("firstPassOptionCount")
                                            .toInt() == 5 &&
                            modifierPassSelector->property("count").toInt() == 1 &&
                            evaluationTargetCombo->property("count").toInt() ==
                                    12 &&
                            searchAlgorithmCombo->property("currentValue")
                                            .toString() ==
                                    QStringLiteral("basic-brute-force") &&
                            searchAlgorithmCombo->property("displayText")
                                            .toString() ==
                                    QStringLiteral("Basic bruteforce") &&
                            modifierComposition
                                            ->property("firstPassSelectedId")
                                            .toString() ==
                                    QStringLiteral("random-steering") &&
                            evaluationTargetCombo->property("currentValue")
                                            .toString() ==
                                    QStringLiteral("velocity") &&
                            basicBruteForceSettings != nullptr &&
                            autoPromoteBestSwitch != nullptr &&
                            autoPromoteBestSwitch   // on by default
                                     ->property("checked")
                                     .toBool() &&
                            modifierComposition
                                    ->property("firstPassSettingsLoaded")
                                    .toBool() &&
                            velocitySettings != nullptr;
                    controller.setSearchAlgorithmSetting(
                            QStringLiteral("autoPromoteBest"),
                            QStringLiteral("true"));
                    QCoreApplication::processEvents();
                    const bool autoPromoteBestValid =
                            autoPromoteBestSwitch != nullptr &&
                            autoPromoteBestSwitch
                                    ->property("checked")
                                    .toBool();
                    // (the attempts to collect: only while building on the best)
                    QObject *const collectAttemptsField =
                            root->findChild<QObject *>(QStringLiteral("collectAttemptsField"));
                    bool collectAttemptsValid = collectAttemptsField != nullptr &&
                            collectAttemptsField->property("visible").toBool() &&
                            collectAttemptsField->property("value").toString() == QStringLiteral("0");
                    controller.setSearchAlgorithmSetting(
                            QStringLiteral("autoPromoteBest"),
                            QStringLiteral("false"));
                    QCoreApplication::processEvents();
                    collectAttemptsValid = collectAttemptsValid &&
                            !collectAttemptsField->property("visible").toBool();
                    controller.setSearchAlgorithmId(
                            QStringLiteral("tree-search"));
                    QCoreApplication::processEvents();
                    QObject *const treeSearchSettings =
                            root->findChild<QObject *>(QStringLiteral(
                                    "treeSearchSettings"));
                    QObject *const treeSegmentCountField =
                            root->findChild<QObject *>(QStringLiteral(
                                    "treeSegmentCountField"));
                    QObject *const treeSearchSummary =
                            root->findChild<QObject *>(QStringLiteral(
                                    "treeSearchSummary"));
                    QObject *const treeLeafCountField =
                            root->findChild<QObject *>(QStringLiteral(
                                    "treeLeafCountField"));
                    QObject *const treeUnbranchedSegmentsCombo =
                            root->findChild<QObject *>(QStringLiteral(
                                    "treeUnbranchedSegmentsCombo"));
                    QObject *const treeBranchedSegmentCountField =
                            root->findChild<QObject *>(QStringLiteral(
                                    "treeBranchedSegmentCountField"));
                    QObject *const treeMigrationSecondsField =
                            root->findChild<QObject *>(QStringLiteral(
                                    "treeMigrationSecondsField"));
                    QQuickItem *const treeAdvancedOptions =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(QStringLiteral(
                                            "treeAdvancedOptions")));
                    bool treeSearchSettingsValid =
                            treeSearchSettings != nullptr &&
                            treeSegmentCountField != nullptr &&
                            treeSegmentCountField->property("value")
                                            .toString() ==
                                    QStringLiteral("4") &&
                            treeBranchedSegmentCountField != nullptr &&
                            treeBranchedSegmentCountField->property("value")
                                            .toString() ==
                                    QStringLiteral("1") &&
                            treeMigrationSecondsField != nullptr &&
                            treeMigrationSecondsField->property("value")
                                            .toString() ==
                                    QStringLiteral("5") &&
                            treeLeafCountField != nullptr &&
                            treeLeafCountField->property("value")
                                            .toString() ==
                                    QStringLiteral("0") &&
                            treeUnbranchedSegmentsCombo != nullptr &&
                            treeUnbranchedSegmentsCombo
                                            ->property("value")
                                            .toString() ==
                                    QStringLiteral("keep") &&
                            treeSearchSummary != nullptr &&
                            treeSearchSummary->property("text")
                                    .toString()
                                    .contains(QStringLiteral(
                                            "Local search")) &&
                            treeSearchSummary->property("text")
                                    .toString()
                                    .contains(QStringLiteral("CPU")) &&
                            treeAdvancedOptions != nullptr &&
                            !treeAdvancedOptions->isVisible() &&
                            searchAlgorithmCombo->property("currentValue")
                                            .toString() ==
                                    QStringLiteral("tree-search");
                    if (treeSearchSettings != nullptr &&
                        treeAdvancedOptions != nullptr) {
                        treeSearchSettings->setProperty("showAdvanced", true);
                        QCoreApplication::processEvents();
                        treeSearchSettingsValid &=
                                treeAdvancedOptions->isVisible();
                    }
                    controller.setSearchAlgorithmId(
                            QStringLiteral("adaptive-escalation"));
                    QCoreApplication::processEvents();
                    QObject *const escalationSettings =
                            root->findChild<QObject *>(QStringLiteral(
                                    "adaptiveEscalationSearchSettings"));
                    QObject *const escalationTreesField =
                            root->findChild<QObject *>(QStringLiteral(
                                    "escalationTreesField"));
                    QObject *const escalationSummary =
                            root->findChild<QObject *>(QStringLiteral(
                                    "escalationSummary"));
                    const bool escalationSettingsValid =
                            escalationSettings != nullptr &&
                            escalationTreesField != nullptr &&
                            escalationTreesField->property("value")
                                            .toString() ==
                                    QStringLiteral("8") &&
                            escalationSummary != nullptr &&
                            escalationSummary->property("text")
                                    .toString()
                                    .contains(QStringLiteral("doubles")) &&
                            searchAlgorithmCombo->property("currentValue")
                                            .toString() ==
                                    QStringLiteral("adaptive-escalation");
                    controller.setSearchAlgorithmId(
                            QStringLiteral("basic-brute-force"));
                    QCoreApplication::processEvents();
                    const bool settingComboTextValid =
                            velocityModeCombo != nullptr &&
                            velocityModeComboContent != nullptr &&
                            velocityModeComboContent->property("text")
                                            .toString() ==
                                    QStringLiteral("Total speed") &&
                            velocityModeComboContent->property("highlighted")
                                    .toBool() &&
                            velocityModeCombo->width() >= 160.0;
                    bool configurationSectionsValid =
                            conditionsSection != nullptr &&
                            conditionScriptTextArea != nullptr &&
                            evaluationSection != nullptr &&
                            modifierSection != nullptr &&
                            searchSection != nullptr &&
                            // each in its own panel now (Target, Passes, Search)
                            evaluationSection->parentItem() !=
                                    modifierSection->parentItem() &&
                            modifierSection->parentItem() !=
                                    searchSection->parentItem() &&
                            // the Conditions in their own
                            conditionsSection->parentItem() != evaluationSection->parentItem() &&
                            !conditionsSection->isVisible() &&
                            searchSection->isVisible() &&
                            !evaluationSection->isVisible() &&
                            !modifierSection->isVisible() &&
                            evaluationSection->property("radius").toReal() >
                                    0.0 &&
                            modifierSection->property("radius").toReal() >
                                    0.0;
                    selectPage(1);
                    QCoreApplication::processEvents();
                    configurationSectionsValid &=
                            evaluationSection->isVisible() &&
                            !conditionsSection->isVisible() &&
                            !searchSection->isVisible();
                    selectPage(5);
                    QCoreApplication::processEvents();
                    configurationSectionsValid &=
                            conditionsSection->isVisible() &&
                            !evaluationSection->isVisible();
                    selectPage(2);
                    QCoreApplication::processEvents();
                    configurationSectionsValid &=
                            modifierSection->isVisible() &&
                            !evaluationSection->isVisible();
                    selectPage(3);
                    QCoreApplication::processEvents();
                    const bool comboSlotsStyled =
                            searchAlgorithmCombo != nullptr &&
                            evaluationTargetCombo != nullptr &&
                            modifierPassSelector != nullptr &&
                            searchAlgorithmCombo->property("slotStyled")
                                    .toBool() &&
                            evaluationTargetCombo->property("slotStyled")
                                    .toBool() &&
                            modifierPassSelector->property("slotStyled").toBool() &&
                            modifierComposition
                                    ->property("firstPassSlotStyled").toBool();
                    const bool modifierPassLayoutValid =
                            root->findChild<QObject *>(QStringLiteral(
                                    "modifierPassControls"))
                                    ->property("layoutValid").toBool();
                    const bool debuggerSourceTreeScrollable = [&]() {
                        if (simulationSourceTree == nullptr ||
                            simulationSourceTreeScrollBar == nullptr) {
                            return false;
                        }
                        const qreal height =
                                simulationSourceTree->property("height")
                                        .toReal();
                        const qreal contentHeight =
                                simulationSourceTree
                                        ->property("contentHeight")
                                        .toReal();
                        const qreal maximumContentY =
                                std::max<qreal>(0.0, contentHeight - height);
                        const bool overflowState =
                                maximumContentY > 1.0 &&
                                simulationSourceTree
                                        ->property("interactive")
                                        .toBool() &&
                                simulationSourceTreeScrollBar
                                                ->property("size")
                                                .toReal() < 0.999;
                        simulationSourceTree->setProperty(
                                "contentY", maximumContentY);
                        QCoreApplication::processEvents();
                        const bool movedToEnd =
                                simulationSourceTree
                                        ->property("contentY")
                                        .toReal() > 1.0;
                        simulationSourceTree->setProperty("contentY", 0.0);
                        QCoreApplication::processEvents();
                        return overflowState && movedToEnd;
                    }();
                    // Code's expand button fills the window with the Code
                    // panel (over the race view) and gives it back.
                    const bool codeExpansionValid = [&]() {
                        auto *const viewport = root->findChild<QQuickItem *>(
                                QStringLiteral("raceViewport"));
                        if (simulationDebuggerPanel == nullptr ||
                            viewport == nullptr || dockLayout == nullptr ||
                            settingsPanel == nullptr ||
                            toggleCodeEditorExpansionButton == nullptr ||
                            simulationCodeViewer == nullptr ||
                            bruteforceTabContent == nullptr) {
                            return false;
                        }
                        const int originalWidth =
                                root->property("width").toInt();
                        const int originalHeight =
                                root->property("height").toInt();
                        QString group;
                        QMetaObject::invokeMethod(
                                dockLayout, "groupOf",
                                Q_RETURN_ARG(QString, group),
                                Q_ARG(QString, QStringLiteral("code")));
                        QMetaObject::invokeMethod(
                                dockLayout, "setCurrent",
                                Q_ARG(QString, group),
                                Q_ARG(QString, QStringLiteral("code")));
                        SettleQuickLayout();
                        const qreal compactWidth =
                                simulationDebuggerPanel->width();
                        const QString compactIcon =
                                toggleCodeEditorExpansionButton
                                        ->property("text")
                                        .toString();
                        const bool expanded =
                                QMetaObject::invokeMethod(
                                        toggleCodeEditorExpansionButton,
                                        "clicked",
                                        Qt::DirectConnection);
                        SettleQuickLayout();
                        bool valid =
                                simulationDebuggerPanel->isVisible() &&
                                expanded &&
                                root->property("codeEditorExpanded")
                                        .toBool() &&
                                simulationDebuggerPanel
                                        ->property("expanded")
                                        .toBool() &&
                                !viewport->isVisible() &&
                                simulationDebuggerPanel->width() >=
                                        originalWidth - 60.0 &&
                                simulationDebuggerPanel->width() >
                                        compactWidth * 2.0 &&
                                toggleCodeEditorExpansionButton
                                                ->property("text")
                                                .toString() != compactIcon;

                        root->setProperty("width", 1240);
                        root->setProperty("height", 580);
                        SettleQuickLayout();
                        // It fills the panels' space, under the menu bar
                        // and the tab strip.
                        auto *const dockSpace = root->findChild<QQuickItem *>(
                                QStringLiteral("dockSpace"));
                        valid &= dockSpace != nullptr &&
                                dockSpace->height() >= 520.0 &&
                                simulationDebuggerPanel->width() >= 1180.0 &&
                                simulationDebuggerPanel->height() >=
                                        dockSpace->height() - 100.0 &&
                                simulationCodeViewer->width() > 1100.0 &&
                                simulationCodeViewer->height() >= 145.0;

                        const bool collapsed =
                                QMetaObject::invokeMethod(
                                        toggleCodeEditorExpansionButton,
                                        "clicked",
                                        Qt::DirectConnection);
                        root->setProperty("width", originalWidth);
                        root->setProperty("height", originalHeight);
                        QEventLoop settle;
                        QTimer::singleShot(
                                600, &settle, &QEventLoop::quit);
                        settle.exec();
                        valid &= collapsed &&
                                !root->property("codeEditorExpanded")
                                         .toBool() &&
                                !simulationDebuggerPanel
                                         ->property("expanded")
                                         .toBool() &&
                                viewport->isVisible() &&
                                std::abs(simulationDebuggerPanel->width() -
                                         compactWidth) < 1.0;
                        QMetaObject::invokeMethod(
                                dockLayout, "setCurrent",
                                Q_ARG(QString, group),
                                Q_ARG(QString, QStringLiteral("base")));
                        QCoreApplication::processEvents();
                        QObject *const shownScroll = pageScroll();
                        QObject *const settingsContent = shownScroll == nullptr ? nullptr
                                : shownScroll->property("contentItem").value<QObject *>();
                        if (settingsContent != nullptr) {
                            settingsContent->setProperty("contentY", 0.0);
                        }
                        QCoreApplication::processEvents();
                        return valid && bruteforceTabContent->isVisible();
                    }();
                    // Bruteforce and Code start as two tabs of one group,
                    // Bruteforce in front.
                    const bool debuggerUiValid =
                            dockLayout != nullptr &&
                            dockLayout->property("groups").toList().size() > 0 &&
                            bruteforceTabContent != nullptr &&
                            bruteforceTabContent->isVisible() &&
                            simulationDebuggerPanel != nullptr &&
                            !simulationDebuggerPanel->isVisible() &&
                            referenceLoadingWarning != nullptr &&
                            !referenceLoadingWarning->isVisible() &&
                            referenceLoadingWarning
                                            ->property("color")
                                            .value<QColor>()
                                            .red() >
                                    referenceLoadingWarning
                                            ->property("color")
                                            .value<QColor>()
                                            .green() &&
                            referenceLoadingWarning
                                            ->property("radius")
                                            .toReal() <= 8.0 &&
                            referenceLoadingWarningText != nullptr &&
                            simulationDebuggerStatusText != nullptr &&
                            referenceLoadingWarningText
                                            ->property("font")
                                            .value<QFont>()
                                            .pixelSize() >= 18 &&
                            referenceLoadingWarningText
                                            ->property("font")
                                            .value<QFont>()
                                            .weight() >= QFont::Bold &&
                            referenceLoadingWarningText
                                            ->property("color")
                                            .value<QColor>()
                                            .red() >
                                    referenceLoadingWarningText
                                            ->property("color")
                                            .value<QColor>()
                                            .green() &&
                            referenceLoadingWarningText
                                            ->property("color")
                                            .value<QColor>() !=
                                    simulationDebuggerStatusText
                                            ->property("color")
                                            .value<QColor>() &&
                            simulationSourceTree != nullptr &&
                            debuggerSourceTreeScrollable &&
                            simulationCodeViewer != nullptr &&
                            debuggerWaitingForPauseOverlay != nullptr &&
                            !debuggerWaitingForPauseOverlay->isVisible() &&
                            debuggerWaitingForPauseOverlay->height() == 26.0 &&
                            debuggerWaitingForPauseOverlay->width() <=
                                    simulationCodeViewer->width() - 15.0 &&
                            debuggerWaitingForPauseText != nullptr &&
                            debuggerWaitingForPauseText
                                            ->property("text")
                                            .toString() ==
                                    QStringLiteral("Waiting for pause") &&
                            !debuggerWaitingForPauseText
                                     ->property("truncated")
                                     .toBool() &&
                            !simulationDebuggerPanel
                                     ->property("waitingForPause")
                                     .toBool() &&
                            simulationVariables == nullptr &&
                            simulationDebugOutput != nullptr &&
                            simulationDebugOutputEmptyState != nullptr &&
                            simulationDebugOutputEmptyState
                                            ->property("text")
                                            .toString() ==
                                    QStringLiteral(
                                            "No printed output for this run.") &&
                            clearSimulationDebugOutputButton != nullptr &&
                            !clearSimulationDebugOutputButton
                                     ->property("enabled")
                                     .toBool() &&
                            restartLiveSimulationButton != nullptr &&
                            resetLiveEditsButton != nullptr &&
                            debuggerSubstepForwardButton != nullptr &&
                            debuggerSubstepForwardButton
                                            ->property("text")
                                            .toString() ==
                                    QStringLiteral("Substep Forward") &&
                            debuggerSourceLineStepButton != nullptr &&
                            debuggerSourceLineStepButton
                                            ->property("text")
                                            .toString() ==
                                    QStringLiteral("Source Line Step") &&
                            debuggerTickStepButton != nullptr &&
                            debuggerTickStepButton
                                            ->property("text")
                                            .toString() ==
                                    QStringLiteral("Tick Step") &&
                            codeExpansionValid &&
                            debuggerCombinedNameValid;

                    bool globalComboWheelValid = false;
                    bool globalSliderWheelValid = false;
                    bool baseInputWheelValid = false;
                    bool bestInputsWheelValid = false;
                    bool sourceTreeWheelValid = false;
                    bool codeViewerWheelValid = false;
                    bool codeShownInPanel = false;
                    bool perturbationSliderEditorsValid = false;
                    selectPage(1);
                    QCoreApplication::processEvents();
                    // Each settings panel scrolls on its own: the scroll an
                    // item sits in (its panel's), and that panel's redirector.
                    const auto scrollOf = [](QQuickItem *item) -> QQuickItem * {
                        for (QQuickItem *at = item; at != nullptr; at = at->parentItem()) {
                            const QString name = at->objectName();
                            if (name.endsWith(QStringLiteral("Scroll")) &&
                                (name.startsWith(QStringLiteral("base")) ||
                                 name.startsWith(QStringLiteral("target")) ||
                                 name.startsWith(QStringLiteral("passes")) ||
                                 name.startsWith(QStringLiteral("search")) ||
                                 name.startsWith(QStringLiteral("results")))) {
                                return at;
                            }
                        }
                        return nullptr;
                    };
                    QQuickItem *outerScroll = qobject_cast<QQuickItem *>(pageScroll());
                    const auto redirectorOf = [&](QQuickItem *scroll) -> QQuickItem * {
                        if (scroll == nullptr) return nullptr;
                        QString name = scroll->objectName();
                        name.chop(6);   // "Scroll"
                        return qobject_cast<QQuickItem *>(root->findChild<QObject *>(
                                name == QStringLiteral("results") ? QStringLiteral("settingsWheelRedirector")
                                                                  : name + QStringLiteral("WheelRedirector")));
                    };
                    bool wheelScrollingValid =
                            outerScroll != nullptr &&
                            redirectorOf(outerScroll) != nullptr &&
                            redirectorOf(outerScroll)->property("blocking").toBool();
                    if (wheelScrollingValid) {
                        QObject *flickable =
                                outerScroll->property("contentItem")
                                        .value<QObject *>();
                        QObject *const bestInputsFlickable =
                                bestInputsScrollView == nullptr
                                ? nullptr
                                : bestInputsScrollView
                                          ->property("contentItem")
                                          .value<QObject *>();
                        QObject *const baseInputFlickable =
                                baseInputScriptScrollView == nullptr
                                ? nullptr
                                : baseInputScriptScrollView
                                          ->property("contentItem")
                                          .value<QObject *>();
                        QQuickItem *scrollItem = outerScroll;
                        QQuickItem *redirectorItem = redirectorOf(outerScroll);
                        // the outer scroll is the one of the panel the item is in
                        const auto useScrollOf = [&](QQuickItem *item) {
                            QQuickItem *const scroll = scrollOf(item);
                            if (scroll == nullptr) return;
                            scrollItem = scroll;
                            redirectorItem = redirectorOf(scroll);
                            flickable = scroll->property("contentItem").value<QObject *>();
                        };
                        auto *const comboItem =
                                qobject_cast<QQuickItem *>(
                                        evaluationTargetCombo);
                        auto *const bestInputsItem =
                                qobject_cast<QQuickItem *>(
                                        bestInputsScrollView);
                        auto *const baseInputItem =
                                qobject_cast<QQuickItem *>(
                                        baseInputScriptScrollView);
                        auto *const sourceTreeItem =
                                qobject_cast<QQuickItem *>(
                                        simulationSourceTree);
                        auto *const codeViewerItem =
                                qobject_cast<QQuickItem *>(
                                        simulationCodeViewer);
                        auto *const quickWindow =
                                qobject_cast<QQuickWindow *>(root);
                        wheelScrollingValid &= flickable != nullptr &&
                                bestInputsFlickable != nullptr &&
                                baseInputFlickable != nullptr &&
                                scrollItem != nullptr &&
                                redirectorItem != nullptr &&
                                comboItem != nullptr &&
                                bestInputsItem != nullptr &&
                                baseInputItem != nullptr &&
                                sourceTreeItem != nullptr &&
                                codeViewerItem != nullptr &&
                                quickWindow != nullptr;
                        const auto sendWheel = [quickWindow](
                                                       QQuickItem *item,
                                                       const QPointF &local,
                                                       int delta) {
                            const QPointF position = item->mapToScene(local);
                            const QPoint global = quickWindow->mapToGlobal(
                                    position.toPoint());
                            QWheelEvent event(position,
                                              QPointF(global),
                                              {},
                                              QPoint(0, delta),
                                              Qt::NoButton,
                                              Qt::NoModifier,
                                              Qt::ScrollUpdate,
                                              false);
                            QCoreApplication::sendEvent(quickWindow, &event);
                            QEventLoop settle;
                            QTimer::singleShot(
                                    60, &settle, &QEventLoop::quit);
                            settle.exec();
                            return event.isAccepted();
                        };
                        if (wheelScrollingValid) {
                            useScrollOf(comboItem);
                            const double comboContentHeight =
                                    flickable->property("contentHeight")
                                            .toDouble();
                            const double comboMaximum = std::max(
                                    0.0,
                                    comboContentHeight -
                                            scrollItem->height());
                            const QPointF panelTopLeft =
                                    redirectorItem->mapToScene(QPointF());
                            const QPointF comboBefore =
                                    comboItem->mapToScene(
                                            QPointF(
                                                    comboItem->width() * 0.5,
                                                    comboItem->height() * 0.5));
                            flickable->setProperty(
                                    "contentY",
                                    std::clamp(
                                            comboBefore.y() -
                                                    panelTopLeft.y() -
                                                    redirectorItem->height() *
                                                            0.5,
                                            0.0,
                                            comboMaximum));
                            QCoreApplication::processEvents();
                            const double beforeCombo =
                                    flickable->property("contentY").toDouble();
                            const bool comboScrollsDown =
                                    beforeCombo < comboMaximum - 1.0;
                            const bool comboAccepted = sendWheel(
                                    comboItem,
                                    QPointF(comboItem->width() * 0.5,
                                            comboItem->height() * 0.5),
                                    comboScrollsDown ? -120 : 120);
                            const double afterCombo =
                                    flickable->property("contentY").toDouble();
                            globalComboWheelValid =
                                    comboAccepted &&
                                    (comboScrollsDown
                                     ? afterCombo > beforeCombo
                                     : afterCombo < beforeCombo);
                            if (!globalComboWheelValid) {
                                std::cerr << "combo wheel: accepted=" << comboAccepted << ", panel " << beforeCombo
                                          << "->" << afterCombo << " (max " << comboMaximum << "), combo visible="
                                          << comboItem->isVisible() << " at "
                                          << comboItem->mapToScene(QPointF()).y() << ", panel height "
                                          << scrollItem->height() << ", page shown " << currentPage() << ", under:";
                                const QPointF at = comboItem->mapToScene(
                                        QPointF(comboItem->width() * 0.5, comboItem->height() * 0.5));
                                for (QQuickItem *under = qobject_cast<QQuickWindow *>(root)->contentItem(); under != nullptr;) {
                                    QQuickItem *next = under->childAt(under->mapFromScene(at).x(), under->mapFromScene(at).y());
                                    if (next == nullptr) break;
                                    std::cerr << " " << next->metaObject()->className() << "(" << next->objectName().toStdString()
                                              << (next->property("contentHeight").isValid() ? ",flick" : "") << ")";
                                    under = next;
                                }
                                std::cerr << " at " << at.x() << "," << at.y() << " window "
                                          << qobject_cast<QQuickWindow *>(root)->width() << "x"
                                          << qobject_cast<QQuickWindow *>(root)->height() << "\n";
                                for (QObject *frame : root->findChildren<QObject *>(QStringLiteral("dockCollapseButton"))) {
                                    auto *const button = qobject_cast<QQuickItem *>(frame);
                                    if (button == nullptr || !button->isVisible()) continue;
                                    QQuickItem *panelFrame = button;
                                    while (panelFrame != nullptr && !QString::fromLatin1(panelFrame->metaObject()->className())
                                                                             .startsWith(QStringLiteral("DockFrame")))
                                        panelFrame = panelFrame->parentItem();
                                    if (panelFrame == nullptr) continue;
                                    const QRectF r = panelFrame->mapRectToScene(
                                            QRectF(0, 0, panelFrame->width(), panelFrame->height()));
                                    std::cerr << "  frame " << panelFrame->property("currentPanel").toString().toStdString()
                                              << " " << r.x() << "," << r.y() << " " << r.width() << "x" << r.height()
                                              << " floating=" << panelFrame->property("floating").toBool() << "\n";
                                }
                            }
                            wheelScrollingValid &=
                                    globalComboWheelValid;

                            controller.setModifierPassId(
                                    0,
                                    QStringLiteral(
                                            "existing-event-perturbation"));
                            selectPage(2);
                            QCoreApplication::processEvents();
                            QCoreApplication::processEvents();
                            // (Set to: its lowest and highest values show)
                            controller.setModifierPassSetting(0, QStringLiteral("steerMode"), QStringLiteral("absolute"));
                            QCoreApplication::processEvents();
                            QObject *const perturbationSettings =
                                    modifierComposition
                                            ->property("firstPassSettingsItem")
                                            .value<QObject *>();
                            auto *const absoluteMinimumSlider =
                                    perturbationSettings == nullptr
                                    ? nullptr
                                    : qobject_cast<QQuickItem *>(
                                              perturbationSettings
                                                      ->findChild<QObject *>(
                                                              QStringLiteral(
                                                                      "perturbationAbsoluteMinimumField")));
                            QObject *const perturbationMinimumField =
                                    perturbationSettings == nullptr
                                    ? nullptr
                                    : perturbationSettings
                                              ->findChild<QObject *>(
                                                      QStringLiteral(
                                                              "perturbationAbsoluteMinimumField"));
                            QObject *const perturbationMaximumField =
                                    perturbationSettings == nullptr
                                    ? nullptr
                                    : perturbationSettings
                                              ->findChild<QObject *>(
                                                      QStringLiteral(
                                                              "perturbationAbsoluteMaximumField"));
                            perturbationSliderEditorsValid =
                                    perturbationMinimumField != nullptr &&
                                    perturbationMaximumField != nullptr &&
                                    perturbationMinimumField
                                            ->property("scrubbable")
                                            .toBool() &&
                                    perturbationMaximumField
                                            ->property("scrubbable")
                                            .toBool();
                            // One global preference converts every steering
                            // and time field at once.
                            QObject *const steeringPreference = root->findChild<QObject *>(
                                    QStringLiteral("steeringUnitsPreference"));
                            QObject *const timePreference = root->findChild<QObject *>(
                                    QStringLiteral("timeUnitsPreference"));
                            QObject *const horizonEditor = root->findChild<QObject *>(
                                    QStringLiteral("simulationHorizonField"));
                            bool globalUnitsValid = steeringPreference != nullptr &&
                                    timePreference != nullptr && horizonEditor != nullptr &&
                                    perturbationMinimumField != nullptr &&
                                    root->findChildren<QObject *>(QStringLiteral("steeringUnitsPreference")).size() == 1 &&
                                    root->findChildren<QObject *>(QStringLiteral("timeUnitsPreference")).size() == 1 &&
                                    root->findChildren<QObject *>(QStringLiteral("timeDisplayUnit")).isEmpty();
                            if (globalUnitsValid) {
                                const double normalized = controller.modifierPasses().front().toMap()
                                        .value(QStringLiteral("settings")).toMap()
                                        .value(QStringLiteral("steerAbsoluteMin")).toString().toDouble();
                                const qint64 horizon = controller.simulationHorizonMs().toLongLong();
                                const QString nativeText = QString::number(static_cast<qint64>(
                                        std::copysign(std::round(std::abs(normalized) * 65536.0), normalized)));
                                const QString secondsText = QStringLiteral("%1.%2 s")
                                        .arg(horizon / 1000).arg(horizon % 1000 / 10, 2, 10, QLatin1Char('0'));
                                QMetaObject::invokeMethod(steeringPreference, "activated", Q_ARG(int, 1));
                                QMetaObject::invokeMethod(timePreference, "activated", Q_ARG(int, 1));
                                QCoreApplication::processEvents();
                                QCoreApplication::processEvents();
                                globalUnitsValid &= perturbationMinimumField->property("text").toString() == nativeText &&
                                        horizonEditor->property("text").toString() == secondsText;
                                if (!globalUnitsValid)
                                    std::cerr << "global units: steering " << perturbationMinimumField->property("text")
                                                       .toString().toStdString() << " != " << nativeText.toStdString()
                                              << ", time " << horizonEditor->property("text").toString().toStdString()
                                              << " != " << secondsText.toStdString() << '\n';
                                QMetaObject::invokeMethod(steeringPreference, "activated", Q_ARG(int, 0));
                                QMetaObject::invokeMethod(timePreference, "activated", Q_ARG(int, 0));
                                QCoreApplication::processEvents();
                                QCoreApplication::processEvents();
                                globalUnitsValid &= horizonEditor->property("text").toString() ==
                                        QString::number(horizon) + QStringLiteral(" ms");
                            }
                            perturbationSliderEditorsValid &= globalUnitsValid;
                            wheelScrollingValid &=
                                    absoluteMinimumSlider != nullptr;
                            if (wheelScrollingValid) {
                                useScrollOf(qobject_cast<QQuickItem *>(absoluteMinimumSlider));
                                const double sliderContentHeight =
                                        flickable->property("contentHeight")
                                                .toDouble();
                                const double sliderMaximum = std::max(
                                        0.0,
                                        sliderContentHeight -
                                                scrollItem->height());
                                const QPointF panelTopLeft =
                                        redirectorItem->mapToScene(QPointF());
                                const QPointF sliderBefore =
                                        absoluteMinimumSlider->mapToScene(
                                                QPointF(
                                                        absoluteMinimumSlider
                                                                        ->width() *
                                                                0.5,
                                                        absoluteMinimumSlider
                                                                        ->height() *
                                                                0.5));
                                const double desiredSceneY =
                                        panelTopLeft.y() +
                                        redirectorItem->height() * 0.5;
                                const double currentY =
                                        flickable->property("contentY")
                                                .toDouble();
                                flickable->setProperty(
                                        "contentY",
                                        std::clamp(
                                                currentY + sliderBefore.y() -
                                                        desiredSceneY,
                                                0.0,
                                                sliderMaximum));
                                QCoreApplication::processEvents();
                                const double beforeSlider =
                                        flickable->property("contentY")
                                                .toDouble();
                                const bool sliderScrollsDown =
                                        beforeSlider <
                                        sliderMaximum - 1.0;
                                const bool sliderAccepted = sendWheel(
                                        absoluteMinimumSlider,
                                        QPointF(
                                                absoluteMinimumSlider->width() *
                                                        0.5,
                                                absoluteMinimumSlider->height() *
                                                        0.5),
                                        sliderScrollsDown ? -120 : 120);
                                const double afterSlider =
                                        flickable->property("contentY")
                                                .toDouble();
                                globalSliderWheelValid =
                                        sliderAccepted &&
                                        (sliderScrollsDown
                                         ? afterSlider > beforeSlider
                                         : afterSlider < beforeSlider);
                                wheelScrollingValid &=
                                        globalSliderWheelValid;
                            }
                            controller.setModifierPassId(
                                    0, QStringLiteral("random-steering"));
                            QCoreApplication::processEvents();
                            QCoreApplication::processEvents();

                            // Where a wheel goes on an item: near its top, in the part its panel shows (a panel
                            // short of room may scroll its top out of view).
                            const auto wheelPoint = [](QQuickItem *item) {
                                double top = 0.0;
                                for (QQuickItem *up = item->parentItem(); up != nullptr; up = up->parentItem()) {
                                    const bool panel = up->property("isDockPanel").toBool();
                                    if (panel || up->clip())
                                        top = std::max(top, std::clamp(item->mapFromItem(up, QPointF()).y(), 0.0,
                                                                       item->height()));
                                    if (panel) break;
                                }
                                return QPointF(item->width() * 0.5,
                                               top + std::min(10.0, (item->height() - top) * 0.5));
                            };
                            const auto positionOuterForItem =
                                    [&](QQuickItem *item) {
                                useScrollOf(item);
                                const QPointF localPoint = wheelPoint(item);
                                const double contentHeight =
                                        flickable
                                                ->property("contentHeight")
                                                .toDouble();
                                const double maximum = std::max(
                                        0.0,
                                        contentHeight - scrollItem->height());
                                const QPointF panelCenter =
                                        redirectorItem->mapToScene(
                                                QPointF(
                                                        redirectorItem->width() *
                                                                0.5,
                                                        redirectorItem->height() *
                                                                0.5));
                                const QPointF itemCenter =
                                        item->mapToScene(
                                                localPoint);
                                const double current =
                                        flickable->property("contentY")
                                                .toDouble();
                                flickable->setProperty(
                                        "contentY",
                                        std::clamp(
                                                current + itemCenter.y() -
                                                        panelCenter.y(),
                                                0.0,
                                                maximum));
                                QCoreApplication::processEvents();
                            };
                            const auto nestedWheelMoves =
                                    [&](QQuickItem *item,
                                        QObject *nested) {
                                SettleQuickLayout();
                                positionOuterForItem(item);
                                auto *const nestedItem =
                                        qobject_cast<QQuickItem *>(nested);
                                if (nestedItem == nullptr) {
                                    return false;
                                }
                                const double nestedMaximum = std::max(
                                        0.0,
                                        nested->property("contentHeight")
                                                        .toDouble() -
                                                nestedItem->height());
                                nested->setProperty("contentY", 0.0);
                                QCoreApplication::processEvents();
                                const double beforeOuter =
                                        flickable->property("contentY")
                                                .toDouble();
                                const bool accepted = sendWheel(item, wheelPoint(item), -120);
                                // a wheel scroll is animated: on a busy machine it lands after
                                // the fixed settle, so read once both lists stop moving
                                QElapsedTimer landing;
                                landing.start();
                                while ((nested->property("moving").toBool() ||
                                        flickable->property("moving").toBool()) &&
                                       landing.elapsed() < 1000)
                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                const double afterOuter =
                                        flickable->property("contentY")
                                                .toDouble();
                                const double afterNested =
                                        nested->property("contentY")
                                                .toDouble();
                                const bool moved =
                                        nestedMaximum > 1.0 && accepted &&
                                        std::abs(
                                                afterOuter - beforeOuter) <
                                                0.1 &&
                                        afterNested >= std::min(
                                                nestedMaximum, 119.0);
                                if (!moved) {
                                    std::cerr
                                            << "nested wheel "
                                            << item->objectName().toStdString()
                                            << ": class="
                                            << nested->metaObject()->className()
                                            << ", max=" << nestedMaximum
                                            << ", accepted=" << accepted
                                            << ", outer=" << beforeOuter
                                            << "->" << afterOuter
                                            << ", inner=0->" << afterNested
                                            << ", scene="
                                            << item
                                                       ->mapToScene(QPointF(
                                                               item->width() *
                                                                       0.5,
                                                               item->height() *
                                                                       0.5))
                                                       .x()
                                            << ","
                                            << item
                                                       ->mapToScene(QPointF(
                                                               item->width() *
                                                                       0.5,
                                                               item->height() *
                                                                       0.5))
                                                       .y()
                                            << '\n';
                                    // what the wheel landed on: the items under its point, topmost first
                                    const QPointF at = item->mapToScene(wheelPoint(item));
                                    std::cerr << "  wheel at " << at.x() << "," << at.y() << " over:";
                                    std::function<void(QQuickItem *)> under = [&](QQuickItem *node) {
                                        if (!node->isVisible()) return;
                                        const QPointF local = node->mapFromScene(at);
                                        if (!node->contains(local) && node != quickWindow->contentItem()) return;
                                        const auto children = node->childItems();
                                        for (auto child = children.crbegin(); child != children.crend(); ++child) under(*child);
                                        if (!node->objectName().isEmpty())
                                            std::cerr << ' ' << node->objectName().toStdString() << '('
                                                      << node->metaObject()->className() << ')';
                                    };
                                    under(quickWindow->contentItem());
                                    std::cerr << '\n';
                                    for (QQuickItem *up = item; up != nullptr; up = up->parentItem()) {
                                        if (!up->property("isDockPanel").toBool()) continue;
                                        const QRectF panelRect = up->mapRectToScene(QRectF(0, 0, up->width(), up->height()));
                                        auto *const frame = up->property("frame").value<QQuickItem *>();
                                        std::cerr << "  in panel " << up->property("panelId").toString().toStdString()
                                                  << " " << panelRect.y() << ".." << panelRect.bottom();
                                        if (frame != nullptr)
                                            std::cerr << ", its frame from " << frame->mapToScene(QPointF()).y()
                                                      << ", header " << frame->property("headerSpace").toReal();
                                        std::cerr << ", the item " << item->mapToScene(QPointF()).y() << ".."
                                                  << item->mapToScene(QPointF(0, item->height())).y() << '\n';
                                        break;
                                    }
                                }
                                // at the nested one's end, the panel goes on (a list's
                                // height is an estimate until its end is shown)
                                for (int settle = 0; settle < 20; ++settle) {
                                    const double end = std::max(
                                            0.0, nested->property("contentHeight").toDouble() -
                                                         nestedItem->height());
                                    nested->setProperty("contentY", end);
                                    QCoreApplication::processEvents();
                                    if (std::abs(nested->property("contentHeight").toDouble() -
                                                 nestedItem->height() - end) < 0.5)
                                        break;
                                }
                                const double outerMaximum = std::max(
                                        0.0,
                                        flickable->property("contentHeight").toDouble() -
                                                flickable->property("height").toDouble());
                                const double beforeChain = flickable->property("contentY").toDouble();
                                sendWheel(item, wheelPoint(item), -120);
                                const double afterChain = flickable->property("contentY").toDouble();
                                // (a list in a panel that does not scroll as a whole: nothing to go on with)
                                auto *const outerItem = qobject_cast<QQuickItem *>(flickable);
                                const bool chained = outerItem == nullptr || !outerItem->isAncestorOf(item) ||
                                                     beforeChain >= outerMaximum - 0.5 ||
                                                     afterChain > beforeChain + 0.5;
                                if (!chained) {
                                    std::cerr << "nested wheel " << item->objectName().toStdString()
                                              << ": at the nested end the panel stayed at " << beforeChain
                                              << " (max " << outerMaximum << ")\n";
                                }
                                return moved && chained;
                            };

                            QStringList longInputLines;
                            for (int line = 0; line < 80; ++line) {
                                longInputLines.push_back(
                                        QStringLiteral("%1 steer 0")
                                                .arg(
                                                        line,
                                                        2,
                                                        10,
                                                        QLatin1Char('0')));
                            }
                            const QString originalBaseInput =
                                    controller.baseInputScript();
                            const QString originalBestInputs =
                                    bestInputsTextArea
                                            ->property("text")
                                            .toString();
                            const QString longInput =
                                    longInputLines.join(QLatin1Char('\n'));
                            controller.setBaseInputScript(longInput);
                            bestInputsTextArea->setProperty("text", longInput);
                            selectPage(0);
                            QCoreApplication::processEvents();
                            QCoreApplication::processEvents();
                            baseInputWheelValid = nestedWheelMoves(
                                    baseInputItem, baseInputFlickable);
                            positionOuterForItem(bestInputsItem);
                            bestInputsFlickable->setProperty(
                                    "contentY", 0.0);
                            QCoreApplication::processEvents();
                            const double bestOuterBefore =
                                    flickable->property("contentY")
                                            .toDouble();
                            const bool bestAccepted = sendWheel(
                                    bestInputsItem,
                                    QPointF(
                                            bestInputsItem->width() * 0.5,
                                            std::min(
                                                    10.0,
                                                    bestInputsItem->height() *
                                                            0.5)),
                                    -120);
                            const double bestOuterAfter =
                                    flickable->property("contentY")
                                            .toDouble();
                            bestInputsWheelValid =
                                    !bestInputsItem->isVisible() ||
                                    (bestAccepted &&
                                     std::abs(bestOuterAfter -
                                              bestOuterBefore) < 0.1);
                            wheelScrollingValid &=
                                    baseInputWheelValid &&
                                    bestInputsWheelValid;
                            controller.setBaseInputScript(originalBaseInput);
                            bestInputsTextArea->setProperty(
                                    "text", originalBestInputs);
                            QCoreApplication::processEvents();

                            QString codeGroup;
                            QMetaObject::invokeMethod(
                                    dockLayout, "groupOf",
                                    Q_RETURN_ARG(QString, codeGroup),
                                    Q_ARG(QString, QStringLiteral("code")));
                            QMetaObject::invokeMethod(
                                    dockLayout, "setCurrent",
                                    Q_ARG(QString, codeGroup),
                                    Q_ARG(QString, QStringLiteral("code")));
                            QCoreApplication::processEvents();
                            QCoreApplication::processEvents();
                            // The code shows in the Code panel at the default layout (1420x820): when the
                            // debugger's controls take the room, the panel scrolls to keep the code in view.
                            {
                                SettleQuickLayout();
                                std::function<QQuickItem *(QQuickItem *)> findCodePanel = [&](QQuickItem *at) -> QQuickItem * {
                                    if (at->objectName() == QStringLiteral("codePanel")) return at;
                                    for (QQuickItem *child : at->childItems())
                                        if (QQuickItem *found = findCodePanel(child)) return found;
                                    return nullptr;
                                };
                                QQuickItem *const codePanelItem = findCodePanel(quickWindow->contentItem());
                                const QRectF panelRect = codePanelItem ? codePanelItem->mapRectToScene(
                                        QRectF(0, 0, codePanelItem->width(), codePanelItem->height())) : QRectF();
                                const QRectF codeRect = codeViewerItem->mapRectToScene(
                                        QRectF(0, 0, codeViewerItem->width(), codeViewerItem->height()));
                                const QRectF shown = panelRect.intersected(codeRect);
                                codeShownInPanel = codePanelItem != nullptr && shown.height() >= 120.0;
                                if (!codeShownInPanel)
                                    std::cerr << "code viewer shown " << shown.height() << " px of " << codeRect.height()
                                              << " in the Code panel " << panelRect.y() << ".." << panelRect.bottom()
                                              << " (code at " << codeRect.y() << ".." << codeRect.bottom() << ")\n";
                            }
                            sourceTreeWheelValid = nestedWheelMoves(
                                    sourceTreeItem, simulationSourceTree);
                            codeViewerWheelValid = nestedWheelMoves(
                                    codeViewerItem, simulationCodeViewer);
                            wheelScrollingValid &=
                                    settingsWheelRedirector
                                            ->property("enabled")
                                            .toBool() &&
                                    sourceTreeWheelValid &&
                                    codeViewerWheelValid && codeShownInPanel;
                            QMetaObject::invokeMethod(
                                    dockLayout, "setCurrent",
                                    Q_ARG(QString, codeGroup),
                                    Q_ARG(QString,
                                          QStringLiteral("base")));
                            QCoreApplication::processEvents();
                        }
                    }
                    bool everyOwnedPanelLoaded =
                            evaluationTargetSelector != nullptr &&
                            modifierComposition != nullptr;
                    selectPage(1);
                    QCoreApplication::processEvents();
                    const std::array<std::pair<const char *, const char *>, 9>
                            evaluationPanels{{
                                    {"velocity",
                                     "velocityEvaluationSettings"},
                                    {"stunt-points",
                                     "stuntPointsEvaluationSettings"},
                                    {"precise-finish-time",
                                     "preciseFinishTimeEvaluationSettings"},
                                    {"volume-entry-time",
                                     "volumeEntryEvaluationSettings"},
                                    {"custom-volume-entry-time",
                                     "volumeEntryEvaluationSettings"},
                                    {"point-target",
                                     "pointTargetEvaluationSettings"},
                                    {"pose-target",
                                     "poseTargetEvaluationSettings"},
                                    {"time",
                                     "timeEvaluationSettings"},
                                    {"checkpoint-time",
                                     "checkpointTimeEvaluationSettings"}}};
                    for (const auto &[id, objectName] : evaluationPanels) {
                        controller.setEvaluationTargetId(
                                QString::fromLatin1(id));
                        QCoreApplication::processEvents();
                        everyOwnedPanelLoaded &=
                                evaluationTargetSelector != nullptr &&
                                evaluationTargetSelector
                                                ->property("settingsLoaded")
                                                .toBool() &&
                                evaluationTargetSelector
                                                ->property(
                                                        "settingsObjectName")
                                                .toString() ==
                                        QString::fromLatin1(objectName);
                    }
                    SettleQuickLayout();
                    auto *const checkpointSettings = evaluationTargetSelector == nullptr
                            ? nullptr : qobject_cast<QQuickItem *>(evaluationTargetSelector
                                      ->property("settingsItem").value<QObject *>());
                    // (fields, or a choice of the Repeater's: in the visual tree)
                    const auto checkpointField = [&](const char *name) -> QObject * {
                        if (checkpointSettings == nullptr) return nullptr;
                        QObject *const field = checkpointSettings->findChild<QObject *>(QString::fromLatin1(name));
                        return field != nullptr ? field : FindVisualItem(checkpointSettings, QString::fromLatin1(name));
                    };
                    // (the finish: no chip of its own here (Finish time is its target), shown only for a setup
                    // already set to it)
                    auto *const checkpointEvent = checkpointField("checkpointTimeChoice_finish");
                    auto *const checkpointNumber = checkpointField("checkpointTimeNumberField");
                    auto *const checkpointLap = checkpointField("checkpointTimeLapField");
                    auto *const checkpointSlot = checkpointField("checkpointTimeSlotField");
                    auto *const checkpointIndex = checkpointField("checkpointTimeEventIndexField");
                    bool checkpointSettingsValid = checkpointSettings != nullptr &&
                            checkpointEvent != nullptr && checkpointNumber != nullptr &&
                            checkpointLap != nullptr && checkpointSlot != nullptr && checkpointIndex != nullptr;
                    if (checkpointSettingsValid) {
                        const auto checkCheckpointUi = [&](bool valid, const char *detail) {
                            if (!valid) std::cerr << "checkpoint settings: " << detail << '\n';
                            checkpointSettingsValid &= valid;
                        };
                        const auto editCheckpointField = [](QObject *field, const QString &value) {
                            if (!field->setProperty("text", value)) return false;
                            const bool invoked = QMetaObject::invokeMethod(field, "editingFinished");
                            QCoreApplication::processEvents();
                            return invoked;
                        };
                        checkCheckpointUi(editCheckpointField(checkpointLap, QStringLiteral("2")) &&
                                editCheckpointField(checkpointSlot, QStringLiteral("7")) &&
                                controller.evaluationTargetSettings().value("lap").toString() == QStringLiteral("2") &&
                                controller.evaluationTargetSettings().value("checkpointSlot").toString() == QStringLiteral("7"),
                                "lap/slot edits were not stored");
                        checkpointIndex->setProperty("text", QStringLiteral("18446744073709551615"));
                        checkCheckpointUi(QMetaObject::invokeMethod(checkpointIndex, "editingFinished"), "event index signal missing");
                        QCoreApplication::processEvents();
                        checkCheckpointUi(controller.evaluationTargetSettings().value("eventIndex").toString() ==
                                QStringLiteral("18446744073709551615"), "event index was not stored exactly");
                        QVariant displayedEventIndex;
                        checkCheckpointUi(checkpointIndex->property("scrubbable").toBool() &&
                                QMetaObject::invokeMethod(checkpointIndex, "displayValue",
                                        Q_RETURN_ARG(QVariant, displayedEventIndex)) &&
                                displayedEventIndex.toString() == QStringLiteral("18446744073709551615"),
                                "event index is not a standard number field showing the exact 64-bit value");
                        // their explanations (the Help panel's) recommend Evaluate base
                        for (const char *help : {"checkpoint-time.checkpointIndex", "checkpoint-time.checkpointSlot",
                                                 "checkpoint-time.eventIndex"}) {
                            checkCheckpointUi(forevertas::app::HelpCatalog::Instance()
                                                      .entry(QString::fromLatin1(help))
                                                      .value(QStringLiteral("text"))
                                                      .toString()
                                                      .contains(QStringLiteral("Evaluate base")),
                                              "checkpoint selector has no explanation recommending Evaluate base");
                        }
                        checkCheckpointUi(!checkpointEvent->property("visible").toBool(), "checkpoint time offers the finish");
                        controller.setEvaluationTargetSetting(QStringLiteral("eventType"), QStringLiteral("finish"));
                        SettleQuickLayout();
                        checkCheckpointUi(checkpointEvent->property("visible").toBool() &&
                                checkpointEvent->property("highlighted").toBool() &&
                                !checkpointNumber->property("visible").toBool(),
                                "a setup set to the finish does not show it (or still shows the checkpoint number)");
                        controller.setEvaluationTargetSetting(QStringLiteral("eventType"), QStringLiteral("checkpoint"));
                        checkCheckpointUi(
                                editCheckpointField(checkpointLap, QStringLiteral("1")) &&
                                editCheckpointField(checkpointSlot, QStringLiteral("-1")), "default selectors could not be restored");
                        checkpointIndex->setProperty("text", QStringLiteral("0"));
                        checkCheckpointUi(QMetaObject::invokeMethod(checkpointIndex, "editingFinished"), "default event index signal failed");
                        SettleQuickLayout();
                        checkCheckpointUi(checkpointNumber->property("visible").toBool(), "checkpoint number did not reappear");
                        const auto grab = checkpointSettings->grabToImage();
                        checkCheckpointUi(grab && WaitUntil([&]() { return !grab->image().isNull(); }, 5000), "settings did not render");
                        const auto capturePath = qEnvironmentVariable("FOREVERTAS_CHECKPOINT_UI_CAPTURE");
                        if (!capturePath.isEmpty())
                            checkpointSettingsValid &= grab && grab->image().save(capturePath);
                    }
                    controller.setEvaluationTargetId(
                            QStringLiteral("pose-target"));
                    SettleQuickLayout();
                    const qreal expandedEvaluationHeight =
                            evaluationSection == nullptr
                            ? 0.0
                            : evaluationSection->height();
                    const qreal expandedSelectorHeight =
                            evaluationTargetSelector == nullptr
                            ? 0.0
                            : evaluationTargetSelector
                                      ->property("height")
                                      .toReal();
                    const QPointer<QObject> expandedSettingsItem =
                            evaluationTargetSelector == nullptr
                            ? nullptr
                            : evaluationTargetSelector
                                      ->property("settingsItem")
                                      .value<QObject *>();
                    const QString expandedSettingsObjectName =
                            expandedSettingsItem == nullptr
                            ? QString()
                            : expandedSettingsItem->objectName();
                    controller.setEvaluationTargetId(
                            QStringLiteral("precise-finish-time"));
                    SettleQuickLayout();
                    const qreal compactEvaluationHeight =
                            evaluationSection == nullptr
                            ? 0.0
                            : evaluationSection->height();
                    const qreal compactSelectorHeight =
                            evaluationTargetSelector == nullptr
                            ? 0.0
                            : evaluationTargetSelector
                                      ->property("height")
                                      .toReal();
                    QObject *const compactSettingsItem =
                            evaluationTargetSelector == nullptr
                            ? nullptr
                            : evaluationTargetSelector
                                      ->property("settingsItem")
                                      .value<QObject *>();
                    auto *const targetIconGrid = root->findChild<QQuickItem *>(
                            QStringLiteral("evaluationTargetIconRow"));
                    const bool targetLayoutUpdatesImmediately =
                            targetIconGrid != nullptr &&
                            expandedSettingsObjectName ==
                                    QStringLiteral(
                                            "poseTargetEvaluationSettings") &&
                            compactSettingsItem != nullptr &&
                            compactSettingsItem != expandedSettingsItem.data() &&
                            compactSettingsItem->objectName() ==
                                    QStringLiteral(
                                            "preciseFinishTimeEvaluationSettings") &&
                            expandedEvaluationHeight >
                                    compactEvaluationHeight + 250.0 &&
                            expandedSelectorHeight >
                                    compactSelectorHeight + 250.0 &&
                            compactSelectorHeight >= 100.0 &&
                            compactSelectorHeight <
                                    targetIconGrid->height() + 100.0;
                    controller.setEvaluationTargetId(
                            QStringLiteral("stunt-points"));
                    QCoreApplication::processEvents();
                    QObject *const stuntPointsTimeField =
                            root->findChild<QObject *>(
                                    QStringLiteral("stuntPointsTimeField"));
                    const bool stuntPointsFieldValid =
                            stuntPointsTimeField != nullptr &&
                            stuntPointsTimeField->property("text").toString() ==
                                    QStringLiteral("6000 ms") &&
                            stuntPointsTimeField->property("minimum").toReal() ==
                                    0.0;
                    const std::array<std::pair<const char *, const char *>, 5>
                            modifierPanels{{
                                    {"random-steering",
                                     "randomSteeringMutationSettings"},
                                    {"existing-event-perturbation",
                                     "existingEventPerturbationSettings"},
                                    {"smooth-steering",
                                     "smoothSteeringSettings"},
                                    {"input-insertion",
                                     "inputInsertionSettings"},
                                    {"input-deletion",
                                     "inputDeletionSettings"}}};
                    selectPage(2);
                    QCoreApplication::processEvents();
                    for (const auto &[id, objectName] : modifierPanels) {
                        controller.setModifierPassId(
                                0, QString::fromLatin1(id));
                        QCoreApplication::processEvents();
                        everyOwnedPanelLoaded &=
                                modifierComposition != nullptr &&
                                modifierComposition
                                                ->property(
                                                        "firstPassSettingsLoaded")
                                                .toBool() &&
                                modifierComposition
                                                ->property(
                                                        "firstPassSettingsObjectName")
                                                .toString() ==
                                        QString::fromLatin1(objectName);
                    }

                    const auto activateCombo = [](QObject *combo, int index) {
                        if (combo == nullptr) return false;
                        // a choice strip: its index-th choice
                        if (combo->metaObject()->indexOfSignal("selected(QString)") >= 0) {
                            QVariant raw = combo->property("options");
                            if (raw.metaType() == QMetaType::fromType<QJSValue>())
                                raw = raw.value<QJSValue>().toVariant();
                            const QVariantList options = raw.toList();
                            return index < options.size() &&
                                    QMetaObject::invokeMethod(
                                            combo, "selected", Qt::DirectConnection,
                                            Q_ARG(QString, options.at(index).toMap().value(
                                                                   QStringLiteral("value")).toString()));
                        }
                        return QMetaObject::invokeMethod(
                                combo,
                                "activated",
                                Qt::DirectConnection,
                                Q_ARG(int, index));
                    };
                    QObject *const firstPassForCombo =
                            modifierComposition
                                    ->property("firstRenderedPass")
                                    .value<QObject *>();
                    QObject *const modifierPassCombo =
                            firstPassForCombo == nullptr
                            ? nullptr
                            : firstPassForCombo->findChild<QObject *>(
                                      QStringLiteral("modifierPassCombo0"));

                    bool dropdownStateUpdates =
                            activateCombo(modifierPassCombo, 2);
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    dropdownStateUpdates &=
                            controller.modifierPasses()
                                            .front()
                                            .toMap()
                                            .value(QStringLiteral("id"))
                                            .toString() ==
                                    QStringLiteral("smooth-steering") &&
                            modifierComposition
                                            ->property(
                                                    "firstPassSettingsObjectName")
                                            .toString() ==
                                    QStringLiteral("smoothSteeringSettings");
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 1 failed\n";

                    dropdownStateUpdates &=
                            activateCombo(modifierPassCombo, 3);
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 2 failed\n";
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    QObject *const insertionSettings =
                            modifierComposition
                                    ->property("firstPassSettingsItem")
                                    .value<QObject *>();
                    QObject *const insertionModeCombo =
                            insertionSettings == nullptr
                            ? nullptr
                            : insertionSettings->findChild<QObject *>(
                                      QStringLiteral(
                                              "insertionSteeringModeCombo"));
                    // (Set to: one row, its lowest and highest values typed or scrubbed)
                    QObject *const insertionMinimumField =
                            insertionSettings == nullptr
                            ? nullptr
                            : insertionSettings->findChild<QObject *>(
                                      QStringLiteral(
                                              "insertionAbsoluteMinimumField"));
                    QObject *const insertionMaximumField =
                            insertionSettings == nullptr
                            ? nullptr
                            : insertionSettings->findChild<QObject *>(
                                      QStringLiteral(
                                              "insertionAbsoluteMaximumField"));
                    dropdownStateUpdates &=
                            activateCombo(insertionModeCombo, 1);
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 3 failed\n";
                    QCoreApplication::processEvents();
                    const QVariantMap insertionPass =
                            controller.modifierPasses().front().toMap();
                    dropdownStateUpdates &=
                            insertionPass.value(QStringLiteral("settings"))
                                            .toMap()
                                            .value(QStringLiteral("steerMode"))
                                            .toString() ==
                                    QStringLiteral("absolute");
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 4 failed\n";

                    const auto editInsertionField = [](QObject *field, const QString &text) {
                        if (field == nullptr || !field->setProperty("text", text)) return false;
                        const bool invoked = QMetaObject::invokeMethod(field, "editingFinished");
                        QCoreApplication::processEvents();
                        return invoked;
                    };
                    const auto insertionSetting = [&](const char *key) {
                        return controller.modifierPasses().front().toMap()
                                .value(QStringLiteral("settings")).toMap()
                                .value(QString::fromLatin1(key)).toString();
                    };
                    bool insertionSlidersValid =
                            insertionMinimumField != nullptr &&
                            insertionMaximumField != nullptr &&
                            insertionMinimumField->property("scrubbable").toBool() &&
                            insertionMaximumField->property("scrubbable").toBool() &&
                            editInsertionField(insertionMinimumField, QStringLiteral("-0.375")) &&
                            insertionSetting("steerAbsoluteMin") == QStringLiteral("-0.375") &&
                            editInsertionField(insertionMaximumField, QStringLiteral("0.5")) &&
                            insertionSetting("steerAbsoluteMax") == QStringLiteral("0.5");
                    controller.setModifierPassSetting(
                            0,
                            QStringLiteral("steerAbsoluteMin"),
                            QStringLiteral("-0.625"));
                    QCoreApplication::processEvents();
                    insertionSlidersValid &=
                            insertionMinimumField != nullptr &&
                            insertionMinimumField->property("text").toString() ==
                                    QStringLiteral("-0.625") &&
                            editInsertionField(insertionMinimumField, QStringLiteral("-1")) &&
                            editInsertionField(insertionMaximumField, QStringLiteral("1"));
                    if (!insertionSlidersValid)
                        std::cerr << "insertion Set to: min=" << insertionSetting("steerAbsoluteMin").toStdString()
                                  << " max=" << insertionSetting("steerAbsoluteMax").toStdString() << '\n';

                    selectPage(1);
                    QCoreApplication::processEvents();
                    dropdownStateUpdates &=
                            activateCombo(evaluationTargetCombo, 6);
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 5 failed\n";
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    QObject *const pointTargetIcon =
                            FindVisualChild(evaluationTargetIconRow,
                                            QStringLiteral("evaluationTargetIcon6"));
                    dropdownStateUpdates &=
                            controller.evaluationTargetId() ==
                                    QStringLiteral("point-target") &&
                            pointTargetIcon != nullptr &&
                            pointTargetIcon->property("selected").toBool() &&
                            evaluationTargetSelector
                                            ->property("settingsObjectName")
                                            .toString() ==
                                    QStringLiteral(
                                            "pointTargetEvaluationSettings");
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 6 failed\n";
                    QObject *const pointEditor =
                            evaluationTargetSelector
                                    ->property("settingsItem")
                                    .value<QObject *>();
                    dropdownStateUpdates &= pointEditor != nullptr &&
                            pointEditor->findChild<QObject *>(
                                    QStringLiteral("pointTargetCopyCarButton"))
                                    != nullptr &&
                            pointEditor->findChild<QObject *>(
                                    QStringLiteral("pointTargetCopyCameraButton"))
                                    != nullptr &&
                            pointEditor->findChild<QObject *>(
                                    QStringLiteral("pointTargetPickButton"))
                                    != nullptr;
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 7 failed\n";

                    dropdownStateUpdates &=
                            activateCombo(evaluationTargetCombo, 7);
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 8 failed\n";
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    QObject *const poseEditor =
                            evaluationTargetSelector
                                    ->property("settingsItem")
                                    .value<QObject *>();
                    QObject *const rotationWeightSlider =
                            poseEditor == nullptr ? nullptr
                            : poseEditor->findChild<QObject *>(
                                      QStringLiteral("rotationWeightSlider"));
                    QObject *const rotationWeightField =
                            poseEditor == nullptr ? nullptr
                            : poseEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "rotationWeightSliderValueField"));
                    QObject *const poseSelector =
                            poseEditor == nullptr ? nullptr
                            : poseEditor->findChild<QObject *>(
                                      QStringLiteral("poseTargetSelector"));
                    // (poses are edited in the Triggers panel)
                    QObject *const triggerPoseEditor =
                            root->findChild<QObject *>(QStringLiteral("triggerPoseEditor"));
                    QObject *const poseNameField =
                            triggerPoseEditor == nullptr ? nullptr
                            : triggerPoseEditor->findChild<QObject *>(
                                      QStringLiteral("poseTargetNameField"));
                    QObject *const posePositionSettings =
                            triggerPoseEditor == nullptr ? nullptr
                            : triggerPoseEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "poseTargetPositionSettings"));
                    QObject *const poseRotationSettings =
                            triggerPoseEditor == nullptr ? nullptr
                            : triggerPoseEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "poseTargetRotationSettings"));
                    const auto poseButton = [&](const char *name) {
                        return triggerPoseEditor == nullptr ? nullptr
                                : triggerPoseEditor->findChild<QObject *>(QString::fromLatin1(name));
                    };
                    QObject *const positionFromCameraButton = poseButton("poseTargetPositionFromCameraButton");
                    QObject *const positionFromCarButton = poseButton("poseTargetPositionFromCarButton");
                    QObject *const rotationFromCameraButton = poseButton("poseTargetRotationFromCameraButton");
                    QObject *const rotationFromCarButton = poseButton("poseTargetRotationFromCarButton");
                    const int placedPoseIndex =
                            controller.poseTargets()->addTarget(
                                    7.0,
                                    3.0,
                                    -4.0,
                                    QQuaternion::fromEulerAngles(
                                            10.0F, 20.0F, 30.0F));
                    controller.poseTargets()->selectTarget(placedPoseIndex);
                    controller.editTrigger(QStringLiteral("pose"), placedPoseIndex);
                    QCoreApplication::processEvents();
                    const auto poseModels = root->findChildren<QObject *>(
                            QStringLiteral("poseTargetCarModel"));
                    // Both the depth-tested and X-ray copies of the shared
                    // component must blend each convex hull only once.
                    const bool poseSingleSurface = poseModels.size() >= 2 &&
                            std::all_of(poseModels.cbegin(), poseModels.cend(), [](QObject *model) {
                                const QQmlListReference materials(model, "materials");
                                if (!materials.isValid() || materials.count() != 1) return false;
                                const QObject *material = materials.at(0);
                                if (material == nullptr) return false;
                                const auto *meta = material->metaObject();
                                const int index = meta->indexOfProperty("cullMode");
                                if (index < 0) return false;
                                const QMetaProperty cull = meta->property(index);
                                bool found = false;
                                const int frontOnly = cull.enumerator().keyToValue("BackFaceCulling", &found);
                                return found && cull.read(material).toInt() == frontOnly &&
                                       !model->property("castsShadows").toBool() &&
                                       !model->property("receivesShadows").toBool();
                            });
                    if (!poseSingleSurface)
                        std::cerr << "pose preview: translucent hull blends back faces\n";
                    const double initialPoseX =
                            controller.poseTargets()
                                    ->selectedTarget()
                                    .value(QStringLiteral("x"))
                                    .toDouble();
                    const double initialPoseYaw =
                            controller.poseTargets()
                                    ->selectedTarget()
                                    .value(QStringLiteral("yawDegrees"))
                                    .toDouble();
                    QObject *const poseGizmo = root->findChild<QObject *>(QStringLiteral("poseGizmo"));
                    bool poseSliderValid =
                            rotationWeightSlider != nullptr &&
                            rotationWeightField != nullptr &&
                            rotationWeightField
                                    ->property("exactValueEditor").toBool() &&
                            rotationWeightSlider->property("from").toReal() ==
                                    0.0 &&
                            rotationWeightSlider->property("to").toReal() ==
                                    100.0 &&
                            poseEditor != nullptr &&
                            poseSelector != nullptr &&
                            poseNameField != nullptr &&
                            posePositionSettings != nullptr &&
                            poseRotationSettings != nullptr &&
                            positionFromCameraButton != nullptr &&
                            positionFromCameraButton->property("enabled").toBool() &&
                            positionFromCarButton != nullptr &&
                            positionFromCarButton->property("enabled").toBool() &&
                            rotationFromCameraButton != nullptr &&
                            rotationFromCameraButton->property("enabled").toBool() &&
                            rotationFromCarButton != nullptr &&
                            rotationFromCarButton->property("enabled").toBool() &&
                            placedPoseIndex == 1 &&
                            poseSelector->property("count").toInt() == 2 &&
                            poseSelector->property("currentIndex").toInt() ==
                                    1 &&
                            poseSingleSurface &&
                            // (its handles' drags: tests/box_gizmo_tests.cpp)
                            poseGizmo != nullptr &&
                            QMetaObject::invokeMethod(poseGizmo, "moved", Q_ARG(QVector3D, QVector3D(9.0F, 3.0F, -4.0F))) &&
                            QMetaObject::invokeMethod(poseGizmo, "turned",
                                    Q_ARG(QQuaternion, QQuaternion::fromEulerAngles(10.0F, 40.0F, 30.0F)));
                    controller.focusSelectedPoseTarget();
                    QCoreApplication::processEvents();
                    poseSliderValid &=
                            controller.poseTargets()
                                            ->selectedTarget()
                                            .value(QStringLiteral("x"))
                                            .toDouble() != initialPoseX &&
                            controller.poseTargets()
                                            ->selectedTarget()
                                            .value(
                                                    QStringLiteral(
                                                            "yawDegrees"))
                                            .toDouble() > initialPoseYaw &&
                            controller.evaluationTargetSettings()
                                            .value(QStringLiteral("x"))
                                            .toDouble() != initialPoseX &&
                            viewport->property("cuboidFocused").toBool() &&
                            viewport->property("cameraTarget")
                                            .value<QVector3D>() ==
                                    controller.poseTargets()
                                            ->selectedTarget()
                                            .value(
                                                    QStringLiteral(
                                                            "position"))
                                            .value<QVector3D>();
                    poseSliderValid &=
                            InvokeSliderValueCommit(
                                    rotationWeightField,
                                    QStringLiteral("37.5"),
                                    true) &&
                            controller.evaluationTargetSettings()
                                            .value(
                                                    QStringLiteral(
                                                            "rotationWeightPercent"))
                                            .toString() ==
                                    QStringLiteral("37.5") &&
                            std::abs(
                                    rotationWeightSlider
                                                    ->property("value")
                                                    .toReal() -
                                    37.5) < 0.000001 &&
                            InvokeSliderValueCommit(
                                    rotationWeightField,
                                    QStringLiteral("50"),
                                    true);
                    const QVector3D cameraPlacement = viewport
                            ->property("sceneCameraPosition")
                            .value<QVector3D>();
                    const QQuaternion cameraRotation = viewport
                            ->property("sceneCameraRotation").value<QQuaternion>();
                    const auto pose = [&]() { return controller.poseTargets()->selectedTarget(); };
                    const auto posePosition = [&]() { return pose().value(QStringLiteral("position")).value<QVector3D>(); };
                    const auto poseRotation = [&]() { return pose().value(QStringLiteral("rotation")).value<QQuaternion>(); };
                    const auto same = [](const QQuaternion &a, const QQuaternion &b) {
                        return std::abs(QQuaternion::dotProduct(a.normalized(), b.normalized())) > 0.99999F;
                    };
                    // Position and rotation are taken on their own: each
                    // button leaves the other as it was.
                    const QQuaternion rotationBefore = poseRotation();
                    poseSliderValid &= QMetaObject::invokeMethod(positionFromCameraButton, "clicked");
                    QCoreApplication::processEvents();
                    poseSliderValid &= posePosition() == cameraPlacement && same(poseRotation(), rotationBefore);
                    poseSliderValid &= QMetaObject::invokeMethod(rotationFromCameraButton, "clicked");
                    QCoreApplication::processEvents();
                    // A pose from the camera faces where the camera looks (a
                    // car drives along its +Z, a camera looks along its -Z)
                    // with the camera's right on its right (the car's -X).
                    const QQuaternion fromCamera = poseRotation();
                    poseSliderValid &= posePosition() == cameraPlacement &&
                            (fromCamera.rotatedVector(QVector3D(0, 0, 1)) -
                             cameraRotation.rotatedVector(QVector3D(0, 0, -1))).length() < 1e-3F &&
                            (fromCamera.rotatedVector(QVector3D(-1, 0, 0)) -
                             cameraRotation.rotatedVector(QVector3D(1, 0, 0))).length() < 1e-3F;
                    poseSliderValid &= QMetaObject::invokeMethod(positionFromCarButton, "clicked");
                    QCoreApplication::processEvents();
                    poseSliderValid &= posePosition() == viewer.carPosition() && same(poseRotation(), fromCamera);
                    poseSliderValid &= QMetaObject::invokeMethod(rotationFromCarButton, "clicked");
                    QCoreApplication::processEvents();
                    poseSliderValid &= posePosition() == viewer.carPosition() &&
                            same(poseRotation(), viewer.carRotation());
                    // Down to the ground: from 5 m above the car, back about where it rests
                    {
                        const QVector3D car = viewer.carPosition();
                        const double ground = viewer.groundHeightUnder(car + QVector3D(0, 5, 0), viewer.carRotation());
                        const bool landed = std::isfinite(ground) && std::abs(ground - car.y()) < 0.3;
                        if (!landed) std::cerr << "pose: down to the ground " << ground << " for the car at " << car.y() << '\n';
                        poseSliderValid &= landed;
                    }
                    // Wheel on a point: turning the pose keeps the wheel's lowest point where it was
                    {
                        auto *const poses = controller.poseTargets();
                        bool kept = poses->wheelsKnown() && poses->keepWheelOnPoint(1);
                        const auto point = [&] {
                            const QVariantMap edited = poses->editedTarget();
                            return QVector3D(edited.value(QStringLiteral("wheelX")).toFloat(),
                                             edited.value(QStringLiteral("wheelY")).toFloat(),
                                             edited.value(QStringLiteral("wheelZ")).toFloat());
                        };
                        const auto editedPosition = [&] {
                            return poses->editedTarget().value(QStringLiteral("position")).value<QVector3D>();
                        };
                        const QVector3D before = point();
                        const QVector3D placed = editedPosition();
                        kept &= poses->setRotationComponent(poses->editedIndex(), QStringLiteral("roll"), QStringLiteral("25"));
                        kept &= poses->setRotationComponent(poses->editedIndex(), QStringLiteral("yaw"), QStringLiteral("-40"));
                        // (its lowest point found again where the turned car now is)
                        kept &= editedPosition() != placed && poses->keepWheelOnPoint(-1) && poses->keepWheelOnPoint(1) &&
                                (point() - before).length() < 1e-3F;
                        poses->keepWheelOnPoint(-1);
                        if (!kept) std::cerr << "pose: wheel on a point moved the wheel (" << (point() - before).length()
                                             << " m)\n";
                        poseSliderValid &= kept;
                    }
                    // Preview extent after the last input: inputs shown from History run to their own last
                    // input plus the time after it, not the base's
                    {
                        const bool wasAfter = controller.previewExtentAfterInputs();
                        const QString wasAfterMs = controller.previewExtentAfterMs();
                        const QString base = viewer.previewInputScript();
                        controller.setPreviewExtentAfterInputs(true);
                        controller.setPreviewExtentAfterMs(QStringLiteral("500"));
                        viewer.setPreviewingHistory(true);
                        viewer.setPreviewInputScript(QStringLiteral("0.00 press up\n1.00 rel up"));
                        viewer.setSelectedRunId(QStringLiteral("preview"));
                        const bool ownExtent = WaitUntil([&] {
                            QCoreApplication::processEvents();
                            const QVariantList span = viewer.selectedRunTimeSpan();
                            return span.size() == 2 && span[1].toDouble() == 1500.0;
                        }, 15000);
                        if (!ownExtent) {
                            const QVariantList span = viewer.selectedRunTimeSpan();
                            std::cerr << "preview extent: a History run ends at "
                                      << (span.size() == 2 ? span[1].toDouble() : -1.0) << " ms, not 1500\n";
                        }
                        poseSliderValid &= ownExtent;
                        viewer.setPreviewingHistory(false);
                        viewer.setPreviewInputScript(base);
                        controller.setPreviewExtentAfterMs(wasAfterMs);
                        controller.setPreviewExtentAfterInputs(wasAfter);
                    }
                    // Edit in the Target panel: the target's own pose, following its choice
                    {
                        const QString before = controller.evaluationTargetId();
                        controller.setEvaluationTargetId(QStringLiteral("pose-target"));
                        const int other = controller.poseTargets()->addTarget(1.0, 2.0, 3.0, QQuaternion());
                        controller.poseTargets()->selectTarget(placedPoseIndex);
                        controller.editTrigger(QStringLiteral("pose"), other);
                        controller.editTargetTrigger(true);
                        QCoreApplication::processEvents();
                        bool follows = controller.targetTriggerEditing() &&
                                controller.editedTriggerKind() == QStringLiteral("pose") &&
                                controller.poseTargets()->editedIndex() == placedPoseIndex;
                        controller.poseTargets()->selectTarget(other);
                        QCoreApplication::processEvents();
                        follows &= controller.poseTargets()->editedIndex() == other;
                        controller.setEvaluationTargetId(QStringLiteral("time"));
                        QCoreApplication::processEvents();
                        follows &= !controller.targetTriggerEditing();
                        if (!follows) std::cerr << "pose: Edit in the Target panel doesn't follow the target's pose\n";
                        // the gauges' panels: the car's speed, gear and revs
                        QObject *const speedValue = root->findChild<QObject *>(QStringLiteral("speedometerValue"));
                        QObject *const gearValue = root->findChild<QObject *>(QStringLiteral("gearValue"));
                        const bool gaugesShown = speedValue != nullptr && gearValue != nullptr &&
                                speedValue->property("text").toString() == QString::number(viewer.carSpeedKmh()) &&
                                gearValue->property("text").toString() == viewer.carGear() &&
                                viewer.carRevsShare() >= 0.0 && viewer.carRevsShare() <= 1.0;
                        if (!gaugesShown) std::cerr << "gauges: not the car's values\n";
                        poseSliderValid &= gaugesShown;
                        // the whole run beside the timeline: whole ticks a pixel, so a click lands on an
                        // exact time (30 s over 600 px: 5 ticks a pixel, 14.50 s at pixel 290)
                        {
                            using Overview = forevertas::viewer::RaceOverviewItem;
                            const Overview::Scale wide = Overview::ScaleFor(3000, 600.0);
                            const Overview::Scale roomy = Overview::ScaleFor(1000, 2500.0);
                            QObject *const overview = root->findChild<QObject *>(QStringLiteral("raceOverview"));
                            const bool exact = wide.ticksPerPixel == 5 && Overview::TickAt(wide, 290.4, 3000) == 1450 &&
                                    Overview::TickAt(wide, 1e6, 3000) == 2999 && roomy.pixelsPerTick == 2 &&
                                    Overview::TickAt(roomy, 5.0, 1000) == 2 && overview != nullptr &&
                                    overview->property("windowTicks").toDouble() > 0.0;
                            if (!exact) std::cerr << "overview: clicks don't land on exact ticks\n";
                            poseSliderValid &= exact;
                        }
                        // a window's bars: the zoomed one shows the window and 30 % each side (at least
                        // half a second); the whole run's only moves the window, its length kept
                        {
                            using Track = forevertas::viewer::WindowTrackItem;
                            const Track::Range close = Track::ZoomedRange(131000, 136000, false, 300000, 10);
                            const Track::Range start = Track::ZoomedRange(0, 200, false, 23770, 10);
                            const bool ranges = close.fromMs == 129500 && close.toMs == 137500 &&
                                    start.fromMs == 0 && start.toMs == 700 &&
                                    Track::MovedStart(131000, 136000, 200000, 200000, true, 300000, 10) == 197500 &&
                                    Track::MovedStart(131000, 136000, 133000, 143000, false, 300000, 10) == 141000 &&
                                    Track::MovedStart(131000, 136000, 299000, 299000, true, 300000, 10) == 295000;
                            if (!ranges) std::cerr << "window bars: wrong ranges or moves\n";
                            poseSliderValid &= ranges;
                            // (the target's bars: each pass has its own)
                            QObject *const targetSettings =
                                    evaluationTargetSelector != nullptr
                                            ? evaluationTargetSelector->property("settingsItem").value<QObject *>()
                                            : nullptr;
                            auto *const whole = targetSettings == nullptr ? nullptr : qobject_cast<QQuickItem *>(
                                    targetSettings->findChild<QObject *>(QStringLiteral("timeWindowWholeRun")));
                            auto *const zoomed = targetSettings == nullptr ? nullptr : qobject_cast<QQuickItem *>(
                                    targetSettings->findChild<QObject *>(QStringLiteral("timeWindowZoomed")));
                            const auto window = [&] {
                                const QVariantMap settings = controller.evaluationTargetSettings();
                                return std::pair<qint64, qint64>(
                                        settings.value(QStringLiteral("minTimeMs")).toLongLong(),
                                        settings.value(QStringLiteral("maxTimeMs")).toLongLong());
                            };
                            const auto press = [](QQuickItem *item, QEvent::Type type, qreal x) {
                                const QPointF at(x, 4.0);
                                QMouseEvent event(type, at, item->mapToScene(at), item->mapToGlobal(at),
                                                  Qt::LeftButton,
                                                  type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                                                  Qt::NoModifier);
                                QCoreApplication::sendEvent(item, &event);
                            };
                            bool bars = whole != nullptr && zoomed != nullptr && whole->width() > 50.0 &&
                                    zoomed->width() > 50.0;
                            if (bars) {
                                controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
                                controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("100"));
                                controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("300"));
                                QCoreApplication::processEvents();
                                // a click on the whole run far from the window puts it there, as long
                                press(whole, QEvent::MouseButtonPress, whole->width() * 0.8);
                                press(whole, QEvent::MouseButtonRelease, whole->width() * 0.8);
                                QCoreApplication::processEvents();
                                const auto moved = window();
                                bars &= moved.first > 300 && moved.second - moved.first == 200;
                                // the zoomed bar: an end grabbed, then the arrow keys move it a tick
                                const Track::Range shown = Track::ZoomedRange(
                                        moved.first, moved.second, false,
                                        std::max<qint64>(viewer.durationMs(), moved.second), 10);
                                const qreal startX = zoomed->width() * static_cast<qreal>(moved.first - shown.fromMs) /
                                        static_cast<qreal>(shown.toMs - shown.fromMs);
                                press(zoomed, QEvent::MouseButtonPress, startX);
                                press(zoomed, QEvent::MouseButtonRelease, startX);
                                QCoreApplication::processEvents();
                                const auto grabbed = window();
                                QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                                QCoreApplication::sendEvent(zoomed, &right);
                                QCoreApplication::processEvents();
                                const auto nudged = window();
                                bars &= nudged.first == grabbed.first + 10 && nudged.second == grabbed.second;
                                if (!bars)
                                    std::cerr << "window bars: moved " << moved.first << "-" << moved.second
                                              << ", grabbed " << grabbed.first << "-" << grabbed.second << ", nudged "
                                              << nudged.first << "-" << nudged.second << '\n';
                            } else {
                                std::cerr << "window bars: not shown\n";
                            }
                            poseSliderValid &= bars;
                        }
                        poseSliderValid &= follows;
                        controller.setEvaluationTargetId(before);
                        controller.poseTargets()->removeTarget(other);
                        controller.poseTargets()->selectTarget(placedPoseIndex);
                        controller.editTrigger(QStringLiteral("pose"), placedPoseIndex);
                        QCoreApplication::processEvents();
                    }
                    if (!poseSliderValid) {
                        std::cerr << "pose: x " << initialPoseX << " -> "
                                  << controller.poseTargets()->selectedTarget().value(QStringLiteral("x")).toDouble()
                                  << ", yaw " << initialPoseYaw << " -> "
                                  << controller.poseTargets()->selectedTarget().value(QStringLiteral("yawDegrees")).toDouble()
                                  << ", focused " << viewport->property("cuboidFocused").toBool()
                                  << '\n';
                        std::cerr
                                << "pose slider editor: field="
                                << (rotationWeightField != nullptr
                                            ? rotationWeightField
                                                      ->property("text")
                                                      .toString()
                                                      .toStdString()
                                            : "<missing>")
                                << ", stored="
                                << controller.evaluationTargetSettings()
                                           .value(
                                                   QStringLiteral(
                                                           "rotationWeightPercent"))
                                           .toString()
                                           .toStdString()
                                << ", slider="
                                << (rotationWeightSlider != nullptr
                                            ? rotationWeightSlider
                                                      ->property("value")
                                                      .toReal()
                                            : -999.0)
                                << '\n';
                    }

                    dropdownStateUpdates &=
                            activateCombo(evaluationTargetCombo, 3);
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 9 failed\n";
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    QObject *const cuboidEditor =
                            evaluationTargetSelector
                                    ->property("settingsItem")
                                    .value<QObject *>();
                    QObject *const cuboidSelector =
                            cuboidEditor == nullptr ? nullptr
                            : cuboidEditor->findChild<QObject *>(
                                    QStringLiteral("shapeTargetSelector"));
                    // (boxes and shapes are edited in the Triggers panel)
                    QObject *const triggerShapeEditor =
                            root->findChild<QObject *>(QStringLiteral("triggerShapeEditor"));
                    const auto inEditor = [&](const char *name) {
                        return triggerShapeEditor == nullptr ? nullptr
                                : triggerShapeEditor->findChild<QObject *>(QLatin1String(name));
                    };
                    // (a Repeater's button: found in the visual tree)
                    QObject *const addCuboidButton = FindVisualItem(
                            qobject_cast<QQuickWindow *>(root)->contentItem(), QStringLiteral("addBoxTriggerButton"));
                    QObject *const duplicateCuboidButton = inEditor("duplicateShapeTargetButton");
                    QObject *const focusCuboidButton = inEditor("focusShapeTargetButton");
                    QObject *const removeCuboidButton = inEditor("removeShapeTargetButton");
                    QObject *const cuboidNameField = inEditor("shapeTargetNameField");
                    QObject *const moveCuboidToCameraButton = inEditor("moveShapeTargetToCameraButton");
                    QObject *const moveCuboidToCarButton = inEditor("moveShapeTargetToCarButton");
                    const int placedIndex =
                            controller.cuboidTargets()->addTarget(
                                    14.0, 3.0, -2.0);
                    // the target uses it once picked (a new one is only the one edited)
                    controller.cuboidTargets()->selectTarget(placedIndex);
                    QCoreApplication::processEvents();
                    const int initialCuboidModels =
                            root->findChildren<QObject *>(
                                        QStringLiteral("cuboidTargetModel"))
                                    .size();
                    const QList<QObject *> initialCuboidModelObjects =
                            root->findChildren<QObject *>(
                                    QStringLiteral("cuboidTargetModel"));
                    const double initialCuboidSize =
                            controller.cuboidTargets()
                                    ->selectedTarget()
                                    .value(QStringLiteral("sizeX"))
                                    .toDouble();
                    bool cuboidEditorValid =
                            cuboidEditor != nullptr &&
                            cuboidSelector != nullptr &&
                            addCuboidButton != nullptr &&
                            duplicateCuboidButton != nullptr &&
                            focusCuboidButton != nullptr &&
                            removeCuboidButton != nullptr &&
                            cuboidNameField != nullptr &&
                            moveCuboidToCameraButton != nullptr &&
                            moveCuboidToCameraButton
                                    ->property("enabled").toBool() &&
                            moveCuboidToCarButton != nullptr &&
                            moveCuboidToCarButton
                                    ->property("enabled").toBool() &&
                            placedIndex == 1 &&
                            cuboidSelector->property("count").toInt() == 3 &&
                            cuboidSelector->property("currentIndex").toInt() ==
                                    1 &&
                            initialCuboidModels >= 4 &&
                            removeCuboidButton->property("enabled").toBool();
                    controller.focusSelectedCuboid();
                    QCoreApplication::processEvents();
                    // A model rebuilt by an edit destroys the cuboid's models: counted exactly, whatever the load.
                    int cuboidModelsDestroyed = 0;
                    std::vector<QMetaObject::Connection> cuboidModelWatch;
                    for (QObject *model : initialCuboidModelObjects) {
                        cuboidModelWatch.push_back(QObject::connect(model, &QObject::destroyed, &application,
                                                                    [&cuboidModelsDestroyed] { ++cuboidModelsDestroyed; }));
                    }
                    QObject *const boxGizmo = root->findChild<QObject *>(QStringLiteral("boxGizmo"));
                    QElapsedTimer cuboidStressTimer;
                    cuboidStressTimer.start();
                    const double cuboidStressCpuStart = ThreadCpuMs();
                    for (int edit = 0; edit < 1000; ++edit) {
                        controller.cuboidTargets()->resizeSelected(
                                QStringLiteral("x"), 0.001);
                    }
                    QCoreApplication::processEvents();
                    const QList<QObject *> cuboidModelsAfterStress =
                            root->findChildren<QObject *>(
                                    QStringLiteral("cuboidTargetModel"));
                    const qint64 cuboidStressElapsedMs =
                            cuboidStressTimer.elapsed();
                    // (its CPU time: a busy computer slows the wall clock, not the work this thread does)
                    const double cuboidStressCpuMs = ThreadCpuMs() - cuboidStressCpuStart;
                    for (const QMetaObject::Connection &watch : cuboidModelWatch) QObject::disconnect(watch);
                    cuboidEditorValid &=
                            viewport != nullptr &&
                            viewport->property("cuboidFocused").toBool() &&
                            viewport->property("cameraTarget")
                                            .value<QVector3D>() ==
                                    QVector3D(14.0F, 3.0F, -2.0F) &&
                            boxGizmo != nullptr &&
                            QMetaObject::invokeMethod(boxGizmo, "resized", Q_ARG(QVector3D,
                                    controller.cuboidTargets()->selectedTarget().value(QStringLiteral("size"))
                                                    .value<QVector3D>() + QVector3D(2.0F, 0.0F, 0.0F)));
                    QCoreApplication::processEvents();
                    cuboidEditorValid &=
                            controller.cuboidTargets()
                                            ->selectedTarget()
                                            .value(QStringLiteral("sizeX"))
                                            .toDouble() >
                                    initialCuboidSize &&
                            // no model rebuilt by the 1000 edits (counted, not timed); the CPU time only guards
                            // against an edit grown pathologically slow (a heavily loaded computer made it
                            // 1.56 s, unloaded far less)
                            cuboidModelsDestroyed == 0 &&
                            cuboidStressCpuMs < 5000.0 &&
                            cuboidModelsAfterStress ==
                                    initialCuboidModelObjects &&
                            controller.evaluationTargetSettings()
                                            .value(QStringLiteral("sizeX"))
                                            .toDouble() >
                                    initialCuboidSize;
                    const QVector3D cuboidCameraPlacement = viewport
                            ->property("sceneCameraPosition")
                            .value<QVector3D>();
                    cuboidEditorValid &= QMetaObject::invokeMethod(
                            moveCuboidToCameraButton, "clicked");
                    QCoreApplication::processEvents();
                    cuboidEditorValid &=
                            controller.cuboidTargets()
                                    ->selectedTarget()
                                    .value(QStringLiteral("center"))
                                    .value<QVector3D>() ==
                                    cuboidCameraPlacement &&
                            QMetaObject::invokeMethod(
                                    moveCuboidToCarButton, "clicked");
                    QCoreApplication::processEvents();
                    cuboidEditorValid &=
                            controller.cuboidTargets()
                                    ->selectedTarget()
                                    .value(QStringLiteral("center"))
                                    .value<QVector3D>() == viewer.carPosition();
                    if (!cuboidEditorValid) {
                        std::cerr
                                << "cuboid editor checks: objects="
                                << (cuboidEditor != nullptr) << "/"
                                << (cuboidSelector != nullptr) << "/"
                                << (addCuboidButton != nullptr) << "/"
                                << (duplicateCuboidButton != nullptr) << "/"
                                << (focusCuboidButton != nullptr) << "/"
                                << (removeCuboidButton != nullptr) << "/"
                                << (cuboidNameField != nullptr)
                                << ", placed=" << placedIndex
                                << ", combo="
                                << (cuboidSelector == nullptr
                                            ? -1
                                            : cuboidSelector
                                                      ->property("count")
                                                      .toInt())
                                << "/"
                                << (cuboidSelector == nullptr
                                            ? -1
                                            : cuboidSelector
                                                      ->property("currentIndex")
                                                      .toInt())
                                << ", models=" << initialCuboidModels
                                << ", stressMs=" << cuboidStressElapsedMs << " (cpu " << cuboidStressCpuMs << ")"
                                << ", modelsDestroyed=" << cuboidModelsDestroyed
                                << ", modelStable="
                                << (cuboidModelsAfterStress == initialCuboidModelObjects)
                                << ", focus="
                                << (viewport != nullptr &&
                                    viewport->property("cuboidFocused").toBool())
                                << ", size="
                                << controller.cuboidTargets()
                                           ->selectedTarget()
                                           .value(QStringLiteral("sizeX"))
                                           .toDouble()
                                << "/" << initialCuboidSize << '\n';
                    }
                    dropdownStateUpdates &= cuboidEditorValid;
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 10 failed\n";

                    dropdownStateUpdates &=
                            activateCombo(evaluationTargetCombo, 4);
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 11 failed\n";
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    // (shapes are edited in the Triggers panel)
                    QObject *const customEditor =
                            root->findChild<QObject *>(QStringLiteral("triggerShapeEditor"));
                    QObject *const customPlaneSetting =
                            customEditor == nullptr ? nullptr
                            : customEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "customVolumePlaneSetting"));
                    QObject *const customDepthField =
                            customEditor == nullptr ? nullptr
                            : customEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "customVolumeDepthField"));
                    QObject *const drawCustomVolumeButton =
                            customEditor == nullptr ? nullptr
                            : customEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "drawCustomVolumeButton"));
                    QObject *const cancelCustomDrawingButton =
                            customEditor == nullptr ? nullptr
                            : customEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "cancelCustomVolumeDrawingButton"));
                    QObject *const moveCustomToCameraButton =
                            customEditor == nullptr ? nullptr
                            : customEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "moveShapeTargetToCameraButton"));
                    QObject *const moveCustomToCarButton =
                            customEditor == nullptr ? nullptr
                            : customEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "moveShapeTargetToCarButton"));
                    const int initialCustomModels =
                            root->findChildren<QObject *>(
                                        QStringLiteral(
                                                "customVolumeTargetModel"))
                                    .size();
                    // the shape picked in the Triggers panel, shown
                    const int shapePage = currentPage();
                    selectPage(4);
                    controller.editTrigger(QStringLiteral("shape"), 0);
                    QCoreApplication::processEvents();
                    controller.customVolumeTargets()->setDepth(
                            0, QStringLiteral("6.5"));
                    controller.beginCustomVolumeDrawing();
                    QVariant projectedPlanePoint;
                    QVariant secondProjectedPlanePoint;
                    bool customVolumeEditorValid =
                            customEditor != nullptr &&
                            customPlaneSetting != nullptr &&
                            customDepthField != nullptr &&
                            drawCustomVolumeButton != nullptr &&
                            cancelCustomDrawingButton != nullptr &&
                            moveCustomToCameraButton != nullptr &&
                            moveCustomToCarButton != nullptr &&
                            controller.customVolumeDrawing() &&
                            initialCustomModels >= 2 &&
                            QMetaObject::invokeMethod(
                                    viewport,
                                    "customPlanePoint",
                                    Q_RETURN_ARG(
                                            QVariant,
                                            projectedPlanePoint),
                                    Q_ARG(QVariant, QVariant(400.0)),
                                    Q_ARG(QVariant, QVariant(300.0))) &&
                            QMetaObject::invokeMethod(
                                    viewport,
                                    "customPlanePoint",
                                    Q_RETURN_ARG(
                                            QVariant,
                                            secondProjectedPlanePoint),
                                    Q_ARG(QVariant, QVariant(600.0)),
                                    Q_ARG(QVariant, QVariant(450.0))) &&
                            projectedPlanePoint.canConvert<QVector3D>() &&
                            secondProjectedPlanePoint.canConvert<QVector3D>() &&
                            projectedPlanePoint.value<QVector3D>()
                                            .distanceToPoint(
                                                    secondProjectedPlanePoint
                                                            .value<QVector3D>()) >
                                    0.01F &&
                            controller.customVolumeTargets()->addVertexWorld(
                                    -2.0, 0.0, -2.0) &&
                            controller.customVolumeTargets()->addVertexWorld(
                                    2.0, 0.0, -2.0) &&
                            controller.customVolumeTargets()->addVertexWorld(
                                    0.0, 0.0, 2.0);
                    controller.finishCustomVolumeDrawing();
                    controller.focusSelectedCustomVolume();
                    QCoreApplication::processEvents();
                    if (projectedPlanePoint.canConvert<QVector3D>() &&
                        secondProjectedPlanePoint.canConvert<QVector3D>() &&
                        projectedPlanePoint.value<QVector3D>()
                                        .distanceToPoint(
                                                secondProjectedPlanePoint
                                                        .value<QVector3D>()) <=
                                0.01F) {
                        const QVector3D first =
                                projectedPlanePoint.value<QVector3D>();
                        const QVector3D second =
                                secondProjectedPlanePoint.value<QVector3D>();
                        std::cerr
                                << "custom plane projection collapsed: "
                                << first.x() << "," << first.y() << ","
                                << first.z() << " / " << second.x() << ","
                                << second.y() << "," << second.z() << '\n';
                    }
                    customVolumeEditorValid &=
                            !controller.customVolumeDrawing() &&
                            controller.evaluationTargetSettings()
                                            .value(QStringLiteral("depth"))
                                            .toString() ==
                                    QStringLiteral("6.5") &&
                            controller.evaluationTargetSettings()
                                            .value(QStringLiteral("polygon"))
                                            .toString() ==
                                    QStringLiteral("-2,-2;2,-2;0,2") &&
                            viewport->property("cuboidFocused").toBool() &&
                            root->findChildren<QObject *>(
                                        QStringLiteral(
                                                "customVolumePlaneChoiceXZ"))
                                            .size() >= 2 &&
                            root->findChildren<QObject *>(
                                        QStringLiteral(
                                                "customVolumeDepthHandle"))
                                            .size() >= 2;
                    const QVector3D customCameraPlacement = viewport
                            ->property("sceneCameraPosition")
                            .value<QVector3D>();
                    customVolumeEditorValid &= QMetaObject::invokeMethod(
                            moveCustomToCameraButton, "clicked");
                    QCoreApplication::processEvents();
                    customVolumeEditorValid &=
                            controller.customVolumeTargets()
                                    ->selectedTarget()
                                    .value(QStringLiteral("origin"))
                                    .value<QVector3D>() ==
                                    customCameraPlacement &&
                            QMetaObject::invokeMethod(
                                    moveCustomToCarButton, "clicked");
                    QCoreApplication::processEvents();
                    customVolumeEditorValid &=
                            controller.customVolumeTargets()
                                    ->selectedTarget()
                                    .value(QStringLiteral("origin"))
                                    .value<QVector3D>() == viewer.carPosition();
                    selectPage(shapePage);
                    if (!customVolumeEditorValid) std::cerr << "shape editor: editor=" << (customEditor != nullptr)
                                                            << " drawing=" << controller.customVolumeDrawing() << '\n';
                    dropdownStateUpdates &= customVolumeEditorValid;
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 12 failed\n";

                    dropdownStateUpdates &=
                            activateCombo(evaluationTargetCombo, 0);
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 13 failed\n";
                    dropdownStateUpdates &=
                            activateCombo(modifierPassCombo, 0);
                    if (!dropdownStateUpdates) std::cerr << "dropdown step 14 failed\n";
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    QObject *const velocityEditor =
                            evaluationTargetSelector
                                    ->property("settingsItem")
                                    .value<QObject *>();
                    QObject *const minimumAlignmentSlider =
                            velocityEditor == nullptr ? nullptr
                            : velocityEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "minimumAlignmentSlider"));
                    QObject *const minimumAlignmentField =
                            velocityEditor == nullptr ? nullptr
                            : velocityEditor->findChild<QObject *>(
                                      QStringLiteral(
                                              "minimumAlignmentSliderValueField"));
                    bool velocitySliderValid =
                            minimumAlignmentSlider != nullptr &&
                            minimumAlignmentField != nullptr &&
                            minimumAlignmentField
                                    ->property("exactValueEditor").toBool() &&
                            minimumAlignmentSlider->property("from").toReal() ==
                                    -100.0 &&
                            minimumAlignmentSlider->property("to").toReal() ==
                                    100.0;
                    velocitySliderValid &=
                            InvokeSliderValueCommit(
                                    minimumAlignmentField,
                                    QStringLiteral("-12.5"),
                                    true) &&
                            controller.evaluationTargetSettings()
                                            .value(
                                                    QStringLiteral(
                                                            "minAlignmentPercent"))
                                            .toString() ==
                                    QStringLiteral("-12.5") &&
                            std::abs(
                                    minimumAlignmentSlider
                                                    ->property("value")
                                                    .toReal() +
                                    12.5) < 0.000001 &&
                            InvokeSliderValueCommit(
                                    minimumAlignmentField,
                                    QStringLiteral("-100"),
                                    true);
                    if (!velocitySliderValid) {
                        std::cerr
                                << "velocity slider editor: field="
                                << (minimumAlignmentField != nullptr
                                            ? minimumAlignmentField
                                                      ->property("text")
                                                      .toString()
                                                      .toStdString()
                                            : "<missing>")
                                << ", stored="
                                << controller.evaluationTargetSettings()
                                           .value(
                                                   QStringLiteral(
                                                           "minAlignmentPercent"))
                                           .toString()
                                           .toStdString()
                                << ", slider="
                                << (minimumAlignmentSlider != nullptr
                                            ? minimumAlignmentSlider
                                                      ->property("value")
                                                      .toReal()
                                            : -999.0)
                                << '\n';
                    }

                    controller.setModifierPassId(
                            0, QStringLiteral("random-steering"));
                    controller.setEvaluationTargetId(
                            QStringLiteral("velocity"));
                    QCoreApplication::processEvents();
                    QObject *const firstPassBefore =
                            modifierComposition
                                    ->property("firstRenderedPass")
                                    .value<QObject *>();
                    QObject *const firstPassSettings =
                            modifierComposition
                                    ->property("firstPassSettingsItem")
                                    .value<QObject *>();
                    QObject *const minimumTimeField = firstPassSettings == nullptr
                            ? nullptr
                            : firstPassSettings->findChild<QObject *>(
                                      QStringLiteral("minimumTimeField"));
                    const int rebuildCountBefore =
                            modifierComposition->property("rebuildCount").toInt();
                    const bool focusRequested = minimumTimeField != nullptr &&
                            QMetaObject::invokeMethod(
                                    minimumTimeField,
                                    "forceActiveFocus",
                                    Qt::DirectConnection);
                    QCoreApplication::processEvents();
                    const bool focusedBeforeUpdate =
                            minimumTimeField != nullptr &&
                            (minimumTimeField->property("activeFocus").toBool() ||
                             minimumTimeField->property("focus").toBool());
                    controller.setModifierPassSetting(
                            0,
                            QStringLiteral("minTimeMs"),
                            QStringLiteral("1010"));
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    QObject *const firstPassAfter =
                            modifierComposition
                                    ->property("firstRenderedPass")
                                    .value<QObject *>();
                    const QVariantMap updatedPass =
                            controller.modifierPasses().front().toMap();
                    const bool modifierFocusStable = focusRequested &&
                            focusedBeforeUpdate &&
                            firstPassBefore == firstPassAfter &&
                            modifierComposition->property("rebuildCount").toInt() ==
                                    rebuildCountBefore &&
                            minimumTimeField != nullptr &&
                            (minimumTimeField->property("activeFocus").toBool() ||
                             minimumTimeField->property("focus").toBool()) &&
                            updatedPass.value(QStringLiteral("settings"))
                                            .toMap()
                                            .value(QStringLiteral("minTimeMs"))
                                            .toString() ==
                                    QStringLiteral("1010");
                    const bool unboundedFieldsScrubbable =
                            minimumTimeField != nullptr &&
                            minimumTimeField->property("scrubbable").toBool();
                    controller.setModifierPassSetting(
                            0,
                            QStringLiteral("minTimeMs"),
                            QStringLiteral("1000"));
                    QCoreApplication::processEvents();
                    if (!algorithmSelectorsValid) {
                        const auto count = [](QObject *object) {
                            return object == nullptr
                                    ? -1
                                    : object->property("count").toInt();
                        };
                        const auto current = [](QObject *object) {
                            return object == nullptr
                                    ? QStringLiteral("<missing>")
                                    : object->property("currentValue")
                                              .toString();
                        };
                        std::cerr
                                << "algorithm structure failed: search="
                                << count(searchAlgorithmCombo) << "/"
                                << current(searchAlgorithmCombo).toStdString()
                                << ", modifierComposition="
                                << (modifierComposition != nullptr)
                                << "/"
                                << (modifierComposition == nullptr
                                            ? -1
                                            : modifierComposition
                                                      ->property("passCount")
                                                      .toInt())
                                << "/"
                                << (modifierComposition == nullptr
                                            ? -1
                                            : modifierComposition
                                                      ->property(
                                                              "passModelCount")
                                                      .toInt())
                                << "/"
                                << (modifierComposition == nullptr
                                            ? -1
                                            : modifierComposition
                                                      ->property(
                                                              "renderedPassCount")
                                                      .toInt())
                                << ", controllerPasses="
                                << controller.modifierPasses().size()
                                << ", firstPass="
                                << modifierComposition
                                           ->property("firstPassOptionCount")
                                           .toInt() << "/"
                                << modifierComposition
                                           ->property("firstPassSelectedId")
                                           .toString().toStdString()
                                << "/"
                                << modifierComposition
                                           ->property("firstPassSettingsLoaded")
                                           .toBool()
                                << ", passSelector=" << count(modifierPassSelector)
                                << ", addButton="
                                << (addModifierButton != nullptr)
                                << ", evaluation="
                                << count(evaluationTargetCombo) << "/"
                                << current(evaluationTargetCombo).toStdString()
                                << ", basicSettings="
                                << (basicBruteForceSettings != nullptr)
                                << ", velocitySettings="
                                << (velocitySettings != nullptr) << '\n';
                    }
                    editorStructure = timeline != nullptr &&
                            timeline->viewer() == &viewer &&
                            timeline->isEnabled() &&
                            timelinePanel != nullptr && viewport != nullptr &&
                            timelinePanel->mapToScene(QPointF()).x() < root->property("width").toReal() / 2 &&
                            viewport->mapToScene(QPointF()) == QPointF() &&
                            std::abs(viewport->width() - root->property("width").toReal()) < 0.5 &&
                            runSelectorValid &&
                            widthFieldShowsLeadingDigits &&
                            newPassesFollowPrevious &&
                            globalSettingsPlacement &&
                            baseInputScriptUiValid &&
                            bestInputsUiValid &&
                            searchControlsValid && searchMetricsUiValid &&
                            removedSectionDescriptions &&
                            automaticPacksUi && backendSelectorValid &&
                            algorithmSelectorsValid &&
                            autoPromoteBestValid &&
                            collectAttemptsValid &&
                            treeSearchSettingsValid &&
                            escalationSettingsValid &&
                            everyOwnedPanelLoaded && checkpointSettingsValid && stuntPointsFieldValid &&
                            targetLayoutUpdatesImmediately &&
                            configurationSectionsValid &&
                            comboSlotsStyled && settingComboTextValid &&
                            modifierPassLayoutValid && debuggerUiValid &&
                            wheelScrollingValid &&
                            dropdownStateUpdates &&
                            perturbationSliderEditorsValid &&
                            insertionSlidersValid &&
                            poseSliderValid && velocitySliderValid &&
                            modifierFocusStable && unboundedFieldsScrubbable &&
                            playPause != nullptr && jumpStart != nullptr &&
                            jumpEnd != nullptr &&
                            playPause->property("enabled").toBool() &&
                            std::abs(playPause->property("width").toReal() -
                                     42.0) < 0.1 &&
                            std::abs(playPause->property("height").toReal() -
                                     42.0) < 0.1 &&
                            std::abs(jumpStart->property("width").toReal() -
                                     42.0) < 0.1 &&
                            std::abs(jumpStart->property("height").toReal() -
                                     42.0) < 0.1 &&
                            std::abs(jumpEnd->property("width").toReal() -
                                     42.0) < 0.1 &&
                            std::abs(jumpEnd->property("height").toReal() -
                                     42.0) < 0.1 &&
                            IsCenteredIcon(playIcon, 18.0) &&
                            IsCenteredIcon(pauseIcon, 18.0) &&
                            IsCenteredIcon(jumpStartIcon, 18.0) &&
                            IsCenteredIcon(jumpEndIcon, 18.0) &&
                            HasRightFacingPlaySilhouette(playIcon) &&
                            HasJumpToEndSilhouette(jumpEndIcon) &&
                            playIcon->isVisible() && !pauseIcon->isVisible() &&
                            ContainsStandardSlider(root) &&
                            !ContainsText(
                                    root,
                                    QStringLiteral("INPUT TIMELINE")) &&
                            keyboardStepping && manualDrivingUi &&
                            compactViewerHeader;
                    if (!editorStructure) {
                        std::cerr
                                << "editor checks: runSelector=" << runSelectorValid
                                << ", baseInputScript="
                                << baseInputScriptUiValid
                                << ", globalSettings="
                                << globalSettingsPlacement
                                << " (packs="
                                << (packsDirectorySection != nullptr
                                            ? packsDirectorySection->y()
                                            : -1.0)
                                << "+"
                                << (packsDirectorySection != nullptr
                                            ? packsDirectorySection->height()
                                            : -1.0)
                                << ", replay="
                                << (replaySection != nullptr
                                            ? replaySection->y() : -1.0)
                                << "+"
                                << (replaySection != nullptr
                                            ? replaySection->height() : -1.0)
                                << ", script="
                                << (baseInputScriptSection != nullptr
                                            ? baseInputScriptSection->y()
                                            : -1.0)
                                << "+"
                                << (baseInputScriptSection != nullptr
                                            ? baseInputScriptSection->height()
                                            : -1.0)
                                << ", appearance="
                                << (appearanceControls != nullptr
                                            ? appearanceControls->y() : -1.0)
                                << "+"
                                << (appearanceControls != nullptr
                                            ? appearanceControls->height()
                                            : -1.0)
                                << ")"
                                << ", bestInputs=" << bestInputsUiValid
                                << ", searchControls=" << searchControlsValid
                                << ", autoPacks=" << automaticPacksUi
                                << ", backend=" << backendSelectorValid
                                << ", selectors=" << algorithmSelectorsValid
                                << ", panels=" << everyOwnedPanelLoaded
                                << ", checkpointSettings=" << checkpointSettingsValid
                                << ", stuntField=" << stuntPointsFieldValid
                                << ", sections=" << configurationSectionsValid
                                << ", comboStyle=" << comboSlotsStyled
                                << ", comboText=" << settingComboTextValid
                                << ", passLayout=" << modifierPassLayoutValid
                                << ", debugger=" << debuggerUiValid
                                << "/" << codeExpansionValid
                                << ", wheel=" << wheelScrollingValid
                                << "/" << globalComboWheelValid
                                << "/" << globalSliderWheelValid
                                << "/" << baseInputWheelValid
                                << "/" << bestInputsWheelValid
                                << "/" << sourceTreeWheelValid
                                << "/" << codeViewerWheelValid
                                << ", dropdown=" << dropdownStateUpdates
                                << ", insertion=" << insertionSlidersValid
                                << ", perturbationFields="
                                << perturbationSliderEditorsValid
                                << ", pose=" << poseSliderValid
                                << ", velocity=" << velocitySliderValid
                                << ", focus=" << modifierFocusStable
                                << ", scrub=" << unboundedFieldsScrubbable
                                << ", keyboard=" << keyboardStepping
                                << ", manual=" << manualDrivingUi
                                << "/" << takeoverControlValid
                                << "/" << freeCameraUiValid
                                << ", targetLayout=" << targetLayoutUpdatesImmediately
                                << "/" << expandedEvaluationHeight
                                << "/" << compactEvaluationHeight
                                << "/" << expandedSelectorHeight
                                << "/" << compactSelectorHeight
                                << ", widthDigits=" << widthFieldShowsLeadingDigits
                                << ", newPasses=" << newPassesFollowPrevious
                                << ", metrics=" << searchMetricsUiValid
                                << ", descriptions=" << removedSectionDescriptions
                                << ", promote=" << autoPromoteBestValid
                                << ", tree=" << treeSearchSettingsValid
                                << ", escalation=" << escalationSettingsValid
                                << ", timeline=" << timeline->isEnabled()
                                << "/" << (timeline->viewer() == &viewer)
                                << "/" << (viewport->mapToScene(QPointF()) == QPointF())
                                << ", transport=" << playPause->property("enabled").toBool()
                                << "/" << playIcon->isVisible()
                                << "/" << pauseIcon->isVisible()
                                << "/" << IsCenteredIcon(playIcon, 18.0)
                                << "/" << IsCenteredIcon(pauseIcon, 18.0)
                                << "/" << IsCenteredIcon(jumpStartIcon, 18.0)
                                << "/" << IsCenteredIcon(jumpEndIcon, 18.0)
                                << "/" << HasRightFacingPlaySilhouette(playIcon)
                                << "/" << HasJumpToEndSilhouette(jumpEndIcon)
                                << ", sliders=" << ContainsStandardSlider(root)
                                << ", compactHeader="
                                << compactViewerHeader
                                << " (dock="
                                << (playbackDock != nullptr
                                            ? playbackDock->width()
                                            : -1.0)
                                << ", keyboard=" << keyboardStepping
                                << ", takeover=" << takeoverControlValid
                                << ", status="
                                << (manualDriveStatus != nullptr)
                                << "/"
                                << (manualDriveStatus != nullptr
                                            ? manualDriveStatus->isVisible()
                                            : true)
                                << ", focus="
                                << (manualInputFocus != nullptr)
                                << ", map="
                                << raceAction(Qt::Key_Left).toStdString()
                                << "/" << raceAction(Qt::Key_Delete).toStdString()
                                << "/" << raceAction(Qt::Key_Backspace).toStdString()
                                << ")"
                                << '\n';
                    }
                    if (filled == nullptr || wire == nullptr) {
                        std::cerr << "track models were not created\n";
                        completed = true;
                        application.quit();
                        return;
                    }
                    QQuickWindow *const quickWindow =
                            qobject_cast<QQuickWindow *>(root);
                    if (quickWindow == nullptr) {
                        std::cerr << "Main.qml root is not a window\n";
                        completed = true;
                        application.quit();
                        return;
                    }

                    const QString shortInputScript = QStringLiteral(
                            "0.00 press up\n"
                            "0.11 rel up");
                    const QString previousInputScript =
                            controller.baseInputScript();
                    const bool editorFocusedForSave =
                            baseInputScriptTextArea != nullptr &&
                            QMetaObject::invokeMethod(
                                    baseInputScriptTextArea,
                                    "forceActiveFocus");
                    baseInputScriptTextArea->setProperty(
                            "text", shortInputScript);
                    QCoreApplication::processEvents();
                    const bool editWaitedForCommit =
                            controller.baseInputScript() ==
                                    previousInputScript;
                    const bool ctrlSaveCommitted =
                            editorFocusedForSave &&
                            saveBaseInputScriptShortcut != nullptr &&
                            saveBaseInputScriptShortcut
                                    ->property("enabled")
                                    .toBool() &&
                            QMetaObject::invokeMethod(
                                    saveBaseInputScriptShortcut,
                                    "activated");
                    const bool ctrlSavePreviewReady = WaitUntil([&]() {
                        return viewer.runCount() == 1 &&
                                viewer.inputSample(5).accelerate > 0.99f &&
                                viewer.inputSample(20).accelerate < 0.01f;
                    });
                    const bool ctrlSaveUpdatedPreview =
                            editWaitedForCommit &&
                            ctrlSaveCommitted &&
                            ctrlSavePreviewReady &&
                            controller.baseInputScript() == shortInputScript &&
                            viewer.previewInputScript() == shortInputScript &&
                            viewer.trajectoryCount() == 1;
                    const QVariantList initialPreviewPaths =
                            viewer.trajectoryPaths();
                    QObject *const previewGeometry =
                            initialPreviewPaths.size() == 1
                            ? initialPreviewPaths.front()
                                      .toMap()
                                      .value(QStringLiteral("geometry"))
                                      .value<QObject *>()
                            : nullptr;
                    viewer.jumpToEnd();
                    const QVector3D shortAccelerationPosition =
                            viewer.carPosition();
                    const QString longerInputScript = QStringLiteral(
                            "0.00 press up\n"
                            "0.21 rel up");
                    baseInputScriptTextArea->setProperty(
                            "text", longerInputScript);
                    QCoreApplication::processEvents();
                    const bool secondEditWaitedForCommit =
                            controller.baseInputScript() == shortInputScript;
                    QMetaObject::invokeMethod(
                            manualInputFocus, "forceActiveFocus");
                    const bool focusLossPreviewReady = WaitUntil([&]() {
                        return viewer.runCount() == 1 &&
                                viewer.inputSample(15).accelerate > 0.99f &&
                                viewer.inputSample(30).accelerate < 0.01f;
                    });
                    viewer.jumpToEnd();
                    const QVector3D valueEditedPosition =
                            viewer.carPosition();
                    const bool valueEditUpdatedPreview =
                            ctrlSaveUpdatedPreview &&
                            secondEditWaitedForCommit &&
                            focusLossPreviewReady &&
                            controller.baseInputScript() ==
                                    longerInputScript &&
                            viewer.previewInputScript() == longerInputScript &&
                            viewer.trajectoryCount() == 1 &&
                            viewer.runCount() == 1 &&
                            viewer.currentInputScript().contains(
                                    QStringLiteral("0.21 rel up")) &&
                            (valueEditedPosition -
                             shortAccelerationPosition)
                                            .lengthSquared() >
                                    0.000001f;
                    controller.setBaseInputScript(
                            QStringLiteral(
                                    "0.00 press up\n"
                                    "0.00 press left\n"
                                    "0.20 rel left\n"
                                    "0.20 rel up"));
                    const bool eventPreviewReady = WaitUntil([&]() {
                        return viewer.runCount() == 1 &&
                                viewer.inputSample(1).steering < -0.99f;
                    });
                    viewer.jumpToEnd();
                    const bool eventEditUpdatedPreview =
                            eventPreviewReady &&
                            viewer.trajectoryCount() == 1 &&
                            viewer.runCount() == 1 &&
                            viewer.trajectoryPaths()
                                            .front()
                                            .toMap()
                                            .value(QStringLiteral("geometry"))
                                            .value<QObject *>() ==
                                    previewGeometry &&
                            viewer.previewInputScript().contains(
                                    QStringLiteral("press left")) &&
                            viewer.inputSample(1).steering < -0.99f;
                    controller.setBaseInputScript(
                            QStringLiteral("not a command"));
                    const bool invalidPreviewReady = WaitUntil([&]() {
                        return viewer.trajectoryCount() == 0 &&
                                viewer.runCount() == 0;
                    });
                    QCoreApplication::sendPostedEvents(
                            nullptr, QEvent::DeferredDelete);
                    const bool invalidEditRemovedStalePreview =
                            invalidPreviewReady &&
                            viewer.trajectoryCount() == 0 &&
                            viewer.runCount() == 0 &&
                            root->findChildren<QObject *>(
                                        QStringLiteral(
                                                "trajectoryPathModel"))
                                    .isEmpty();
                    const bool carFocusUnavailableWithoutRun =
                            focusCarButton != nullptr &&
                            !focusCarButton->property("enabled").toBool();
                    controller.setBaseInputScript(
                            QStringLiteral(
                                    "0.00 press up\n"
                                    "0.00 press left\n"
                                    "0.20 rel left\n"
                                    "0.20 rel up"));
                    const bool finalPreviewReady = WaitUntil([&]() {
                        return viewer.runCount() == 1 &&
                                viewer.inputSample(1).steering < -0.99f;
                    });
                    QCoreApplication::sendPostedEvents(
                            nullptr, QEvent::DeferredDelete);
                    const QList<QObject *> trajectoryModels =
                            root->findChildren<QObject *>(
                                    QStringLiteral("trajectoryPathModel"));
                    const QList<QObject *> throughBlocksPathModels =
                            root->findChildren<QObject *>(
                                    QStringLiteral(
                                            "throughBlocksPathModel"));
                    QObject *const throughBlocksOverlay =
                            root->findChild<QObject *>(
                                    QStringLiteral(
                                            "throughBlocksOverlay"));
                    QObject *const rasterCuboidEditorScene =
                            root->findChild<QObject *>(QStringLiteral(
                                    "rasterCuboidEditorScene"));
                    QObject *const overlayCuboidEditorScene =
                            root->findChild<QObject *>(QStringLiteral(
                                    "throughCuboidEditorScene"));
                    QObject *const rasterCuboidRoot =
                            rasterCuboidEditorScene != nullptr
                                    ? rasterCuboidEditorScene->findChild<QObject *>(
                                              QStringLiteral("cuboidTargetRoot"))
                                    : nullptr;
                    QObject *const overlayCuboidRoot =
                            overlayCuboidEditorScene != nullptr
                                    ? overlayCuboidEditorScene->findChild<QObject *>(
                                              QStringLiteral("cuboidTargetRoot"))
                                    : nullptr;
                    const QString cuboidVisualId =
                            QStringLiteral("target:cuboid:") +
                            (rasterCuboidRoot != nullptr
                                     ? rasterCuboidRoot->property("targetId")
                                               .toString()
                                     : QString{});
                    bool targetDrawThroughToggleValid =
                            rasterCuboidEditorScene != nullptr &&
                            overlayCuboidEditorScene != nullptr &&
                            rasterCuboidRoot != nullptr &&
                            overlayCuboidRoot != nullptr &&
                            rasterCuboidRoot
                                    ->property("visible").toBool() &&
                            !overlayCuboidRoot
                                     ->property("visible").toBool();
                    viewer.setVisualStyle(cuboidVisualId,
                                          QStringLiteral("throughBlocks"), true);
                    QCoreApplication::processEvents();
                    targetDrawThroughToggleValid &=
                            !rasterCuboidRoot
                                     ->property("visible").toBool() &&
                            overlayCuboidRoot
                                    ->property("visible").toBool() &&
                            throughBlocksOverlay
                                    ->property("visible").toBool() &&
                            viewer.visualStyle(cuboidVisualId)
                                    .value(QStringLiteral("throughBlocks"))
                                    .toBool();
                    viewer.setVisualStyle(cuboidVisualId,
                                          QStringLiteral("throughBlocks"), false);
                    QCoreApplication::processEvents();
                    targetDrawThroughToggleValid &=
                            rasterCuboidRoot
                                    ->property("visible").toBool() &&
                            !overlayCuboidRoot
                                     ->property("visible").toBool();
                    const QVariantList finalPreviewPaths =
                            viewer.trajectoryPaths();
                    const bool trajectoryPreviewUiValid =
                            valueEditUpdatedPreview &&
                            eventEditUpdatedPreview &&
                            invalidEditRemovedStalePreview &&
                            carFocusUnavailableWithoutRun &&
                            finalPreviewReady &&
                            root->findChild<QObject *>(
                                    QStringLiteral(
                                            "saveInputTrajectoryButton")) ==
                                    nullptr &&
                            root->findChild<QObject *>(
                                    QStringLiteral(
                                            "saveInputTrajectoryShortcut")) ==
                                    nullptr &&
                            !ContainsText(
                                    root,
                                    QStringLiteral("Save trajectory")) &&
                            viewer.previewInputScript() ==
                                    controller.baseInputScript() &&
                            viewer.trajectoryCount() == 1 &&
                            viewer.runCount() == 1 &&
                            viewer.selectedRunId() ==
                                    QStringLiteral("preview") &&
                            finalPreviewPaths.size() == 1 &&
                            finalPreviewPaths.front()
                                            .toMap()
                                            .value(QStringLiteral("kind"))
                                            .toString() ==
                                    QStringLiteral("preview") &&
                            finalPreviewPaths.front()
                                            .toMap()
                                            .value(QStringLiteral("name"))
                                            .toString() ==
                                    QStringLiteral("Inputs") &&
                            clearPreviewTrajectoriesButton == nullptr &&
                            trajectoryModels.size() == 1 &&
                            throughBlocksPathModels.size() == 1 &&
                            throughBlocksOverlay != nullptr &&
                            targetDrawThroughToggleValid &&
                            !throughBlocksOverlay
                                     ->property("visible").toBool() &&
                            trajectoryModels.front()
                                    ->property("geometry")
                                    .value<QObject *>() != nullptr &&
                            trajectoryModels.front()
                                    ->property("visible").toBool() &&
                            trajectoryModels.front()
                                            ->property("geometry")
                                            .value<QObject *>() ==
                                    previewGeometry;
                    if (!trajectoryPreviewUiValid) {
                        std::cerr
                                << "automatic preview UI checks failed: value="
                                << valueEditUpdatedPreview
                                << ", event=" << eventEditUpdatedPreview
                                << ", invalid="
                                << invalidEditRemovedStalePreview
                                << ", ready=" << ctrlSavePreviewReady
                                << "/" << focusLossPreviewReady
                                << "/" << eventPreviewReady
                                << "/" << invalidPreviewReady
                                << "/" << finalPreviewReady
                                << ", commit=" << ctrlSaveCommitted
                                << "/" << secondEditWaitedForCommit
                                << ", base='"
                                << controller.baseInputScript().toStdString()
                                << "', current='"
                                << viewer.currentInputScript().toStdString()
                                << "'"
                                << ", paths=" << finalPreviewPaths.size()
                                << ", runs=" << viewer.runCount()
                                << ", selected="
                                << viewer.selectedRunId().toStdString()
                                << ", raster=" << trajectoryModels.size()
                                << ", ray="
                                << throughBlocksPathModels.size()
                                << ", geometry="
                                << (trajectoryModels.size() == 1 &&
                                    trajectoryModels.front()
                                                    ->property("geometry")
                                                    .value<QObject *>() ==
                                            previewGeometry)
                                << ", scriptSync="
                                << (viewer.previewInputScript() ==
                                    controller.baseInputScript())
                                << '\n';
                    }

                    QObject *const projectionOverlay = root->findChild<QObject *>(
                            QStringLiteral("evaluationRaceOverlay"));
                    auto *const projectionContext = projectionOverlay == nullptr
                            ? nullptr : QQmlEngine::contextForObject(projectionOverlay);
                    if (projectionContext == nullptr) {
                        std::cerr << "Missing evaluationRaceOverlay or its QML context for the projection check\n";
                        application.exit(1);
                        return;
                    }
                    QQmlExpression projectionCheck(
                            projectionContext,
                            projectionOverlay, QStringLiteral(R"JS((function() {
                        // the C++ hit test (the overlay's hover) against View3D's own projection
                        const camera = projector.camera
                        const source = viewer.selectedRunSamples(-1e15, 1e15)
                        const args = [camera.scenePosition, camera.sceneRotation,
                                      camera.fieldOfView, projector.width,
                                      projector.height, camera.clipNear]
                        let valid = source.length > 0
                        let shown = 0
                        let problem = ""
                        let started = Date.now()
                        for (let i = 0; valid && i < source.length; ++i) {
                            const p = projector.mapFrom3DScene(source[i].position)
                            if (p.z <= 0)
                                continue
                            ++shown
                            const nearest = viewer.nearestProjectedSelectedRunSample(
                                ...args, Qt.point(p.x, p.y), -Infinity, Infinity)
                            valid = nearest.time >= 0 && nearest.distance < 0.1 + Math.hypot(p.x, p.y) * 0.00001
                            if (!valid)
                                problem = "frame " + i + " at " + p.x + "," + p.y + ": nearest " + nearest.time
                                          + " ms, " + nearest.distance + " px"
                        }
                        const nearestMs = Date.now() - started
                        started = Date.now()
                        let points = 0
                        for (let i = 0; i < 5; ++i)
                            for (const path of viewer.projectedSelectedRunPaths(...args, -1e15, 1e15))
                                points += path.length
                        valid = valid && (shown > 0) === (points > 0) && points <= 5 * source.length
                        return {valid: valid, problem: problem + " " + shown + " in front of the camera", samples: source.length,
                                legacyMs: nearestMs, batchMs: Date.now() - started}
                    })())JS"));
                    const QVariantMap projectionResult =
                            projectionCheck.evaluate().toMap();
                    std::cout << "Overlay projection: "
                              << projectionResult.value("samples").toInt()
                              << " samples, each found by its point in "
                              << projectionResult.value("legacyMs").toInt()
                              << " ms, paths 5 times in "
                              << projectionResult.value("batchMs").toInt() << " ms ("
                              << projectionResult.value("problem").toString().trimmed().toStdString() << ")\n";
                    if (projectionCheck.hasError() ||
                        !projectionResult.value("valid").toBool()) {
                        std::cerr << "The run's projection differs from View3D's: "
                                  << projectionResult.value("problem").toString().toStdString() << ' '
                                  << projectionCheck.error().toString().toStdString()
                                  << '\n';
                        application.exit(1);
                        return;
                    }
                    QObject *const orbitOverlay = root->findChild<QObject *>(
                            QStringLiteral("evaluationRaceOverlay"));
                    if (orbitOverlay == nullptr) {
                        std::cerr << "Missing evaluationRaceOverlay for the orbit check\n";
                        application.exit(1);
                        return;
                    }
                    SettleQuickLayout();
                    const QJSValue oldProjection = orbitOverlay->property(
                            "projectionFrame").value<QJSValue>();
                    const double oldYaw = viewport->property("orbitYaw").toDouble();
                    QElapsedTimer orbitTimer;
                    orbitTimer.start();
                    for (int move = 0; move < 1000; ++move)
                        viewport->setProperty("orbitYaw", oldYaw + move * 0.1);
                    const bool projectionCoalesced =
                            orbitOverlay->property("projectionDirty").toBool() &&
                            oldProjection.strictlyEquals(orbitOverlay->property(
                                    "projectionFrame").value<QJSValue>());
                    std::cout << "1000 orbit updates: " << orbitTimer.elapsed()
                              << " ms; projection coalesced=" << projectionCoalesced << '\n';
                    viewport->setProperty("orbitYaw", oldYaw);
                    if (!projectionCoalesced || !WaitUntil([&]() {
                            return !orbitOverlay->property("projectionDirty").toBool();
                        }, 5000)) {
                        std::cerr << "Orbit events rebuilt overlays before the next frame\n";
                        application.exit(1);
                        return;
                    }
                    const QString editableHorizon = controller.simulationHorizonMs();
                    const QVector3D editableCenter = controller.cuboidTargets()
                            ->selectedTarget().value("center").value<QVector3D>();
                    controller.setSimulationHorizonMs(QStringLiteral("10"));
                    const bool invalidRangeDrawable = viewer.loaded() && viewer.runCount() > 0 &&
                            viewer.simulationHorizonMs() > 10 &&
                            viewer.timeRangeGeometry(QStringLiteral("invalid-horizon-test"),
                                    viewer.selectedRunId(), 0, 500, false) != nullptr;
                    const bool invalidTargetMovable = controller.cuboidTargets()
                            ->translateSelected(1.0, 0.0, 0.0);
                    QCoreApplication::processEvents();
                    bool invalidTargetDrawn = false;
                    for (QObject *target : root->findChildren<QObject *>("cuboidTargetRoot")) {
                        if (target->property("targetSelected").toBool() &&
                            target->property("visible").toBool() &&
                            (target->property("position").value<QVector3D>() - editableCenter -
                             QVector3D(1, 0, 0)).length() < 0.001f)
                            invalidTargetDrawn = true;
                    }
                    controller.cuboidTargets()->moveSelectedTo(
                            editableCenter.x(), editableCenter.y(), editableCenter.z());
                    const QVariantMap zeroWindowSettings = controller.modifierPasses()
                            .front().toMap().value("settings").toMap();
                    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"),
                            zeroWindowSettings.value("minTimeMs").toString());
                    QQmlExpression zeroWindowHandles(
                            QQmlEngine::contextForObject(orbitOverlay), orbitOverlay,
                            QStringLiteral("windowHandles.filter(h => h.kind === 'modifier' && h.index === 0).length"));
                    const bool zeroWindowEditable = zeroWindowHandles.evaluate().toInt() == 2;
                    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"),
                            zeroWindowSettings.value("maxTimeMs").toString());
                    controller.setSimulationHorizonMs(editableHorizon);
                    if (!invalidRangeDrawable || !invalidTargetMovable || !invalidTargetDrawn ||
                        !zeroWindowEditable) {
                        std::cerr << "Invalid horizon blocked target drawing/editing: "
                                  << invalidRangeDrawable << invalidTargetMovable
                                  << invalidTargetDrawn << zeroWindowEditable << '\n';
                        application.exit(1);
                        return;
                    }
                    const QVector3D baselinePosition = viewer.carPosition();
                    std::vector<forevertas::SearchTimelineFrame> bestFrames;
                    bestFrames.reserve(3u);
                    for (std::int64_t timeMs : {0, 10, 20}) {
                        forevertas::SearchTimelineFrame frame;
                        frame.timeMs = timeMs;
                        frame.positionX = baselinePosition.x() +
                                5.0f + static_cast<float>(timeMs) / 10.0f;
                        frame.positionY = baselinePosition.y();
                        frame.positionZ = baselinePosition.z();
                        frame.rotationW = 1.0f;
                        frame.accelerate = timeMs >= 10 ? 1.0f : 0.0f;
                        frame.steering = static_cast<float>(timeMs) / 20.0f;
                        frame.checkpointsCollected =
                                timeMs >= 20 ? 12u : timeMs >= 10 ? 1u : 0u;
                        frame.checkpointsTotal = 12u;
                        frame.totalLaps = 1u;
                        frame.raceCompleted = timeMs >= 20;
                        if (frame.raceCompleted) {
                            frame.finishTimeMs = 20u;
                        }
                        bestFrames.push_back(frame);
                    }
                    const std::vector<forevertas::SandboxInputEvent>
                            bestInputs{
                                    SwitchInput(
                                            0,
                                            forevertas::SandboxInputAction::
                                                    RaceRunning,
                                            true),
                                    SwitchInput(
                                            0,
                                            forevertas::SandboxInputAction::
                                                    Accelerate,
                                            true),
                                    SwitchInput(
                                            20,
                                            forevertas::SandboxInputAction::
                                                    Brake,
                                            true)};
                    viewer.addSearchRun(QString::fromLocal8Bit(argv[1]),
                                        QString::fromLocal8Bit(argv[2]),
                                        bestFrames,
                                        bestInputs);
                    std::vector<forevertas::SearchTimelineFrame>
                            firstImprovement = bestFrames;
                    std::vector<forevertas::SearchTimelineFrame>
                            secondImprovement = bestFrames;
                    for (forevertas::SearchTimelineFrame &frame :
                         firstImprovement) {
                        frame.positionZ += 2.0f;
                    }
                    for (forevertas::SearchTimelineFrame &frame :
                         secondImprovement) {
                        frame.positionZ += 4.0f;
                    }
                    // Each restart keeps only its latest improvement, drawn
                    // as a batched trajectory plus one instanced car.
                    const auto addImprovement =
                            [&](const std::vector<forevertas::SearchTimelineFrame> &frames,
                                std::uint64_t search, std::uint64_t number, std::uint64_t restart) {
                                viewer.addSearchImprovement(
                                        QString::fromLocal8Bit(argv[1]),
                                        QString::fromLocal8Bit(argv[2]), frames,
                                        QStringLiteral("optimized-cpu"), search, number, restart);
                            };
                    const auto pathValue = [](const QVariantList &paths, int index, const char *key) {
                        return index < paths.size()
                                ? paths.at(index).toMap().value(QString::fromLatin1(key)) : QVariant{};
                    };
                    // A change in the live result number or vertices must not
                    // destroy the unchanged 3D models/materials on either layer.
                    const auto pathModels = [&] {
                        QList<QPointer<QObject>> models;
                        for (const auto *name : {"trajectoryPathModel","throughBlocksPathModel"})
                            for (QObject *model : root->findChildren<QObject *>(QString::fromLatin1(name)))
                                models.append(model);
                        return models;
                    };
                    addImprovement(firstImprovement, 9u, 1u, 0u);
                    QCoreApplication::processEvents();
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    const auto originalPathModels = pathModels();
                    addImprovement(secondImprovement, 9u, 2u, 0u);
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    const QVariantList improvementPaths =
                            viewer.trajectoryPaths();
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    const auto updatedPathModels = pathModels();
                    const bool sameRenderSlots = originalPathModels.size() == 6 &&
                            updatedPathModels.size() == originalPathModels.size() &&
                            std::all_of(originalPathModels.cbegin(), originalPathModels.cend(),
                                        [&](const auto &model) { return model && updatedPathModels.contains(model); });
                    if (!sameRenderSlots) std::cerr << "live trajectory update replaced its unchanged render slots\n";
                    const bool singleRestartValid =
                            sameRenderSlots && improvementPaths.size() == 3 &&
                            pathValue(improvementPaths, 2, "name").toString() ==
                                    QStringLiteral("Improvement 2 (restart 0)") &&
                            pathValue(improvementPaths, 2, "opacity").toDouble() > 0.95 &&
                            pathValue(improvementPaths, 2, "vertexColors").toBool() &&
                            viewer.improvementCarCount() == 1;
                    const bool bestToggleInitiallyVisible =
                            trajectoryVisibilityToggle == nullptr &&
                            viewer.hasTrajectoryForRun(
                                    QStringLiteral("best")) &&
                            viewer.trajectoryVisibleForRun(
                                    QStringLiteral("best"));
                    viewer.setTrajectoryVisibleForRun(
                            QStringLiteral("best"), false);
                    QCoreApplication::processEvents();
                    QObject *const bestTrajectoryGeometry =
                            pathValue(improvementPaths, 1, "geometry")
                                    .value<QObject *>();
                    const auto hiddenBestModel =
                            [bestTrajectoryGeometry](
                                    const QList<QObject *> &models) {
                                return std::any_of(
                                        models.begin(),
                                        models.end(),
                                        [bestTrajectoryGeometry](
                                                const QObject *model) {
                                            return model->property("geometry")
                                                                   .value<
                                                                           QObject *>() ==
                                                    bestTrajectoryGeometry &&
                                                    !model->property("visible")
                                                             .toBool();
                                        });
                            };
                    const bool bestRasterModelHidden = hiddenBestModel(
                            root->findChildren<QObject *>(QStringLiteral(
                                    "trajectoryPathModel")));
                    const bool bestRayModelHidden = hiddenBestModel(
                            root->findChildren<QObject *>(QStringLiteral(
                                    "throughBlocksPathModel")));
                    const bool bestToggleHidesOnlyBest =
                            !viewer.trajectoryVisibleForRun(
                                    QStringLiteral("best")) &&
                            bestRasterModelHidden &&
                            bestRayModelHidden &&
                            viewer.trajectoryVisibleForRun(
                                    QStringLiteral("preview"));
                    viewer.setTrajectoryVisibleForRun(
                            QStringLiteral("best"), true);
                    QCoreApplication::processEvents();
                    addImprovement(firstImprovement, 9u, 3u, 1u);
                    QCoreApplication::processEvents();
                    const QVariantList restartPaths = viewer.trajectoryPaths();
                    const quint64 restartBytes = viewer.retainedImprovementBytes();
                    const bool restartsValid =
                            restartPaths.size() == 4 &&
                            pathValue(restartPaths, 2, "name").toString() ==
                                    QStringLiteral("Earlier restarts (1)") &&
                            pathValue(restartPaths, 2, "opacity").toDouble() < 0.4 &&
                            pathValue(restartPaths, 3, "name").toString() ==
                                    QStringLiteral("Improvement 3 (restart 1)") &&
                            viewer.improvementCarCount() == 2;
                    addImprovement(firstImprovement, 9u, 1u, 0u);
                    QCoreApplication::processEvents();
                    const bool staleImprovementIgnored =
                            viewer.trajectoryPaths() == restartPaths &&
                            viewer.retainedImprovementBytes() == restartBytes &&
                            viewer.improvementCarCount() == 2;
                    // Cars follow playback: restart 0 (z + 4) and restart 1
                    // (z + 2), both moving 1 m per tick along x.
                    int carInstances = 0;
                    viewer.improvementCars()->instanceBuffer(&carInstances);
                    const int ellipsoidCount = viewer.carEllipsoids().size();
                    const QVector3D ellipsoidOffset = ellipsoidCount > 0
                            ? viewer.carEllipsoids().front().toMap()
                                      .value(QStringLiteral("position")).value<QVector3D>()
                            : QVector3D{};
                    const auto carAt = [&](int car) {
                        return viewer.improvementCars()->instancePosition(car * ellipsoidCount);
                    };
                    const auto near = [](const QVector3D &left, const QVector3D &right) {
                        return (left - right).length() < 0.001f;
                    };
                    viewer.setTimeMs(0);
                    const bool carsAtStart =
                            near(carAt(0), baselinePosition + QVector3D(5, 0, 4) + ellipsoidOffset) &&
                            near(carAt(1), baselinePosition + QVector3D(5, 0, 2) + ellipsoidOffset);
                    viewer.setTimeMs(20);
                    const bool carsFollowPlayback =
                            ellipsoidCount > 0 && carInstances == 2 * ellipsoidCount && carsAtStart &&
                            near(carAt(0), baselinePosition + QVector3D(7, 0, 4) + ellipsoidOffset) &&
                            viewer.improvementCars()->instanceColor(0).alphaF() < 0.5 &&
                            viewer.improvementCars()->instanceColor(ellipsoidCount).alphaF() > 0.99;
                    // See-through cars must survive pose updates instead of
                    // being rebuilt (and briefly dropped) on every tick.
                    const QList<QObject *> throughCarsBefore =
                            root->findChildren<QObject *>(QStringLiteral("throughRunCarRoot"));
                    viewer.setTimeMs(0);
                    QCoreApplication::processEvents();
                    const QList<QObject *> throughCarsAfter =
                            root->findChildren<QObject *>(QStringLiteral("throughRunCarRoot"));
                    const bool throughCarsStable = !throughCarsBefore.isEmpty() &&
                            throughCarsBefore == throughCarsAfter &&
                            throughCarsAfter.size() >= viewer.runCount();
                    const QList<QObject *> carModels = root->findChildren<QObject *>(
                            QStringLiteral("improvementCarsFilledModel"));
                    const bool instancedCarsBound =
                            carModels.size() == 2 &&
                            std::all_of(carModels.begin(), carModels.end(), [&](const QObject *model) {
                                return model->property("instancing").value<QObject *>() ==
                                        viewer.improvementCars();
                            }) &&
                            root->findChild<QObject *>(QStringLiteral("improvementCarsRoot")) != nullptr &&
                            root->findChild<QObject *>(QStringLiteral("improvementCarsRoot"))
                                    ->property("visible").toBool() &&
                            std::any_of(carModels.begin(), carModels.end(), [](const QObject *model) {
                                return model->property("visible").toBool();
                            });
                    if (!(singleRestartValid && restartsValid && staleImprovementIgnored &&
                          carsFollowPlayback && instancedCarsBound && throughCarsStable))
                        std::cerr << "improvement previews: single=" << singleRestartValid
                                  << " restarts=" << restartsValid << " stale=" << staleImprovementIgnored
                                  << " cars=" << carsFollowPlayback << " bound=" << instancedCarsBound
                                  << " throughCars=" << throughCarsStable << '\n';
                    const bool improvementTrajectoryUiValid =
                            bestToggleInitiallyVisible &&
                            bestToggleHidesOnlyBest &&
                            trajectoryVisibilityToggle == nullptr &&
                            singleRestartValid && restartsValid &&
                            staleImprovementIgnored && carsFollowPlayback &&
                            instancedCarsBound && throughCarsStable &&
                            pathValue(improvementPaths, 1, "name").toString() ==
                                    QStringLiteral("Best") &&
                            pathValue(improvementPaths, 1, "runId").toString() ==
                                    QStringLiteral("best");
                    const QObject *const inputTrajectoryGeometry =
                            pathValue(improvementPaths, 0, "geometry")
                                    .value<QObject *>();
                    // Previews cannot be cleared from the UI; only a new
                    // search session clears them internally.
                    const bool clearButtonReady =
                            clearPreviewTrajectoriesButton == nullptr &&
                            viewer.metaObject()->indexOfMethod("clearPreviewTrajectories()") < 0 &&
                            viewer.hasPreviewTrajectories();
                    const auto beforeClear = std::chrono::steady_clock::now();
                    const bool firstClearInvoked = clearButtonReady;
                    viewer.clearPreviewTrajectories();
                    QCoreApplication::processEvents();
                    QCoreApplication::sendPostedEvents(
                            nullptr, QEvent::DeferredDelete);
                    QCoreApplication::processEvents();
                    const QVariantList firstClearedPaths =
                            viewer.trajectoryPaths();
                    int clearedInstances = -1;
                    viewer.improvementCars()->instanceBuffer(&clearedInstances);
                    const bool firstClearRemovedPreviews =
                            firstClearInvoked &&
                            viewer.selectedRunId() ==
                                    QStringLiteral("best") &&
                            viewer.trajectoryCount() == 2 &&
                            !viewer.hasPreviewTrajectories() &&
                            viewer.improvementCarCount() == 0 &&
                            clearedInstances == 0 &&
                            viewer.retainedImprovementBytes() == 0 &&
                            firstClearedPaths.size() == 2 &&
                            pathValue(firstClearedPaths, 0, "kind").toString() ==
                                    QStringLiteral("preview") &&
                            pathValue(firstClearedPaths, 0, "geometry").value<QObject *>() ==
                                    inputTrajectoryGeometry &&
                            pathValue(firstClearedPaths, 1, "runId").toString() ==
                                    QStringLiteral("best") &&
                            pathValue(firstClearedPaths, 1, "geometry").value<QObject *>() ==
                                    bestTrajectoryGeometry;
                    viewer.addSearchImprovement(
                            QString::fromLocal8Bit(argv[1]),
                            QString::fromLocal8Bit(argv[2]), firstImprovement,
                            QStringLiteral("optimized-cpu"), 9u, 100u, 0u, beforeClear);
                    const bool latePreviewIgnored = !viewer.hasPreviewTrajectories();
                    addImprovement(firstImprovement, 9u, 1u, 0u);
                    QCoreApplication::processEvents();
                    const bool clearedKeyWasReleased =
                            viewer.hasPreviewTrajectories() &&
                            viewer.trajectoryCount() == 3;
                    viewer.clearPreviewTrajectories();
                    QCoreApplication::processEvents();
                    QCoreApplication::sendPostedEvents(
                            nullptr, QEvent::DeferredDelete);
                    QCoreApplication::processEvents();
                    const QVariantList finalClearedPaths =
                            viewer.trajectoryPaths();
                    const bool clearPreviewTrajectoriesUiValid =
                            improvementTrajectoryUiValid &&
                            firstClearRemovedPreviews &&
                            latePreviewIgnored &&
                            clearedKeyWasReleased &&
                            viewer.trajectoryCount() == 2 &&
                            !viewer.hasPreviewTrajectories() &&
                            finalClearedPaths.size() == 2 &&
                            std::none_of(
                                    finalClearedPaths.begin(),
                                    finalClearedPaths.end(),
                                    [](const QVariant &entry) {
                                        return entry.toMap()
                                                       .value(QStringLiteral(
                                                               "kind"))
                                                       .toString() ==
                                                QStringLiteral("improvement");
                                    });
                    viewer.addSearchImprovement(
                            QString::fromLocal8Bit(argv[1]),
                            QString::fromLocal8Bit(argv[2]), firstImprovement,
                            QStringLiteral("optimized-cpu"), 10u, 1u);
                    controller.searchSessionReset();
                    QCoreApplication::processEvents();
                    const bool sessionResetValid =
                            !viewer.hasPreviewTrajectories() &&
                            !viewer.hasTrajectoryForRun(QStringLiteral("best")) &&
                            viewer.selectedRunId() != QStringLiteral("best") &&
                            viewer.trajectoryCount() == 1 &&
                            viewer.runCount() == 1;
                    if (!sessionResetValid) {
                        std::cerr << "Session reset left old search results\n";
                        application.exit(1);
                        return;
                    }
                    viewer.addSearchImprovement(
                            QString::fromLocal8Bit(argv[1]),
                            QString::fromLocal8Bit(argv[2]), firstImprovement,
                            QStringLiteral("optimized-cpu"), 11u, 1u);
                    if (!viewer.hasPreviewTrajectories()) {
                        std::cerr << "New session could not add previews\n";
                        application.exit(1);
                        return;
                    }
                    controller.searchSessionReset();
                    viewer.addSearchRun(QString::fromLocal8Bit(argv[1]),
                                        QString::fromLocal8Bit(argv[2]),
                                        bestFrames, bestInputs);
                    viewer.jumpToStart();
                    QCoreApplication::processEvents();
                    auto *const checkpointSplitOverlay =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "checkpointSplitOverlay")));
                    auto *const checkpointSplitList =
                            qobject_cast<QQuickItem *>(
                                    root->findChild<QObject *>(
                                            QStringLiteral(
                                                    "checkpointSplitList")));
                    // Before the first checkpoint the panel stays (the layout
                    // does not move) and says what it will show.
                    auto *const checkpointSplitEmpty = qobject_cast<QQuickItem *>(
                            root->findChild<QObject *>(QStringLiteral("checkpointSplitEmpty")));
                    const bool splitOverlayEmptyState =
                            checkpointSplitOverlay != nullptr &&
                            checkpointSplitList != nullptr &&
                            checkpointSplitEmpty != nullptr &&
                            checkpointSplitOverlay->isVisible() &&
                            checkpointSplitEmpty->isVisible() &&
                            checkpointSplitList
                                            ->property("count")
                                            .toInt() == 0;
                    viewer.jumpToEnd();
                    QCoreApplication::processEvents();
                    QCoreApplication::processEvents();
                    QEventLoop checkpointSplitRenderLoop;
                    QTimer::singleShot(
                            60,
                            &checkpointSplitRenderLoop,
                            &QEventLoop::quit);
                    checkpointSplitRenderLoop.exec();
                    const int checkpointSplitEndCount =
                            checkpointSplitList != nullptr
                            ? checkpointSplitList
                                      ->property("count")
                                      .toInt()
                            : -1;
                    const bool checkpointSplitEndVisible =
                            checkpointSplitOverlay != nullptr &&
                            checkpointSplitOverlay->isVisible();
                    const qsizetype controllerSplitEndCount =
                            viewer.checkpointSplits().size();
                    const qreal checkpointSplitEndHeight =
                            checkpointSplitOverlay != nullptr
                            ? checkpointSplitOverlay->height()
                            : -1.0;
                    const qreal checkpointSplitListEndHeight =
                            checkpointSplitList != nullptr
                            ? checkpointSplitList->height()
                            : -1.0;
                    const qreal checkpointSplitContentEndHeight =
                            checkpointSplitList != nullptr
                            ? checkpointSplitList
                                      ->property("contentHeight")
                                      .toReal()
                            : -1.0;
                    QSet<QString> renderedSplitTexts;
                    CollectVisualTexts(
                            checkpointSplitList,
                            renderedSplitTexts);
                    const qreal originalSplitReviewWidth =
                            root->property("width").toReal();
                    const qreal originalSplitReviewHeight =
                            root->property("height").toReal();
                    root->setProperty("width", 1240);
                    root->setProperty("height", 580);
                    QCoreApplication::processEvents();
                    // In the smallest window the splits panel stays inside
                    // the window at its full width.
                    QEventLoop compactSplitSettle;
                    QTimer::singleShot(400, &compactSplitSettle,
                                       &QEventLoop::quit);
                    compactSplitSettle.exec();
                    const QRectF compactSplitRect =
                            checkpointSplitOverlay != nullptr
                            ? QRectF(checkpointSplitOverlay->mapToScene(
                                             QPointF()),
                                     checkpointSplitOverlay->size())
                            : QRectF();
                    const bool compactSplitLayout =
                            checkpointSplitOverlay != nullptr &&
                            cameraFocusToolbar != nullptr &&
                            scriptedTelemetry != nullptr &&
                            playbackDock != nullptr &&
                            checkpointSplitOverlay->isVisible() &&
                            compactSplitRect.left() >= 0.0 &&
                            compactSplitRect.top() >= 0.0 &&
                            compactSplitRect.right() <= 1240.0 &&
                            compactSplitRect.bottom() <= 580.0 &&
                            checkpointSplitOverlay->width() >= 197.9 &&
                            checkpointSplitOverlay->height() >= 73.9;
                    root->setProperty(
                            "width", originalSplitReviewWidth);
                    root->setProperty(
                            "height", originalSplitReviewHeight);
                    viewer.jumpToStart();
                    QCoreApplication::processEvents();
                    const bool checkpointSplitOverlayUiValid =
                            splitOverlayEmptyState &&
                            checkpointSplitOverlay != nullptr &&
                            checkpointSplitList != nullptr &&
                            compactSplitLayout &&
                            checkpointSplitEndVisible &&
                            checkpointSplitEndCount == 13 &&
                            controllerSplitEndCount == 13 &&
                            checkpointSplitContentEndHeight >
                                    checkpointSplitListEndHeight &&
                            checkpointSplitList
                                            ->property("count")
                                            .toInt() == 0 &&
                            renderedSplitTexts.contains(
                                    QStringLiteral("CP 12")) &&
                            renderedSplitTexts.contains(
                                    QStringLiteral("Finish")) &&
                            renderedSplitTexts.contains(
                                    QStringLiteral("0.020"));
                    if (!checkpointSplitOverlayUiValid) {
                        std::cerr
                                << "checkpoint split overlay checks failed: "
                                << "empty=" << splitOverlayEmptyState
                                << ", overlay="
                                << (checkpointSplitOverlay != nullptr)
                                << ", list="
                                << (checkpointSplitList != nullptr)
                                << ", compact=" << compactSplitLayout
                                << ", end="
                                << checkpointSplitEndVisible << "/"
                                << checkpointSplitEndCount << "/"
                                << controllerSplitEndCount
                                << "/h=" << checkpointSplitEndHeight
                                << "/" << checkpointSplitListEndHeight
                                << "/" << checkpointSplitContentEndHeight
                                << ", currentCount="
                                << (checkpointSplitList != nullptr
                                            ? checkpointSplitList
                                                      ->property("count")
                                                      .toInt()
                                            : -1)
                                << ", geometry="
                                << (checkpointSplitOverlay != nullptr
                                            ? checkpointSplitOverlay->y()
                                            : -1.0)
                                << "+"
                                << (checkpointSplitOverlay != nullptr
                                            ? checkpointSplitOverlay->height()
                                            : -1.0)
                                << "/list="
                                << (checkpointSplitList != nullptr
                                            ? checkpointSplitList->height()
                                            : -1.0)
                                << "/content="
                                << (checkpointSplitList != nullptr
                                            ? checkpointSplitList
                                                      ->property(
                                                              "contentHeight")
                                                      .toDouble()
                                            : -1.0)
                                << ", renderedTexts="
                                << renderedSplitTexts.size()
                                << '\n';
                    }

                    QTimer::singleShot(
                            250, &application,
                            [&, filled, wire, quickWindow, runSelector,
                             renderModeSelector,
                             rasterMapView, viewCamera,
                             mapEnvironment, daySkyTexture, mainMapLight,
                             fillMapLight,
                             baseInputScriptTextArea,
                             copyCurrentRaceInputsButton,
                             throughBlocksOverlay,
                             trajectoryPreviewUiValid,
                             improvementTrajectoryUiValid,
                             clearPreviewTrajectoriesUiValid,
                             checkpointSplitOverlayUiValid]() {
                                QCoreApplication::sendPostedEvents(
                                        nullptr, QEvent::DeferredDelete);
                                const QList<QObject *> carRoots =
                                        root->findChildren<QObject *>(
                                                QStringLiteral("runCarRoot"));
                                const QList<QObject *> carFilledModels =
                                        root->findChildren<QObject *>(
                                                QStringLiteral(
                                                        "runCarFilledModel"));
                                const QList<QObject *> carFilledMaterials =
                                        root->findChildren<QObject *>(
                                                QStringLiteral(
                                                        "runCarFilledMaterial"));
                                const QList<QObject *> carWireModels =
                                        root->findChildren<QObject *>(
                                                QStringLiteral(
                                                        "runCarWireModel"));
                                const QString originalSelectedRun =
                                        viewer.selectedRunId();
                                const qint64 originalRunTime = viewer.timeMs();
                                const QVariantList stressRunOptions =
                                        viewer.runOptions();
                                for (int cycle = 0;
                                     cycle < 200 &&
                                     stressRunOptions.size() > 1;
                                     ++cycle) {
                                    viewer.setSelectedRunId(
                                            stressRunOptions[
                                                    cycle %
                                                    stressRunOptions.size()]
                                                    .toMap()
                                                    .value(QStringLiteral("id"))
                                                    .toString());
                                    viewer.setCurrentTick(
                                            cycle % std::max<qint64>(
                                                    1, viewer.tickCount()));
                                }
                                viewer.setSelectedRunId(originalSelectedRun);
                                viewer.setTimeMs(originalRunTime);
                                QCoreApplication::processEvents();
                                const bool carDelegatesStable =
                                        carRoots ==
                                                root->findChildren<QObject *>(
                                                        QStringLiteral(
                                                                "runCarRoot")) &&
                                        carFilledModels ==
                                                root->findChildren<QObject *>(
                                                        QStringLiteral(
                                                                "runCarFilledModel")) &&
                                        carWireModels ==
                                                root->findChildren<QObject *>(
                                                        QStringLiteral(
                                                                "runCarWireModel"));
                                QObject *const dragOverlay =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "evaluationRaceOverlay"));
                                const auto evaluateDrag = [dragOverlay](
                                                                  const char *source) {
                                    if (dragOverlay == nullptr) return QVariant();
                                    QQmlExpression expression(
                                            QQmlEngine::contextForObject(
                                                    dragOverlay),
                                            dragOverlay,
                                            QString::fromLatin1(source));
                                    const QVariant value = expression.evaluate();
                                    if (expression.hasError())
                                        std::cerr << "drag expression: "
                                                  << expression.error()
                                                             .toString()
                                                             .toStdString()
                                                  << '\n';
                                    return value;
                                };
                                const QString originalTargetId =
                                        controller.evaluationTargetId();
                                controller.setEvaluationTargetId(
                                        QStringLiteral("velocity"));
                                const QVariantMap originalWindow =
                                        controller.evaluationTargetSettings();
                                const QString originalHorizon =
                                        controller.simulationHorizonMs();
                                const QVariantMap originalPass =
                                        controller.modifierPasses().isEmpty()
                                                ? QVariantMap()
                                                : controller.modifierPasses()
                                                          .front()
                                                          .toMap()
                                                          .value(QStringLiteral(
                                                                  "settings"))
                                                          .toMap();
                                controller.setEvaluationTargetSetting(
                                        QStringLiteral("maxTimeMs"),
                                        QStringLiteral("20"));
                                controller.setEvaluationTargetSetting(
                                        QStringLiteral("minTimeMs"),
                                        QStringLiteral("0"));
                                QCoreApplication::processEvents();
                                evaluateDrag("applyDrag({kind:'evaluation', index:-1, "
                                             "endpoint:'minTimeMs', time:0, "
                                             "other:20}, 13)");
                                bool worldDragValid = dragOverlay != nullptr &&
                                        evaluateDrag("windowRange('evaluation', -1)[0]")
                                                        .toInt() == 10 &&
                                        controller.evaluationTargetSettings()
                                                        .value(QStringLiteral(
                                                                "minTimeMs"))
                                                        .toString() ==
                                                QStringLiteral("0");
                                evaluateDrag("commitDrag({kind:'evaluation', "
                                             "index:-1, endpoint:'minTimeMs', "
                                             "time:0, other:20})");
                                worldDragValid &=
                                        controller.evaluationTargetSettings()
                                                        .value(QStringLiteral(
                                                                "minTimeMs"))
                                                        .toString() ==
                                                QStringLiteral("10");
                                if (!originalPass.isEmpty()) {
                                    controller.setModifierPassSetting(
                                            0, QStringLiteral("maxTimeMs"),
                                            QStringLiteral("10"));
                                    controller.setModifierPassSetting(
                                            0, QStringLiteral("minTimeMs"),
                                            QStringLiteral("0"));
                                    evaluateDrag("applyDrag({kind:'modifier', index:0, "
                                                 "endpoint:'range', time:0, "
                                                 "minimum:0, maximum:10}, 13)");
                                    worldDragValid &=
                                            evaluateDrag("windowRange('modifier', 0)[0]")
                                                            .toInt() == 10 &&
                                            evaluateDrag("windowRange('modifier', 0)[1]")
                                                            .toInt() == 20;
                                    evaluateDrag("commitDrag({kind:'modifier', index:0, "
                                                 "endpoint:'range', time:0, "
                                                 "minimum:0, maximum:10})");
                                    worldDragValid &=
                                            controller.modifierPasses()
                                                            .front()
                                                            .toMap()
                                                            .value(QStringLiteral(
                                                                    "settings"))
                                                            .toMap()
                                                            .value(QStringLiteral(
                                                                    "minTimeMs"))
                                                            .toString() ==
                                                    QStringLiteral("10");
                                }
                                controller.setSimulationHorizonMs(
                                        QStringLiteral("20"));
                                evaluateDrag("applyDrag({kind:'horizon', index:-1, "
                                             "endpoint:'simulationHorizonMs', "
                                             "time:20}, 13)");
                                worldDragValid &=
                                        evaluateDrag("horizonTime()").toInt() ==
                                        10;
                                evaluateDrag("commitDrag({kind:'horizon', "
                                             "index:-1, endpoint:'simulationHorizonMs', "
                                             "time:20})");
                                worldDragValid &=
                                        controller.simulationHorizonMs() ==
                                        QStringLiteral("10");
                                controller.setEvaluationTargetId(
                                        QStringLiteral("stunt-points"));
                                const QString originalDeadline =
                                        controller.evaluationTargetSettings()
                                                .value(QStringLiteral(
                                                        "targetTimeMs"))
                                                .toString();
                                controller.setEvaluationTargetSetting(
                                        QStringLiteral("targetTimeMs"),
                                        QStringLiteral("20"));
                                evaluateDrag("applyDrag({kind:'stunt', index:-1, "
                                             "endpoint:'targetTimeMs', time:20}, 13)");
                                worldDragValid &=
                                        evaluateDrag("stuntTime()").toInt() ==
                                        10;
                                evaluateDrag("commitDrag({kind:'stunt', index:-1, "
                                             "endpoint:'targetTimeMs', time:20})");
                                worldDragValid &=
                                        controller.evaluationTargetSettings()
                                                        .value(QStringLiteral(
                                                                "targetTimeMs"))
                                                        .toString() ==
                                                QStringLiteral("10");
                                controller.setEvaluationTargetSetting(
                                        QStringLiteral("targetTimeMs"),
                                        originalDeadline);
                                controller.setEvaluationTargetId(
                                        QStringLiteral("velocity"));
                                controller.setEvaluationTargetSetting(
                                        QStringLiteral("maxTimeMs"),
                                        originalWindow.value(QStringLiteral(
                                                "maxTimeMs")).toString());
                                controller.setEvaluationTargetSetting(
                                        QStringLiteral("minTimeMs"),
                                        originalWindow.value(QStringLiteral(
                                                "minTimeMs")).toString());
                                for (auto setting = originalPass.cbegin();
                                     setting != originalPass.cend(); ++setting)
                                    controller.setModifierPassSetting(
                                            0, setting.key(),
                                            setting.value().toString());
                                controller.setSimulationHorizonMs(
                                        originalHorizon);
                                controller.setEvaluationTargetId(
                                        originalTargetId);
                                QCoreApplication::processEvents();
                                QObject *const editHistory =
                                        root->findChild<QObject *>(
                                                QStringLiteral("editHistory"));
                                const QString changedHorizon =
                                        QString::number(
                                                originalHorizon.toLongLong() +
                                                10);
                                bool undoRedoValid = editHistory != nullptr &&
                                        QMetaObject::invokeMethod(
                                                editHistory, "reset");
                                controller.setSimulationHorizonMs(
                                        changedHorizon);
                                undoRedoValid &= editHistory != nullptr &&
                                        QMetaObject::invokeMethod(
                                                editHistory, "undo") &&
                                        controller.simulationHorizonMs() ==
                                                originalHorizon &&
                                        QMetaObject::invokeMethod(
                                                editHistory, "redo") &&
                                        controller.simulationHorizonMs() ==
                                                changedHorizon &&
                                        QMetaObject::invokeMethod(
                                                editHistory, "undo") &&
                                        controller.simulationHorizonMs() ==
                                                originalHorizon;
                                if (editHistory != nullptr)
                                    QMetaObject::invokeMethod(
                                            editHistory, "reset");
                                auto *const historyWhiteboard =
                                        viewer.whiteboard();
                                const bool originalWhiteboardActive =
                                        historyWhiteboard->active();
                                const QString originalWhiteboardTool =
                                        historyWhiteboard->tool();
                                const int originalWhiteboardItems =
                                        historyWhiteboard->count();
                                historyWhiteboard->setActive(true);
                                historyWhiteboard->setTool(
                                        QStringLiteral("text"));
                                if (editHistory != nullptr)
                                    QMetaObject::invokeMethod(
                                            editHistory, "reset");
                                bool whiteboardUndoValid =
                                        historyWhiteboard->addText(
                                                0.3, 0.3,
                                                QStringLiteral("Undo probe"))
                                        >= 0;
                                whiteboardUndoValid &=
                                        editHistory != nullptr &&
                                        QMetaObject::invokeMethod(
                                                editHistory, "undo") &&
                                        historyWhiteboard->count() ==
                                                originalWhiteboardItems &&
                                        QMetaObject::invokeMethod(
                                                editHistory, "redo") &&
                                        historyWhiteboard->count() ==
                                                originalWhiteboardItems + 1 &&
                                        QMetaObject::invokeMethod(
                                                editHistory, "undo") &&
                                        historyWhiteboard->count() ==
                                                originalWhiteboardItems;
                                historyWhiteboard->setTool(
                                        originalWhiteboardTool);
                                historyWhiteboard->setActive(
                                        originalWhiteboardActive);
                                if (editHistory != nullptr)
                                    QMetaObject::invokeMethod(
                                            editHistory, "reset");
                                QObject *const selectedCarRoot =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "selectedRunCarRoot"));
                                const QList<QObject *>
                                        selectedCarFilledModels =
                                                root->findChildren<QObject *>(
                                                        QStringLiteral(
                                                                "selectedRunCarFilledModel"));
                                const QList<QObject *>
                                        selectedCarWireModels =
                                                root->findChildren<QObject *>(
                                                        QStringLiteral(
                                                                "selectedRunCarWireModel"));
                                const QList<QObject *> allTrajectoryModels =
                                        root->findChildren<QObject *>(
                                                QStringLiteral(
                                                        "trajectoryPathModel"));
                                const QList<QObject *>
                                        allThroughBlocksPathModels =
                                                root->findChildren<QObject *>(
                                                        QStringLiteral(
                                                                "throughBlocksPathModel"));
                                const bool allTrajectoryModelsRendered =
                                        allTrajectoryModels.size() ==
                                                viewer.trajectoryCount() &&
                                        allThroughBlocksPathModels.size() ==
                                                viewer.trajectoryCount();
                                // (the map's own models and materials: none in
                                // these modes, which draw its collision geometry)
                                const QList<QObject *> visualModels;
                                const QList<QObject *> visualMaterials;
                                constexpr int initialVisibleVisualModels = 0;
                                const auto materialState =
                                        [](const QObject *material) {
                                            return QVariantList{
                                                    material->property(
                                                            "baseColor"),
                                                    material->property(
                                                            "baseColorMap"),
                                                    material->property(
                                                            "normalMap"),
                                                    material->property(
                                                            "roughness"),
                                                    material->property(
                                                            "metalness"),
                                                    material->property(
                                                            "opacity"),
                                                    material->property(
                                                            "cullMode")};
                                        };
                                std::vector<QVariantList>
                                        materialStatesBeforeThemeChange;
                                materialStatesBeforeThemeChange.reserve(
                                        static_cast<std::size_t>(
                                                visualMaterials.size()));
                                for (const QObject *material :
                                     visualMaterials) {
                                    materialStatesBeforeThemeChange.push_back(
                                            materialState(material));
                                }
                                const QVariantList sceneStateBeforeThemeChange{
                                        filled->property("geometry"),
                                        wire->property("geometry"),
                                        mapEnvironment->property(
                                                "clearColor"),
                                        mapEnvironment->property(
                                                "lightProbe"),
                                        mapEnvironment->property(
                                                "backgroundMode"),
                                        mainMapLight->property("color"),
                                        mainMapLight->property("brightness"),
                                        fillMapLight->property("color"),
                                        fillMapLight->property("brightness"),
                                        viewCamera->property("fieldOfView"),
                                        viewCamera->property("clipNear"),
                                        viewCamera->property("clipFar")};
                                // Changing the UI look (zoom, glass) must
                                // not touch the race scene.
                                QQmlExpression changeLook(
                                        QQmlEngine::contextForObject(root),
                                        root,
                                        QStringLiteral(
                                                "AppTheme.userZoom = 1.3; "
                                                "AppTheme.darkening = 0.8"));
                                changeLook.evaluate();
                                QCoreApplication::processEvents();
                                bool loadedSceneThemeInvariant =
                                        !changeLook.hasError() &&
                                        sceneStateBeforeThemeChange ==
                                                QVariantList{
                                                        filled->property(
                                                                "geometry"),
                                                        wire->property(
                                                                "geometry"),
                                                        mapEnvironment
                                                                ->property(
                                                                        "clearColor"),
                                                        mapEnvironment
                                                                ->property(
                                                                        "lightProbe"),
                                                        mapEnvironment
                                                                ->property(
                                                                        "backgroundMode"),
                                                        mainMapLight->property(
                                                                "color"),
                                                        mainMapLight->property(
                                                                "brightness"),
                                                        fillMapLight->property(
                                                                "color"),
                                                        fillMapLight->property(
                                                                "brightness"),
                                                        viewCamera->property(
                                                                "fieldOfView"),
                                                        viewCamera->property(
                                                                "clipNear"),
                                                        viewCamera->property(
                                                                "clipFar")};
                                for (qsizetype index = 0;
                                     index < visualMaterials.size();
                                     ++index) {
                                    loadedSceneThemeInvariant &=
                                            materialStatesBeforeThemeChange
                                                    .at(static_cast<
                                                        std::size_t>(index)) ==
                                            materialState(
                                                    visualMaterials.at(index));
                                }
                                QQmlExpression restoreLook(
                                        QQmlEngine::contextForObject(root),
                                        root,
                                        QStringLiteral(
                                                "AppTheme.userZoom = 1; "
                                                "AppTheme.darkening = AppTheme.defaultDarkening"));
                                restoreLook.evaluate();
                                QCoreApplication::processEvents();
                                const int expectedCarModels =
                                        static_cast<int>(
                                                viewer.ellipsoidCount() *
                                                viewer.runCount());
                                bool rootsVisible =
                                        carRoots.size() ==
                                                viewer.runCount() &&
                                        selectedCarRoot != nullptr &&
                                        selectedCarRoot
                                                ->property("visible")
                                                .toBool();
                                int visibleComparisonRoots = 0;
                                for (const QObject *rootNode : carRoots) {
                                    visibleComparisonRoots += rootNode
                                                                      ->property(
                                                                              "visible")
                                                                      .toBool()
                                            ? 1
                                            : 0;
                                    rootsVisible &= std::abs(rootNode
                                                             ->property("opacity")
                                                             .toReal() -
                                                     1.0) < 0.001;
                                }
                                rootsVisible &= visibleComparisonRoots ==
                                        std::max<qint64>(
                                                0, viewer.runCount() - 1);

                                const QVariant filledGeometry =
                                        filled->property("geometry");
                                const QVariant wireGeometry =
                                        wire->property("geometry");
                                const bool geometryAttached =
                                        filledGeometry.isValid() &&
                                        !filledGeometry.isNull() &&
                                        wireGeometry.isValid() &&
                                        !wireGeometry.isNull();
                                // Without the render module: Neutral first, then
                                // Collision, Wireframe and High Contrast.
                                constexpr int wireframeIndex = 2;
                                constexpr int highContrastIndex = 3;
                                bool renderModeOptionsValid =
                                        renderModeSelector != nullptr &&
                                        renderModeSelector->property("count")
                                                        .toInt() == 4;
                                if (renderModeOptionsValid) {
                                    renderModeSelector->setProperty(
                                            "currentIndex", wireframeIndex);
                                    renderModeOptionsValid &=
                                            renderModeSelector
                                                    ->property("currentValue")
                                                    .toString() ==
                                                    QStringLiteral(
                                                            "wireframe") &&
                                            renderModeSelector
                                                    ->property("displayText")
                                                    .toString() ==
                                                    QStringLiteral(
                                                            "Wireframe");
                                    renderModeSelector->setProperty(
                                            "currentIndex",
                                            highContrastIndex);
                                    renderModeOptionsValid &=
                                            renderModeSelector
                                                    ->property("currentValue")
                                                    .toString() ==
                                                    QStringLiteral(
                                                            "material-debug") &&
                                            renderModeSelector
                                                    ->property("displayText")
                                                    .toString() ==
                                                    QStringLiteral(
                                                            "High Contrast");
                                    renderModeSelector->setProperty(
                                            "currentIndex", 0);
                                }
                                const bool initialModelState =
                                        filled->property("visible").toBool() &&
                                        !wire->property("visible").toBool() &&
                                        renderModeOptionsValid &&
                                        renderModeSelector
                                                        ->property("currentValue")
                                                        .toString() ==
                                                QStringLiteral("neutral") &&
                                        root->findChildren<QObject *>(
                                                    QStringLiteral(
                                                            "trackVisualModel"))
                                                .isEmpty() &&
                                        ModelsHaveState(carFilledModels,
                                                        expectedCarModels,
                                                        true) &&
                                        FilledModelsHaveCustomRunColors(
                                                carFilledModels,
                                                carFilledMaterials,
                                                expectedCarModels,
                                                static_cast<int>(viewer.runCount())) &&
                                        ModelsHaveState(carWireModels,
                                                        expectedCarModels,
                                                        false) &&
                                        ModelsHaveState(
                                                selectedCarFilledModels,
                                                static_cast<int>(
                                                        viewer.ellipsoidCount()),
                                                true) &&
                                        ModelsHaveState(
                                                selectedCarWireModels,
                                                static_cast<int>(
                                                        viewer.ellipsoidCount()),
                                                false);
                                const QColor originalPreviewCarColor =
                                        carFilledMaterials.front()
                                                ->property("diffuseColor")
                                                .value<QColor>();
                                viewer.setVisualStyle(
                                        QStringLiteral("car:preview"),
                                        QStringLiteral("color"),
                                        QStringLiteral("#d62a87"));
                                QCoreApplication::processEvents();
                                const bool carColorStyleValid =
                                        carFilledMaterials.front()
                                                ->property("diffuseColor")
                                                .value<QColor>() ==
                                                QColor(QStringLiteral("#d62a87")) &&
                                        viewer.visualStyle(
                                                QStringLiteral("car:preview"))
                                                .value(QStringLiteral("color"))
                                                .toString() ==
                                                QStringLiteral("#d62a87");
                                viewer.setVisualStyle(
                                        QStringLiteral("car:preview"),
                                        QStringLiteral("color"),
                                        originalPreviewCarColor.name());
                                QCoreApplication::processEvents();
                                // the map's view, with the X-ray overlay only
                                // while a layer is drawn through blocks
                                bool mapViewValid =
                                        rasterMapView != nullptr &&
                                        throughBlocksOverlay != nullptr &&
                                        rasterMapView->property("visible").toBool() &&
                                        root->findChild<QObject *>(
                                                QStringLiteral("gpuRayTracingView")) == nullptr;
                                const bool optimizedRenderState =
                                        viewCamera != nullptr &&
                                        viewCamera->property("clipNear")
                                                        .toDouble() >= 0.05 &&
                                        viewCamera->property("clipFar")
                                                        .toDouble() >
                                                viewCamera->property("clipNear")
                                                        .toDouble() &&
                                        viewCamera->property("clipFar")
                                                                .toDouble() /
                                                        viewCamera
                                                                ->property(
                                                                        "clipNe"
                                                                        "ar")
                                                                .toDouble() <=
                                                50001.0 &&
                                        mainMapLight != nullptr &&
                                        !mainMapLight->property("castsShadow")
                                                 .toBool() &&
                                        std::all_of(
                                                visualModels.cbegin(),
                                                visualModels.cend(),
                                                [](const QObject *model) {
                                                    return !model->property(
                                                                         "casts"
                                                                         "Shado"
                                                                         "ws")
                                                                    .toBool();
                                                });
                                const QUrl skySource =
                                        daySkyTexture != nullptr
                                        ? daySkyTexture->property("source")
                                                  .toUrl()
                                        : QUrl();
                                const bool daylightEnvironment =
                                        mapEnvironment != nullptr &&
                                        daySkyTexture != nullptr &&
                                        mainMapLight != nullptr &&
                                        fillMapLight != nullptr &&
                                        mapEnvironment
                                                        ->property(
                                                                "probeExposure")
                                                        .toDouble() >=
                                                0.8 &&
                                        mapEnvironment
                                                        ->property(
                                                                "skyboxBlur"
                                                                "Amount")
                                                        .toDouble() ==
                                                0.0 &&
                                        skySource.scheme() ==
                                                QStringLiteral("qrc") &&
                                        skySource.path() ==
                                                QStringLiteral(
                                                        "/environment/"
                                                        "day_sky.png") &&
                                        mainMapLight
                                                        ->property("brightness")
                                                        .toDouble() >=
                                                1.0 &&
                                        fillMapLight
                                                        ->property("brightness")
                                                        .toDouble() >
                                                0.0;

                                const bool bestSelectedInitially =
                                        viewer.runCount() == 2 &&
                                        viewer.runOptions().size() == 2 &&
                                        viewer.runPoses().size() == 2 &&
                                        viewer.selectedRunId() ==
                                                QStringLiteral("best") &&
                                        viewer.tickCount() >= 3 &&
                                        viewer.currentTick() == 0 &&
                                        runSelector != nullptr &&
                                        runSelector->property("count").toInt() ==
                                                2 &&
                                        runSelector
                                                        ->property("currentValue")
                                                        .toString() ==
                                                QStringLiteral("best") &&
                                        runSelector
                                                        ->property("displayText")
                                                        .toString() ==
                                                QStringLiteral("Best");

                                QObject *const horizonSettings =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "simulationHorizonSettings"));
                                QObject *const horizonCaptureButton =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "simulationHorizonFieldCaptureButton"));
                                viewer.setTimeMs(15);
                                QCoreApplication::processEvents();
                                const bool captureUsesWholeTick =
                                        horizonSettings != nullptr &&
                                        horizonSettings->property("captureValue")
                                                .toString() ==
                                                QStringLiteral("10") &&
                                        horizonCaptureButton != nullptr &&
                                        horizonCaptureButton
                                                ->property("themedControl")
                                                .toBool();
                                controller.setBaseInputScript(
                                        QStringLiteral(
                                                "0.00 press down"));
                                QCoreApplication::processEvents();
                                // Editing the base inputs shows their run;
                                // the best is chosen again to be copied.
                                const bool baseEditShowsPreview =
                                        viewer.selectedRunId() ==
                                        QStringLiteral("preview");
                                viewer.setSelectedRunId(
                                        QStringLiteral("best"));
                                viewer.setTimeMs(10);
                                QCoreApplication::processEvents();
                                const bool copyInvoked =
                                        baseEditShowsPreview &&
                                        viewer.selectedRunId() ==
                                                QStringLiteral("best") &&
                                        copyCurrentRaceInputsButton != nullptr &&
                                        copyCurrentRaceInputsButton
                                                ->property("enabled").toBool() &&
                                        QMetaObject::invokeMethod(
                                                copyCurrentRaceInputsButton,
                                                "clicked",
                                                Qt::DirectConnection);
                                QCoreApplication::processEvents();
                                // The copied race becomes the base inputs,
                                // and their run is shown.
                                const bool copyCurrentRaceInputsValid =
                                        copyInvoked &&
                                        controller.baseInputScript() ==
                                                QStringLiteral(
                                                        "0.00 press up") &&
                                        viewer.selectedRunId() ==
                                                QStringLiteral("preview") &&
                                        baseInputScriptTextArea != nullptr &&
                                        baseInputScriptTextArea
                                                        ->property("text")
                                                        .toString() ==
                                                controller.baseInputScript();
                                viewer.jumpToStart();
                                QCoreApplication::processEvents();

                                const auto activateRun =
                                        [runSelector](int index) {
                                            return runSelector != nullptr &&
                                                    QMetaObject::invokeMethod(
                                                            runSelector,
                                                            "activated",
                                                            Qt::DirectConnection,
                                                            Q_ARG(int, index));
                                        };
                                const bool bestActivated = activateRun(1);
                                QCoreApplication::processEvents();
                                QCoreApplication::processEvents();
                                const bool onlyBestSelected =
                                        bestActivated &&
                                        viewer.selectedRunId() ==
                                                QStringLiteral("best") &&
                                        viewer.tickCount() >= 3 &&
                                        viewer.currentTick() == 0;

                                root->setProperty(
                                        "renderMode",
                                        QStringLiteral("neutral"));
                                QCoreApplication::processEvents();
                                const bool neutralModeState =
                                        filled->property("visible").toBool() &&
                                        !wire->property("visible").toBool() &&
                                        ModelsHaveState(
                                                visualModels,
                                                visualModels.size(),
                                                false) &&
                                        std::all_of(
                                                visualMaterials.cbegin(),
                                                visualMaterials.cend(),
                                                [](const QObject *material) {
                                                    return material
                                                            ->property(
                                                                    "baseColorMap")
                                                            .value<QObject *>() ==
                                                            nullptr &&
                                                            material
                                                                    ->property(
                                                                            "normalMap")
                                                                    .value<QObject *>() ==
                                                            nullptr;
                                                });
                                root->setProperty(
                                        "renderMode",
                                        QStringLiteral("collision"));
                                QCoreApplication::processEvents();
                                const bool collisionModeState =
                                        filled->property("visible").toBool() &&
                                        !wire->property("visible").toBool() &&
                                        ModelsHaveState(
                                                visualModels,
                                                visualModels.size(),
                                                false);
                                root->setProperty(
                                        "renderMode",
                                        QStringLiteral("material-debug"));
                                QCoreApplication::processEvents();
                                const bool materialDebugState =
                                        filled->property("visible").toBool() &&
                                        !wire->property("visible").toBool() &&
                                        ModelsHaveState(
                                                visualModels,
                                                visualModels.size(),
                                                false);
                                root->setProperty(
                                        "renderMode",
                                        QStringLiteral("wireframe"));
                                QCoreApplication::processEvents();
                                const bool wireframeState =
                                        !filled->property("visible").toBool() &&
                                        wire->property("visible").toBool() &&
                                        ModelsHaveState(
                                                visualModels,
                                                visualModels.size(),
                                                false) &&
                                        ModelsHaveState(carFilledModels,
                                                        expectedCarModels,
                                                        false) &&
                                        ModelsHaveState(carWireModels,
                                                        expectedCarModels,
                                                        true) &&
                                        ModelsHaveState(
                                                selectedCarFilledModels,
                                                static_cast<int>(
                                                        viewer.ellipsoidCount()),
                                                false) &&
                                        ModelsHaveState(
                                                selectedCarWireModels,
                                                static_cast<int>(
                                                        viewer.ellipsoidCount()),
                                                true);
                                root->setProperty(
                                        "renderMode",
                                        QStringLiteral("neutral"));
                                QCoreApplication::processEvents();
                                const bool restoredState =
                                        filled->property("visible").toBool() &&
                                        !wire->property("visible").toBool() &&
                                        VisibleModelCount(visualModels) ==
                                                initialVisibleVisualModels &&
                                        ModelsHaveState(carFilledModels,
                                                        expectedCarModels,
                                                        true) &&
                                        ModelsHaveState(carWireModels,
                                                        expectedCarModels,
                                                        false) &&
                                        ModelsHaveState(
                                                selectedCarFilledModels,
                                                static_cast<int>(
                                                        viewer.ellipsoidCount()),
                                                true) &&
                                        ModelsHaveState(
                                                selectedCarWireModels,
                                                static_cast<int>(
                                                        viewer.ellipsoidCount()),
                                                false);

                                auto *const whiteboardOverlay =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "whiteboardOverlay")));
                                auto *const whiteboardViewport =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "raceViewport")));
                                auto *const whiteboardToolbar =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "whiteboardToolbar")));
                                QObject *const whiteboardModeToggle =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardModeToggle"));
                                QObject *const whiteboardModeToggleLabel =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardModeToggleLabel"));
                                QObject *const whiteboardInactiveListButton =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardInactiveListButton"));
                                QObject *const whiteboardActiveListButton =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardActiveListButton"));
                                QObject *const whiteboardPlaceButton =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardPlaceButton"));
                                QObject *const whiteboardPickUpButton =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardPickUpButton"));
                                QObject *const whiteboardDrawingInput =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardDrawingInput"));
                                QObject *const whiteboardDrawingRepeater =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardDrawingRepeater"));
                                QObject *const whiteboardPlaneRepeater =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardPlaneRepeater"));
                                auto *const whiteboardPlaneView =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "whiteboardPlaneView")));
                                QObject *const whiteboardDrawingList =
                                        root->findChild<QObject *>(
                                                QStringLiteral(
                                                        "whiteboardDrawingList"));
                                auto *const whiteboard =
                                        viewer.whiteboard();
                                whiteboard->setActive(true);
                                whiteboard->setTool(
                                        QStringLiteral("line"));
                                const bool whiteboardLineAdded =
                                        whiteboard->beginItem(0.15, 0.2) &&
                                        whiteboard->updateItem(0.7, 0.6) &&
                                        whiteboard->finishItem();
                                whiteboard->setTool(
                                        QStringLiteral("text"));
                                const bool whiteboardTextAdded =
                                        whiteboard->addText(
                                                0.24,
                                                0.3,
                                                QStringLiteral(
                                                        "Apex note")) == 1;
                                QCoreApplication::processEvents();
                                const bool whiteboardToolThemeContrast =
                                        whiteboardOverlay != nullptr &&
                                        whiteboardOverlay
                                                        ->property(
                                                                "toolbarControlText")
                                                        .value<QColor>() ==
                                                QColor(QStringLiteral(
                                                        "#f0f3ef"));
                                const bool whiteboardActiveState =
                                        whiteboardOverlay != nullptr &&
                                        whiteboardToolbar != nullptr &&
                                        whiteboardModeToggle != nullptr &&
                                        whiteboardModeToggle
                                                ->property("checked")
                                                .toBool() &&
                                        whiteboardDrawingInput != nullptr &&
                                        whiteboardDrawingInput
                                                ->property("enabled")
                                                .toBool() &&
                                        whiteboardLineAdded &&
                                        whiteboardTextAdded &&
                                        whiteboard->count() == 2 &&
                                        whiteboardDrawingRepeater != nullptr &&
                                        whiteboardDrawingRepeater
                                                        ->property("count")
                                                        .toInt() == 2 &&
                                        VisibleModelCount(visualModels) ==
                                                initialVisibleVisualModels;
                                const auto buttonTextFits = [](QObject *button) {
                                    QObject *const content = button == nullptr
                                            ? nullptr
                                            : button->property("contentItem")
                                                      .value<QObject *>();
                                    return content != nullptr &&
                                            !content->property("truncated")
                                                     .toBool();
                                };
                                const bool whiteboardActionTextFits =
                                        buttonTextFits(whiteboardModeToggle) &&
                                        buttonTextFits(
                                                whiteboardActiveListButton) &&
                                        buttonTextFits(
                                                whiteboardPickUpButton) &&
                                        buttonTextFits(whiteboardPlaceButton);
                                auto *const compactCameraFocusToolbar =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "cameraFocusToolbar")));
                                auto *const compactRaceViewerHeader =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "raceViewerHeader")));
                                auto *const compactWhiteboardToolbar =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "whiteboardToolbar")));
                                // The whiteboard toolbar and drawing list
                                // live in their own panels; in the default
                                // layout none of them covers the camera.
                                const auto sceneRect = [](QQuickItem *item) {
                                    return item == nullptr
                                            ? QRectF()
                                            : QRectF(item->mapToScene(QPointF()),
                                                     item->size());
                                };
                                const auto settlePanels = []() {
                                    QEventLoop loop;
                                    QTimer::singleShot(400, &loop,
                                                       &QEventLoop::quit);
                                    loop.exec();
                                };
                                auto *const whiteboardToolbarHost =
                                        root->findChild<QQuickItem *>(
                                                QStringLiteral(
                                                        "whiteboardToolbarHost"));
                                auto *const whiteboardDrawingListHost =
                                        root->findChild<QQuickItem *>(
                                                QStringLiteral(
                                                        "whiteboardDrawingListHost"));
                                const QRectF cameraClosed =
                                        sceneRect(compactCameraFocusToolbar);
                                const bool compactWhiteboardToolbarsSeparated =
                                        compactWhiteboardToolbar != nullptr &&
                                        compactCameraFocusToolbar != nullptr &&
                                        compactRaceViewerHeader != nullptr &&
                                        whiteboardToolbarHost != nullptr &&
                                        compactWhiteboardToolbar->parentItem() ==
                                                whiteboardToolbarHost &&
                                        !sceneRect(compactWhiteboardToolbar)
                                                 .intersects(cameraClosed) &&
                                        !sceneRect(compactRaceViewerHeader)
                                                 .intersects(cameraClosed);
                                if (whiteboardOverlay != nullptr) {
                                    whiteboardOverlay->setProperty(
                                            "drawingListOpen", true);
                                    settlePanels();
                                }
                                auto *const drawingListItem =
                                        qobject_cast<QQuickItem *>(
                                                whiteboardDrawingList);
                                const QRectF drawingListRect =
                                        sceneRect(drawingListItem);
                                const bool drawingListBelowWhiteboard =
                                        drawingListItem != nullptr &&
                                        drawingListItem->isVisible() &&
                                        whiteboardDrawingListHost != nullptr &&
                                        drawingListItem->parentItem() ==
                                                whiteboardDrawingListHost &&
                                        drawingListRect.top() >=
                                                sceneRect(compactWhiteboardToolbar)
                                                        .bottom() &&
                                        !drawingListRect.intersects(
                                                cameraClosed);
                                const QRectF cameraOpen =
                                        sceneRect(compactCameraFocusToolbar);
                                if (whiteboardOverlay != nullptr) {
                                    whiteboardOverlay->setProperty(
                                            "drawingListOpen", false);
                                    settlePanels();
                                }
                                if (!drawingListBelowWhiteboard ||
                                    cameraOpen != cameraClosed) {
                                    std::cerr
                                            << "drawing list: item="
                                            << (drawingListItem != nullptr)
                                            << " visible="
                                            << (drawingListItem &&
                                                drawingListItem->isVisible())
                                            << " hosted="
                                            << (drawingListItem &&
                                                drawingListItem->parentItem() ==
                                                        whiteboardDrawingListHost)
                                            << " top=" << drawingListRect.top()
                                            << " toolbarBottom="
                                            << sceneRect(compactWhiteboardToolbar)
                                                       .bottom()
                                            << " camera="
                                            << cameraClosed.x() << ","
                                            << cameraClosed.y() << " "
                                            << cameraClosed.width() << "x"
                                            << cameraClosed.height()
                                            << " list=" << drawingListRect.x()
                                            << "," << drawingListRect.width()
                                            << "\n";
                                }
                                const bool compactWhiteboardListSeparated =
                                        drawingListBelowWhiteboard &&
                                        cameraOpen == cameraClosed &&
                                        !drawingListItem->isVisible();
                                QVariant whiteboardCaptureValue;
                                const bool whiteboardViewCaptured =
                                        whiteboardViewport != nullptr &&
                                        QMetaObject::invokeMethod(
                                                whiteboardViewport,
                                                "captureWhiteboardView",
                                                Q_RETURN_ARG(
                                                        QVariant,
                                                        whiteboardCaptureValue));
                                const QVariantMap whiteboardCapture =
                                        whiteboardCaptureValue.toMap();
                                const bool whiteboardPlaced =
                                        whiteboardViewCaptured &&
                                        whiteboard->captureCurrentBoard(
                                                QStringLiteral(
                                                        "Smoke drawing"),
                                                whiteboardCapture) == 0;
                                QCoreApplication::processEvents();
                                QVariant pickedWhiteboard;
                                const bool whiteboardWorldPick =
                                        whiteboardPlaneView != nullptr &&
                                        QMetaObject::invokeMethod(
                                                whiteboardPlaneView,
                                                "pickBoard",
                                                Q_RETURN_ARG(
                                                        QVariant,
                                                        pickedWhiteboard),
                                                Q_ARG(
                                                        QVariant,
                                                        QVariant(
                                                                whiteboardPlaneView
                                                                        ->width()
                                                                * 0.5)),
                                                Q_ARG(
                                                        QVariant,
                                                        QVariant(
                                                                whiteboardPlaneView
                                                                        ->height()
                                                                * 0.5))) &&
                                        pickedWhiteboard.toInt() == 0;
                                const QVariantMap placedBoard =
                                        whiteboard->boards()
                                                .value(0)
                                                .toMap();
                                const QString planeObjectName =
                                        QStringLiteral("whiteboardPlane_")
                                        + placedBoard
                                                  .value(
                                                          QStringLiteral(
                                                                  "id"))
                                                  .toString();
                                QObject *const placedPlane =
                                        root->findChild<QObject *>(
                                                planeObjectName);
                                const QString planeSurfaceObjectName =
                                        QStringLiteral(
                                                "whiteboardPlaneSurface_")
                                        + placedBoard
                                                  .value(
                                                          QStringLiteral(
                                                                  "id"))
                                                  .toString();
                                QObject *const placedPlaneSurface =
                                        root->findChild<QObject *>(
                                                planeSurfaceObjectName);
                                auto *const viewerWindow =
                                        qobject_cast<QQuickWindow *>(root);
                                const double savedYaw =
                                        placedBoard.value(
                                                           QStringLiteral(
                                                                   "yaw"))
                                                .toDouble();
                                const double savedPitch =
                                        placedBoard.value(
                                                           QStringLiteral(
                                                                   "pitch"))
                                                .toDouble();
                                const double savedDistance =
                                        placedBoard.value(
                                                           QStringLiteral(
                                                                   "distance"))
                                                .toDouble();
                                const double savedFieldOfView =
                                        placedBoard.value(
                                                           QStringLiteral(
                                                                   "fieldOfView"))
                                                .toDouble();
                                if (whiteboardViewport != nullptr) {
                                    whiteboardViewport->setProperty(
                                            "orbitYaw", savedYaw + 19.0);
                                    whiteboardViewport->setProperty(
                                            "orbitPitch", savedPitch + 11.0);
                                    whiteboardViewport->setProperty(
                                            "orbitDistance",
                                            savedDistance + 7.0);
                                    whiteboardViewport->setProperty(
                                            "cameraFieldOfView", 71.0);
                                }
                                const bool whiteboardViewRestored =
                                        whiteboardViewport != nullptr &&
                                        QMetaObject::invokeMethod(
                                                whiteboardViewport,
                                                "restoreWhiteboardView",
                                                Q_ARG(
                                                        QVariant,
                                                        QVariant(
                                                                placedBoard)));
                                QCoreApplication::processEvents();
                                const auto waitForWhiteboardFrame = []() {
                                    QEventLoop loop;
                                    QTimer::singleShot(
                                            100, &loop, &QEventLoop::quit);
                                    loop.exec();
                                    QCoreApplication::processEvents();
                                };
                                waitForWhiteboardFrame();
                                const QImage transparentPlaneImage =
                                        viewerWindow != nullptr
                                        ? viewerWindow->grabWindow()
                                        : QImage();
                                const QPointF emptyPlanePoint =
                                        whiteboardPlaneView != nullptr
                                        ? whiteboardPlaneView->mapToScene(
                                                  QPointF(
                                                          whiteboardPlaneView
                                                                  ->width() *
                                                                  0.9,
                                                          whiteboardPlaneView
                                                                  ->height() *
                                                                  0.85))
                                        : QPointF();
                                const bool whiteboardHiddenForTransparency =
                                        whiteboard->setBoardVisible(0, false);
                                waitForWhiteboardFrame();
                                const QImage unobstructedViewerImage =
                                        viewerWindow != nullptr
                                        ? viewerWindow->grabWindow()
                                        : QImage();
                                const bool whiteboardReshownAfterTransparency =
                                        whiteboard->setBoardVisible(0, true);
                                waitForWhiteboardFrame();
                                const auto emptyRegionUnchanged =
                                        [](const QImage &withPlane,
                                           const QImage &withoutPlane,
                                           const QPointF &center) {
                                            if (withPlane.isNull() ||
                                                withoutPlane.isNull() ||
                                                withPlane.size() !=
                                                        withoutPlane.size()) {
                                                return false;
                                            }
                                            const QRect region(
                                                    qRound(center.x()) - 8,
                                                    qRound(center.y()) - 8,
                                                    17,
                                                    17);
                                            const QRect bounded =
                                                    region.intersected(
                                                            withPlane.rect());
                                            if (bounded.size() !=
                                                region.size()) {
                                                return false;
                                            }
                                            for (int y = bounded.top();
                                                 y <= bounded.bottom(); ++y) {
                                                for (int x = bounded.left();
                                                     x <= bounded.right();
                                                     ++x) {
                                                    const QColor first =
                                                            withPlane.pixelColor(
                                                                    x, y);
                                                    const QColor second =
                                                            withoutPlane
                                                                    .pixelColor(
                                                                            x,
                                                                            y);
                                                    if (first != second) {
                                                        return false;
                                                    }
                                                }
                                            }
                                            return true;
                                        };
                                const bool whiteboardTransparency =
                                        placedPlaneSurface != nullptr &&
                                        placedPlaneSurface
                                                        ->property("color")
                                                        .value<QColor>()
                                                        .alpha() == 0 &&
                                        whiteboardHiddenForTransparency &&
                                        whiteboardReshownAfterTransparency &&
                                        emptyRegionUnchanged(
                                                transparentPlaneImage,
                                                unobstructedViewerImage,
                                                emptyPlanePoint);
                                const auto projectedBounds =
                                        [whiteboardPlaneView]() {
                                            QVariant result;
                                            if (whiteboardPlaneView == nullptr ||
                                                !QMetaObject::invokeMethod(
                                                        whiteboardPlaneView,
                                                        "projectedPlaneBounds",
                                                        Q_RETURN_ARG(
                                                                QVariant,
                                                                result),
                                                        Q_ARG(
                                                                QVariant,
                                                                QVariant(0)))) {
                                                return QVariantMap{};
                                            }
                                            return result.toMap();
                                        };
                                const QVariantMap wideProjection =
                                        projectedBounds();
                                const double projectionTolerance = 2.0;
                                const bool exactWideProjection =
                                        wideProjection.value(
                                                              QStringLiteral(
                                                                      "valid"))
                                                .toBool() &&
                                        std::abs(
                                                wideProjection.value(
                                                                      QStringLiteral(
                                                                              "left"))
                                                                .toDouble()) <=
                                                projectionTolerance &&
                                        std::abs(
                                                wideProjection.value(
                                                                      QStringLiteral(
                                                                              "top"))
                                                                .toDouble() -
                                                52.0) <=
                                                projectionTolerance &&
                                        std::abs(
                                                wideProjection.value(
                                                                      QStringLiteral(
                                                                              "right"))
                                                                .toDouble() -
                                                whiteboardPlaneView->width()) <=
                                                projectionTolerance &&
                                        std::abs(
                                                wideProjection.value(
                                                                      QStringLiteral(
                                                                              "bottom"))
                                                                .toDouble() -
                                                whiteboardPlaneView->height()) <=
                                                projectionTolerance;
                                const int originalWindowWidth =
                                        viewerWindow != nullptr
                                        ? viewerWindow->width() : 0;
                                const int originalWindowHeight =
                                        viewerWindow != nullptr
                                        ? viewerWindow->height() : 0;
                                if (viewerWindow != nullptr) {
                                    viewerWindow->setWidth(1240);
                                    viewerWindow->setHeight(620);
                                    QCoreApplication::processEvents();
                                    QCoreApplication::processEvents();
                                }
                                const QVariantMap compactProjection =
                                        projectedBounds();
                                const bool exactCompactProjection =
                                        compactProjection.value(
                                                                 QStringLiteral(
                                                                         "valid"))
                                                .toBool() &&
                                        std::abs(
                                                compactProjection.value(
                                                                         QStringLiteral(
                                                                                 "left"))
                                                        .toDouble()) <=
                                                projectionTolerance &&
                                        std::abs(
                                                compactProjection.value(
                                                                         QStringLiteral(
                                                                                 "top"))
                                                        .toDouble() -
                                                52.0) <=
                                                projectionTolerance &&
                                        std::abs(
                                                compactProjection.value(
                                                                         QStringLiteral(
                                                                                 "right"))
                                                        .toDouble() -
                                                whiteboardPlaneView->width()) <=
                                                projectionTolerance &&
                                        std::abs(
                                                compactProjection.value(
                                                                         QStringLiteral(
                                                                                 "bottom"))
                                                        .toDouble() -
                                                whiteboardPlaneView->height()) <=
                                                projectionTolerance;
                                if (viewerWindow != nullptr) {
                                    viewerWindow->setWidth(
                                            originalWindowWidth);
                                    viewerWindow->setHeight(
                                            originalWindowHeight);
                                    QCoreApplication::processEvents();
                                    QCoreApplication::processEvents();
                                }
                                const bool whiteboardFreeMode =
                                        whiteboardViewport != nullptr &&
                                        QMetaObject::invokeMethod(
                                                whiteboardViewport,
                                                "enableFreeCamera");
                                QCoreApplication::processEvents();
                                const bool whiteboardDetached =
                                        whiteboardFreeMode &&
                                        whiteboardViewport
                                                        ->property(
                                                                "exactWhiteboardBoardIndex")
                                                        .toInt() == -1 &&
                                        whiteboardViewport
                                                        ->property(
                                                                "cameraFieldOfView")
                                                        .toDouble() == 55.0;
                                QVariant whiteboardPlaneFocusEnabled;
                                const bool whiteboardFreePlaneDetached =
                                        whiteboardDetached &&
                                        QMetaObject::invokeMethod(
                                                whiteboardViewport,
                                                "whiteboardPlaneFocusEnabled",
                                                Q_RETURN_ARG(
                                                        QVariant,
                                                        whiteboardPlaneFocusEnabled)) &&
                                        !whiteboardPlaneFocusEnabled.toBool();
                                const bool whiteboardTargetRefocused =
                                        whiteboardViewport != nullptr &&
                                        QMetaObject::invokeMethod(
                                                whiteboardViewport,
                                                "focusLastObject");
                                QCoreApplication::processEvents();
                                const bool whiteboardExactProjection =
                                        whiteboardViewRestored &&
                                        placedBoard.value(
                                                           QStringLiteral(
                                                                   "projectionVersion"))
                                                        .toInt() == 1 &&
                                        placedBoard.value(
                                                           QStringLiteral(
                                                                   "projection"))
                                                        .toString() ==
                                                QStringLiteral(
                                                        "perspective-vertical") &&
                                        whiteboardViewport
                                                        ->property(
                                                                "exactWhiteboardBoardIndex")
                                                        .toInt() == 0 &&
                                        whiteboardViewport
                                                        ->property(
                                                                "exactWhiteboardBoardId")
                                                        .toString() ==
                                                placedBoard.value(
                                                           QStringLiteral(
                                                                   "id"))
                                                        .toString() &&
                                        whiteboardDetached &&
                                        whiteboardTargetRefocused &&
                                        std::abs(
                                                whiteboardViewport
                                                        ->property("orbitYaw")
                                                        .toDouble() -
                                                savedYaw) <= 0.0001 &&
                                        std::abs(
                                                whiteboardViewport
                                                        ->property("orbitPitch")
                                                        .toDouble() -
                                                savedPitch) <= 0.0001 &&
                                        std::abs(
                                                whiteboardViewport
                                                        ->property(
                                                                "orbitDistance")
                                                        .toDouble() -
                                                savedDistance) <= 0.0001 &&
                                        std::abs(
                                                whiteboardViewport
                                                        ->property(
                                                                "cameraFieldOfView")
                                                        .toDouble() -
                                                savedFieldOfView) <= 0.0001 &&
                                        whiteboardFreePlaneDetached &&
                                        exactWideProjection &&
                                        exactCompactProjection;
                                const bool whiteboardPlaneState =
                                        whiteboardPlaced &&
                                        whiteboardExactProjection &&
                                        whiteboardTransparency &&
                                        whiteboardWorldPick &&
                                        whiteboard->count() == 0 &&
                                        whiteboard->boardCount() == 1 &&
                                        whiteboardPlaneRepeater != nullptr &&
                                        whiteboardPlaneRepeater
                                                        ->property("count")
                                                        .toInt() == 1 &&
                                        whiteboardDrawingRepeater
                                                        ->property("count")
                                                        .toInt() == 0 &&
                                        whiteboardDrawingList != nullptr &&
                                        placedPlane != nullptr &&
                                        whiteboard->setBoardVisible(0, false);
                                QCoreApplication::processEvents();
                                const bool planeInactiveWhenHidden =
                                        whiteboard->visibleBoards().isEmpty();
                                const int hiddenRepeaterCount =
                                        whiteboardPlaneRepeater
                                                ->property("count")
                                                .toInt();
                                const bool hiddenRole =
                                        !whiteboard->boards()
                                                 .value(0)
                                                 .toMap()
                                                 .value(
                                                         QStringLiteral(
                                                                 "visible"))
                                                 .toBool();
                                const bool whiteboardHiddenState =
                                        whiteboardPlaneState &&
                                        planeInactiveWhenHidden &&
                                        hiddenRepeaterCount == 0 &&
                                        hiddenRole &&
                                        whiteboard->boardCount() == 1;
                                const bool whiteboardShownAgain =
                                        whiteboard->setBoardVisible(0, true);
                                QCoreApplication::processEvents();
                                whiteboard->setActive(false);
                                QCoreApplication::processEvents();
                                const bool inactiveWhiteboardActionTextFits =
                                        buttonTextFits(whiteboardModeToggle) &&
                                        buttonTextFits(
                                                whiteboardInactiveListButton);
                                const bool whiteboardModeThemeContrast =
                                        whiteboardModeToggleLabel != nullptr &&
                                        whiteboardModeToggleLabel
                                                        ->property("color")
                                                        .value<QColor>() ==
                                                QColor(QStringLiteral(
                                                        "#f0f3ef"));
                                const bool whiteboardIntegrated =
                                        whiteboardActiveState &&
                                        compactWhiteboardToolbarsSeparated &&
                                        compactWhiteboardListSeparated &&
                                        whiteboardToolThemeContrast &&
                                        whiteboardModeThemeContrast &&
                                        whiteboardHiddenState &&
                                        whiteboardShownAgain &&
                                        whiteboardPlaneRepeater
                                                        ->property("count")
                                                        .toInt() == 1 &&
                                        !whiteboardModeToggle
                                                 ->property("checked")
                                                 .toBool() &&
                                        !whiteboardDrawingInput
                                                 ->property("enabled")
                                                 .toBool() &&
                                        whiteboardActionTextFits &&
                                        inactiveWhiteboardActionTextFits &&
                                        whiteboard->count() == 0 &&
                                        whiteboard->boardCount() == 1 &&
                                        whiteboardDrawingRepeater
                                                        ->property("count")
                                                        .toInt() == 0 &&
                                        VisibleModelCount(visualModels) ==
                                                initialVisibleVisualModels;

                                QTemporaryDir imageExportDirectory;
                                const QString backgroundImagePath =
                                        imageExportDirectory.filePath(
                                                QStringLiteral(
                                                        "board-background.png"));
                                QVariant backgroundExportStarted;
                                const bool backgroundExportInvoked =
                                        imageExportDirectory.isValid() &&
                                        whiteboardViewport != nullptr &&
                                        whiteboard->setBoardVisible(0, false) &&
                                        QMetaObject::invokeMethod(
                                                whiteboardViewport,
                                                "exportWhiteboardBackground",
                                                Q_RETURN_ARG(
                                                        QVariant,
                                                        backgroundExportStarted),
                                                Q_ARG(QVariant, QVariant(0)),
                                                Q_ARG(
                                                        QVariant,
                                                                QVariant(
                                                                        QUrl::fromLocalFile(
                                                                        backgroundImagePath))));
                                const bool exportStartedState =
                                        backgroundExportStarted.toBool();
                                const bool exportBusyState =
                                        whiteboardViewport
                                                ->property(
                                                        "exportingWhiteboardImage")
                                                .toBool();
                                auto *const exportOverlay =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "whiteboardOverlay")));
                                auto *const exportHeader =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "raceViewerHeader")));
                                auto *const exportDock =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "playbackDock")));
                                const bool exportOverlayHidden =
                                        exportOverlay != nullptr &&
                                        !exportOverlay->isVisible();
                                // The export grabs the race view; the
                                // header and playback panels are not in it.
                                auto *const exportedView =
                                        qobject_cast<QQuickItem *>(
                                                whiteboardViewport);
                                const bool exportHeaderHidden =
                                        exportHeader != nullptr &&
                                        exportedView != nullptr &&
                                        !exportedView->isAncestorOf(
                                                exportHeader);
                                const bool exportDockHidden =
                                        exportDock != nullptr &&
                                        exportedView != nullptr &&
                                        !exportedView->isAncestorOf(
                                                exportDock);
                                const bool exportPlaneMode =
                                        whiteboardPlaneView != nullptr &&
                                        whiteboardPlaneView
                                                ->property("exportMode")
                                                .toBool();
                                const bool exportForcedPlane =
                                        whiteboardPlaneRepeater != nullptr &&
                                        whiteboardPlaneRepeater
                                                        ->property("count")
                                                        .toInt() == 1;
                                const bool exportCaptureState =
                                        backgroundExportInvoked &&
                                        exportStartedState &&
                                        exportBusyState &&
                                        exportOverlayHidden &&
                                        exportHeaderHidden &&
                                        exportDockHidden &&
                                        exportPlaneMode &&
                                        exportForcedPlane;
                                QEventLoop imageExportLoop;
                                QTimer::singleShot(
                                        800,
                                        &imageExportLoop,
                                        &QEventLoop::quit);
                                imageExportLoop.exec();
                                const QImage backgroundImage(
                                        backgroundImagePath);
                                auto *const postExportViewport =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "raceViewport")));
                                auto *const postExportPlaneView =
                                        qobject_cast<QQuickItem *>(
                                                root->findChild<QObject *>(
                                                        QStringLiteral(
                                                                "whiteboardPlaneView")));
                                const bool fullBackgroundExportValid =
                                        exportCaptureState &&
                                        postExportViewport != nullptr &&
                                        !postExportViewport
                                                 ->property(
                                                         "exportingWhiteboardImage")
                                                 .toBool() &&
                                        postExportPlaneView != nullptr &&
                                        !postExportPlaneView
                                                 ->property("exportMode")
                                                 .toBool() &&
                                        postExportPlaneView
                                                        ->property(
                                                                "forcedBoardIndex")
                                                        .toInt() == -1 &&
                                        QFileInfo(backgroundImagePath).size() >
                                                0 &&
                                        !backgroundImage.isNull() &&
                                        backgroundImage.width() ==
                                                qRound(
                                                        postExportViewport
                                                                ->width()) &&
                                        backgroundImage.height() ==
                                                qRound(
                                                        postExportViewport
                                                                ->height()) &&
                                        whiteboard->operationMessage().contains(
                                                QStringLiteral(
                                                        "with background exported"));
                                const bool whiteboardVisibilityRestored =
                                        whiteboard->setBoardVisible(0, true);
                                whiteboard->setActive(true);
                                const bool pickupViewRestored =
                                        whiteboardViewport != nullptr &&
                                        QMetaObject::invokeMethod(
                                                whiteboardViewport,
                                                "restoreWhiteboardView",
                                                Q_ARG(
                                                        QVariant,
                                                        QVariant(placedBoard)));
                                QCoreApplication::processEvents();
                                const QVector3D cameraBeforePickup =
                                        viewCamera != nullptr
                                        ? viewCamera
                                                  ->property("scenePosition")
                                                  .value<QVector3D>()
                                        : QVector3D();
                                const bool pickupInvoked =
                                        pickupViewRestored &&
                                        whiteboardPickUpButton != nullptr &&
                                        whiteboardPickUpButton
                                                ->property("enabled").toBool() &&
                                        QMetaObject::invokeMethod(
                                                whiteboardPickUpButton,
                                                "clicked");
                                QCoreApplication::processEvents();
                                QCoreApplication::processEvents();
                                const QVector3D cameraAfterPickup =
                                        viewCamera != nullptr
                                        ? viewCamera
                                                  ->property("scenePosition")
                                                  .value<QVector3D>()
                                        : QVector3D();
                                const bool pickupPreservesFreeCamera =
                                        pickupInvoked &&
                                        whiteboardViewport
                                                ->property("freeCamera")
                                                .toBool() &&
                                        (cameraAfterPickup - cameraBeforePickup)
                                                        .length() < 0.001f &&
                                        whiteboard->boardCount() == 0 &&
                                        whiteboard->count() == 2;

                                if (viewer.loaded() &&
                                    !viewer.loading()) {
                                    QObject *const currentRoot =
                                            engine.rootObjects().isEmpty()
                                            ? nullptr
                                            : engine.rootObjects().front();
                                    auto *const currentWindow =
                                            qobject_cast<QQuickWindow *>(currentRoot);
                                    const auto invokeCurrentManualKey =
                                            [currentRoot](
                                                    Qt::Key key,
                                                    bool active,
                                                    bool autoRepeat = false) {
                                                QObject *const keys = currentRoot == nullptr
                                                        ? nullptr
                                                        : currentRoot->findChild<QObject *>(
                                                                  QStringLiteral("raceControls"));
                                                if (keys == nullptr) {
                                                    return false;
                                                }
                                                bool handled = false;
                                                const bool invoked = QMetaObject::invokeMethod(
                                                        keys, "handleKey", Q_RETURN_ARG(bool, handled),
                                                        Q_ARG(int, static_cast<int>(key)), Q_ARG(int, 0),
                                                        Q_ARG(bool, active), Q_ARG(bool, autoRepeat));
                                                return invoked && handled;
                                            };
                                    QObject *const currentViewport =
                                            currentRoot->findChild<QObject *>(
                                                    QStringLiteral(
                                                            "raceViewport"));
                                    auto *const currentManualInputFocus =
                                            qobject_cast<QQuickItem *>(
                                                    currentRoot->findChild<QObject *>(
                                                            QStringLiteral(
                                                                    "manualInputFocus")));
                                    const auto sendCameraKeyPhase =
                                            [currentManualInputFocus, currentWindow](
                                                    QEvent::Type type,
                                                    int key,
                                                    Qt::KeyboardModifiers modifiers) {
                                                if (currentManualInputFocus ==
                                                    nullptr) {
                                                    return false;
                                                }
                                                QKeyEvent event(type, key, modifiers);
                                                QCoreApplication::sendEvent(
                                                        currentWindow,
                                                        &event);
                                                QCoreApplication::processEvents();
                                                return event.isAccepted();
                                            };
                                    const auto sendCameraKey =
                                            [&sendCameraKeyPhase](
                                                    int key,
                                                    Qt::KeyboardModifiers modifiers) {
                                                return sendCameraKeyPhase(
                                                               QEvent::KeyPress,
                                                               key,
                                                               modifiers) &&
                                                        sendCameraKeyPhase(
                                                               QEvent::KeyRelease,
                                                               key,
                                                               modifiers);
                                            };
                                    if (currentViewport != nullptr &&
                                        currentManualInputFocus != nullptr) {
                                        const bool savedTakeOver = viewer.takeOverOnInput();
                                        const bool savedWhiteboardActive = viewer.whiteboard()->active();
                                        viewer.whiteboard()->setActive(false);
                                        currentViewport->setProperty("freeCamera", false);
                                        currentViewport->setProperty("orbitalCamera", true);
                                        viewer.setTakeOverOnInput(false);
                                        currentManualInputFocus->setFocus(false);
                                        const QPointF click = currentManualInputFocus->mapToScene(
                                                QPointF(currentManualInputFocus->width() * 0.25,
                                                        currentManualInputFocus->height() * 0.65));
                                        QMouseEvent press(QEvent::MouseButtonPress, click,
                                                currentWindow->mapToGlobal(click.toPoint()),
                                                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                        QCoreApplication::sendEvent(currentWindow, &press);
                                        QMouseEvent release(QEvent::MouseButtonRelease, click,
                                                currentWindow->mapToGlobal(click.toPoint()),
                                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                        QCoreApplication::sendEvent(currentWindow, &release);
                                        QCoreApplication::processEvents();
                                        const bool rowNear =
                                                sendCameraKey(
                                                        Qt::Key_2,
                                                        Qt::NoModifier) &&
                                                viewer.cameraPreset() == 2 &&
                                                !currentViewport
                                                         ->property("freeCamera")
                                                         .toBool() &&
                                                currentViewport
                                                        ->property(
                                                                "carCameraActive")
                                                        .toBool();
                                        const bool keypadInternal =
                                                sendCameraKey(
                                                        Qt::Key_3,
                                                        Qt::KeypadModifier) &&
                                                viewer.cameraPreset() == 3 &&
                                                viewer.hideSelectedCar() &&
                                                !currentViewport
                                                         ->property("freeCamera")
                                                         .toBool();
                                        const bool keypadFar =
                                                sendCameraKey(
                                                        Qt::Key_1,
                                                        Qt::KeypadModifier) &&
                                                viewer.cameraPreset() == 1 &&
                                                !viewer.hideSelectedCar() &&
                                                !currentViewport
                                                         ->property("freeCamera")
                                                         .toBool();
                                        const bool firstFree =
                                                sendCameraKey(
                                                        Qt::Key_7,
                                                        Qt::NoModifier) &&
                                                currentViewport
                                                        ->property("freeCamera")
                                                        .toBool();
                                        const QVector3D repeatedFreePosition =
                                                currentViewport
                                                        ->property(
                                                                "freeCameraPosition")
                                                        .value<QVector3D>();
                                        const bool repeatedFree =
                                                sendCameraKey(
                                                        Qt::Key_7,
                                                        Qt::NoModifier) &&
                                                currentViewport
                                                        ->property("freeCamera")
                                                        .toBool() &&
                                                currentViewport
                                                                ->property(
                                                                        "freeCameraPosition")
                                                                .value<QVector3D>() ==
                                                        repeatedFreePosition;
                                        viewer.setCameraPreset(1);
                                        const bool restoredFar =
                                                QMetaObject::invokeMethod(
                                                        currentViewport,
                                                        "focusCurrentCar") &&
                                                viewer.cameraPreset() == 1 &&
                                                !currentViewport
                                                         ->property("freeCamera")
                                                         .toBool();
                                        cameraShortcutKeysValid =
                                                rowNear && keypadInternal &&
                                                keypadFar && firstFree &&
                                                repeatedFree && restoredFar;
                                        if (!cameraShortcutKeysValid) {
                                            std::cerr << "Camera routing focus="
                                                      << (currentWindow->activeFocusItem()
                                                          ? currentWindow->activeFocusItem()->objectName().toStdString()
                                                          : "none")
                                                      << " keys=" << rowNear << keypadInternal
                                                      << keypadFar << firstFree << repeatedFree
                                                      << restoredFar << '\n';
                                        }
                                        viewer.setTakeOverOnInput(savedTakeOver);
                                        viewer.whiteboard()->setActive(savedWhiteboardActive);
                                    }
                                    viewer.startManualDrive();
                                    const bool driveClicked =
                                            viewer.manualDriving() &&
                                            currentViewport != nullptr &&
                                            QMetaObject::invokeMethod(
                                                    currentViewport,
                                                    "focusCurrentCar");
                                    QCoreApplication::processEvents();
                                    const bool driveFocusedRealCar =
                                            driveClicked &&
                                            viewer.manualDriving() &&
                                            viewer.selectedRunId() ==
                                                    QStringLiteral("manual") &&
                                            currentViewport != nullptr &&
                                            !currentViewport
                                                     ->property("freeCamera")
                                                     .toBool() &&
                                            currentViewport
                                                            ->property(
                                                                    "cameraFocusMode")
                                                            .toString() ==
                                                    QStringLiteral("preset") &&
                                            currentViewport
                                                    ->property(
                                                            "carCameraActive")
                                                    .toBool();
                                    QCoreApplication::processEvents();
                                    QObject *const currentSelectedCarRoot =
                                            currentRoot->findChild<QObject *>(
                                                    QStringLiteral(
                                                            "selectedRunCarRoot"));
                                    const QList<QObject *>
                                            currentSelectedFilledModels =
                                                    currentRoot
                                                            ->findChildren<
                                                                    QObject *>(
                                                                    QStringLiteral(
                                                                            "selectedRunCarFilledModel"));
                                    selectedCarRenderingValid =
                                            driveFocusedRealCar &&
                                            currentSelectedCarRoot != nullptr &&
                                            currentSelectedCarRoot
                                                    ->property("visible")
                                                    .toBool() &&
                                            (currentSelectedCarRoot
                                                             ->property(
                                                                     "position")
                                                             .value<QVector3D>() -
                                             viewer.carPosition())
                                                            .lengthSquared() <
                                                    0.0000001f &&
                                            ModelsHaveState(
                                                    currentSelectedFilledModels,
                                                    static_cast<int>(
                                                            viewer.ellipsoidCount()),
                                                    true);
                                    if (driveFocusedRealCar &&
                                        currentViewport != nullptr &&
                                        currentManualInputFocus != nullptr) {
                                        const bool switchedToFree =
                                                sendCameraKey(
                                                        Qt::Key_7,
                                                        Qt::NoModifier) &&
                                                currentViewport
                                                        ->property("freeCamera")
                                                        .toBool() &&
                                                !viewer.manualLeft() &&
                                                !viewer.manualRight() &&
                                                !viewer.manualAccelerate() &&
                                                !viewer.manualBrake();
                                        const QVector3D positionBeforeMovement =
                                                currentViewport
                                                        ->property(
                                                                "freeCameraPosition")
                                                        .value<QVector3D>();
                                        const bool forwardPressed =
                                                sendCameraKeyPhase(
                                                        QEvent::KeyPress,
                                                        Qt::Key_W,
                                                        Qt::NoModifier) &&
                                                currentViewport
                                                        ->property(
                                                                "freeMoveForward")
                                                        .toBool() &&
                                                !viewer.manualAccelerate();
                                        const double movementStart =
                                                currentViewport
                                                        ->property(
                                                                "freeMoveStartedAt")
                                                        .toDouble();
                                        QVariant movementStepped;
                                        const bool movementAdvanced =
                                                movementStart > 0.0 &&
                                                QMetaObject::invokeMethod(
                                                        currentViewport,
                                                        "stepFreeCameraMovement",
                                                        Q_RETURN_ARG(
                                                                QVariant,
                                                                movementStepped),
                                                        Q_ARG(
                                                                QVariant,
                                                                QVariant(
                                                                        movementStart +
                                                                        1000.0))) &&
                                                movementStepped.toBool() &&
                                                (currentViewport
                                                                 ->property(
                                                                         "freeCameraPosition")
                                                                 .value<QVector3D>() -
                                                 positionBeforeMovement)
                                                                .lengthSquared() >
                                                        0.000001f &&
                                                !viewer.manualAccelerate();
                                        const bool forwardReleased =
                                                sendCameraKeyPhase(
                                                        QEvent::KeyRelease,
                                                        Qt::Key_W,
                                                        Qt::NoModifier) &&
                                                !currentViewport
                                                         ->property(
                                                                 "freeMoveForward")
                                                         .toBool() &&
                                                !viewer.manualAccelerate();
                                        const bool arrowPressed =
                                                sendCameraKeyPhase(
                                                        QEvent::KeyPress,
                                                        Qt::Key_Left,
                                                        Qt::NoModifier) &&
                                                currentViewport
                                                        ->property(
                                                                "freeMoveLeft")
                                                        .toBool() &&
                                                !viewer.manualLeft();
                                        const QVector3D arrowStartPosition =
                                                currentViewport
                                                        ->property(
                                                                "freeCameraPosition")
                                                        .value<QVector3D>();
                                        const double arrowMovementStart =
                                                currentViewport
                                                        ->property(
                                                                "freeMoveStartedAt")
                                                        .toDouble();
                                        QVariant arrowMovementStepped;
                                        const bool arrowMovedSideways =
                                                arrowPressed &&
                                                arrowMovementStart > 0.0 &&
                                                QMetaObject::invokeMethod(
                                                        currentViewport,
                                                        "stepFreeCameraMovement",
                                                        Q_RETURN_ARG(
                                                                QVariant,
                                                                arrowMovementStepped),
                                                        Q_ARG(
                                                                QVariant,
                                                                QVariant(
                                                                        arrowMovementStart +
                                                                        1000.0))) &&
                                                arrowMovementStepped.toBool() &&
                                                (currentViewport
                                                                 ->property(
                                                                         "freeCameraPosition")
                                                                 .value<QVector3D>() -
                                                 arrowStartPosition)
                                                                .lengthSquared() >
                                                        0.000001f;
                                        const bool arrowReleased =
                                                sendCameraKeyPhase(
                                                        QEvent::KeyRelease,
                                                        Qt::Key_Left,
                                                        Qt::NoModifier) &&
                                                !currentViewport
                                                         ->property(
                                                                 "freeMoveLeft")
                                                         .toBool() &&
                                                !viewer.manualLeft();
                                        freeCameraManualRoutingValid =
                                                switchedToFree &&
                                                forwardPressed &&
                                                movementAdvanced &&
                                                forwardReleased &&
                                                arrowPressed &&
                                                arrowMovedSideways &&
                                                arrowReleased;
                                        viewer.setCameraPreset(1);
                                        QMetaObject::invokeMethod(
                                                currentViewport,
                                                "focusCurrentCar");
                                        QCoreApplication::processEvents();
                                    }
                                    const bool enterRespawn =
                                            invokeCurrentManualKey(
                                                    Qt::Key_Enter, true);
                                    QEventLoop enterRespawnLoop;
                                    QTimer::singleShot(
                                            30,
                                            &enterRespawnLoop,
                                            &QEventLoop::quit);
                                    enterRespawnLoop.exec();
                                    const bool enterRespawnExecuted =
                                            viewer.currentInputScript().count(
                                                    QStringLiteral(
                                                            "press enter")) ==
                                                    1;
                                    const bool releaseDidNotRepeat =
                                            invokeCurrentManualKey(
                                                    Qt::Key_Enter, false) &&
                                            viewer.currentInputScript().count(
                                                    QStringLiteral(
                                                            "press enter")) ==
                                                    1;
                                    const bool autoRepeatIgnored =
                                            invokeCurrentManualKey(
                                                    Qt::Key_Enter,
                                                    true,
                                                    true) &&
                                            viewer.currentInputScript().count(
                                                    QStringLiteral(
                                                            "press enter")) ==
                                                    1;
                                    const bool deleteGaveUp =
                                            invokeCurrentManualKey(
                                                    Qt::Key_Delete, true) &&
                                            !viewer.manualDriving() &&
                                            viewer.playing() &&
                                            viewer.selectedRunId() ==
                                                    QStringLiteral("preview") &&
                                            viewer.timeMs() < 100;
                                    viewer.pause();
                                    viewer.startManualDrive();
                                    QCoreApplication::processEvents();
                                    const bool backspaceRespawn =
                                            invokeCurrentManualKey(
                                                    Qt::Key_Backspace,
                                                    true);
                                    QEventLoop backspaceRespawnLoop;
                                    QTimer::singleShot(
                                            30,
                                            &backspaceRespawnLoop,
                                            &QEventLoop::quit);
                                    backspaceRespawnLoop.exec();
                                    const bool backspaceRespawnExecuted =
                                            viewer.currentInputScript().count(
                                                    QStringLiteral(
                                                            "press enter")) ==
                                                    1;
                                    viewer.stopManualDrive();
                                    QCoreApplication::processEvents();
                                    for (const auto &[name, ok] : std::initializer_list<std::pair<const char *, bool>>{
                                                 {"cameraShortcutKeysValid", cameraShortcutKeysValid},
                                                 {"freeCameraManualRoutingValid", freeCameraManualRoutingValid},
                                                 {"selectedCarRenderingValid", selectedCarRenderingValid},
                                                 {"driveFocusedRealCar", driveFocusedRealCar},
                                                 {"enterRespawn", enterRespawn},
                                                 {"enterRespawnExecuted", enterRespawnExecuted},
                                                 {"releaseDidNotRepeat", releaseDidNotRepeat},
                                                 {"autoRepeatIgnored", autoRepeatIgnored},
                                                 {"deleteGaveUp", deleteGaveUp},
                                                 {"backspaceRespawn", backspaceRespawn},
                                                 {"backspaceRespawnExecuted", backspaceRespawnExecuted},
                                                 {"stillManualDriving", !viewer.manualDriving()}})
                                        if (!ok) std::cerr << "manual action keys: failed " << name << '\n';
                                    manualActionKeysValid =
                                            cameraShortcutKeysValid &&
                                            freeCameraManualRoutingValid &&
                                            selectedCarRenderingValid &&
                                            driveFocusedRealCar &&
                                            enterRespawn &&
                                            enterRespawnExecuted &&
                                            releaseDidNotRepeat &&
                                            autoRepeatIgnored &&
                                            deleteGaveUp &&
                                            backspaceRespawn &&
                                            backspaceRespawnExecuted &&
                                            !viewer.manualDriving();
                                }

                                completed = true;
                                exitCode =
                                        geometryAttached && rootsVisible &&
                                                        carDelegatesStable &&
                                                        worldDragValid &&
                                                        undoRedoValid &&
                                                        whiteboardUndoValid &&
                                                        initialModelState &&
                                                        carColorStyleValid &&
                                                        bestSelectedInitially &&
                                                        captureUsesWholeTick &&
                                                        onlyBestSelected &&
                                                        neutralModeState &&
                                                        collisionModeState &&
                                                        materialDebugState &&
                                                        wireframeState &&
                                                        restoredState &&
                                                        mapViewValid &&
                                                        optimizedRenderState &&
                                                        daylightEnvironment &&
                                                        loadedSceneThemeInvariant &&
                                                        trajectoryPreviewUiValid &&
                                                        improvementTrajectoryUiValid &&
                                                        clearPreviewTrajectoriesUiValid &&
                                                        checkpointSplitOverlayUiValid &&
                                                        allTrajectoryModelsRendered &&
                                                        copyCurrentRaceInputsValid &&
                                                        editorStructure &&
                                                        cameraShortcutKeysValid &&
                                                        manualActionKeysValid &&
                                                        whiteboardIntegrated &&
                                                        fullBackgroundExportValid &&
                                                        whiteboardVisibilityRestored &&
                                                        pickupPreservesFreeCamera
                                                ? 0
                                                : 1;
                                if (exitCode != 0) {
                                    // which of the checks above failed, by name (the line below prints only some values)
                                    std::cerr << "viewer run switching: failed checks:";
                                    for (const auto &[name, ok] : std::initializer_list<std::pair<const char *, bool>>{
                                            {"geometryAttached", geometryAttached},
                                            {"rootsVisible", rootsVisible},
                                            {"carDelegatesStable", carDelegatesStable},
                                            {"worldDragValid", worldDragValid},
                                            {"undoRedoValid", undoRedoValid},
                                            {"whiteboardUndoValid", whiteboardUndoValid},
                                            {"initialModelState", initialModelState},
                                            {"carColorStyleValid", carColorStyleValid},
                                            {"bestSelectedInitially", bestSelectedInitially},
                                            {"captureUsesWholeTick", captureUsesWholeTick},
                                            {"onlyBestSelected", onlyBestSelected},
                                            {"neutralModeState", neutralModeState},
                                            {"collisionModeState", collisionModeState},
                                            {"materialDebugState", materialDebugState},
                                            {"wireframeState", wireframeState},
                                            {"restoredState", restoredState},
                                            {"mapViewValid", mapViewValid},
                                            {"optimizedRenderState", optimizedRenderState},
                                            {"daylightEnvironment", daylightEnvironment},
                                            {"loadedSceneThemeInvariant", loadedSceneThemeInvariant},
                                            {"trajectoryPreviewUiValid", trajectoryPreviewUiValid},
                                            {"improvementTrajectoryUiValid", improvementTrajectoryUiValid},
                                            {"clearPreviewTrajectoriesUiValid", clearPreviewTrajectoriesUiValid},
                                            {"checkpointSplitOverlayUiValid", checkpointSplitOverlayUiValid},
                                            {"allTrajectoryModelsRendered", allTrajectoryModelsRendered},
                                            {"copyCurrentRaceInputsValid", copyCurrentRaceInputsValid},
                                            {"editorStructure", editorStructure},
                                            {"cameraShortcutKeysValid", cameraShortcutKeysValid},
                                            {"manualActionKeysValid", manualActionKeysValid},
                                            {"whiteboardIntegrated", whiteboardIntegrated},
                                            {"fullBackgroundExportValid", fullBackgroundExportValid},
                                            {"whiteboardVisibilityRestored", whiteboardVisibilityRestored},
                                            {"pickupPreservesFreeCamera", pickupPreservesFreeCamera}})
                                        if (!ok) std::cerr << ' ' << name;
                                    std::cerr << '\n';
                                    std::cerr
                                            << "viewer run switching failed: "
                                               "geometry="
                                            << geometryAttached
                                            << ", roots=" << carRoots.size()
                                            << ", filledModels="
                                            << carFilledModels.size()
                                            << ", filledMaterials="
                                            << carFilledMaterials.size()
                                            << ", wireModels="
                                            << carWireModels.size()
                                            << ", triangles="
                                            << viewer.triangleCount()
                                            << ", expectedModels="
                                            << expectedCarModels
                                            << ", initial=" << initialModelState
                                            << ", carColor=" << carColorStyleValid
                                            << ", bestInitial="
                                            << bestSelectedInitially
                                            << ", onlyBestSelected="
                                            << onlyBestSelected
                                            << ", copyCurrentRaceInputs="
                                            << copyCurrentRaceInputsValid
                                            << ", trajectoryPreview="
                                            << trajectoryPreviewUiValid
                                            << "/"
                                            << viewer.trajectoryCount()
                                            << "/"
                                            << improvementTrajectoryUiValid
                                            << "/clear="
                                            << clearPreviewTrajectoriesUiValid
                                            << "/splits="
                                            << checkpointSplitOverlayUiValid
                                            << "/"
                                            << allTrajectoryModelsRendered
                                            << "/"
                                            << allTrajectoryModels.size()
                                            << "/"
                                            << allThroughBlocksPathModels
                                                       .size()
                                            << "/"
                                            << (copyCurrentRaceInputsButton !=
                                                                nullptr
                                                        ? copyCurrentRaceInputsButton
                                                                  ->property(
                                                                          "enabled")
                                                                  .toBool()
                                                        : false)
                                            << " script='"
                                            << controller.baseInputScript()
                                                       .toStdString()
                                            << "'"
                                            << ", collisionMode="
                                            << collisionModeState
                                            << ", neutralMode="
                                            << neutralModeState
                                            << ", materialDebug="
                                            << materialDebugState
                                            << ", wireframe=" << wireframeState
                                            << ", restored=" << restoredState
                                            << ", whiteboard="
                                            << whiteboardActiveState << "/"
                                            << whiteboardIntegrated << "("
                                            << compactWhiteboardToolbarsSeparated
                                            << "/"
                                            << compactWhiteboardListSeparated
                                            << "/"
                                            << whiteboardActionTextFits
                                            << "/w="
                                            << (whiteboardToolbar
                                                        ? whiteboardToolbar
                                                                  ->width()
                                                        : -1.0)
                                            << ")/"
                                            << whiteboardToolThemeContrast << "/"
                                            << whiteboardModeThemeContrast << "/"
                                            << whiteboard->count()
                                            << "/placed="
                                            << whiteboardPlaced
                                            << "/plane="
                                            << whiteboardPlaneState
                                            << "/worldPick="
                                            << whiteboardWorldPick
                                            << "/hidden="
                                            << whiteboardHiddenState
                                            << "/boards="
                                            << whiteboard->boardCount()
                                            << "/repeater="
                                            << (whiteboardPlaneRepeater
                                                        ? whiteboardPlaneRepeater
                                                                  ->property(
                                                                          "count")
                                                                  .toInt()
                                                        : -1)
                                            << "/planeObject="
                                            << (placedPlane != nullptr)
                                            << "/hiddenObject="
                                            << planeInactiveWhenHidden
                                            << "/hiddenRepeater="
                                            << hiddenRepeaterCount
                                            << "/hiddenRole="
                                            << hiddenRole
                                            << "/modelVisible="
                                            << whiteboard->boards()
                                                       .value(0)
                                                       .toMap()
                                                       .value(
                                                               QStringLiteral(
                                                                       "visible"))
                                                       .toBool()
                                            << "/shownAgain="
                                            << whiteboardShownAgain
                                            << "/pickup="
                                            << pickupPreservesFreeCamera
                                            << "/pickupInvoked="
                                            << pickupInvoked
                                            << "/pickupView="
                                            << pickupViewRestored
                                            << "/free="
                                            << (whiteboardViewport
                                                        ? whiteboardViewport
                                                                  ->property(
                                                                          "freeCamera")
                                                                  .toBool()
                                                        : false)
                                            << "/cameraDelta="
                                            << (cameraAfterPickup -
                                                cameraBeforePickup)
                                                       .length()
                                            << "/imageExport="
                                            << fullBackgroundExportValid
                                            << "/captureState="
                                            << exportCaptureState
                                            << "/file="
                                            << QFileInfo(
                                                       backgroundImagePath)
                                                       .size()
                                            << "/captureBits="
                                            << backgroundExportInvoked << "/"
                                            << exportStartedState << "/"
                                            << exportBusyState << "/"
                                            << exportOverlayHidden << "/"
                                            << exportHeaderHidden << "/"
                                            << exportDockHidden << "/"
                                            << exportPlaneMode << "/"
                                            << exportForcedPlane
                                            << "/image="
                                            << backgroundImage.width() << "x"
                                            << backgroundImage.height()
                                            << "/viewport="
                                            << (postExportViewport
                                                        ? postExportViewport
                                                                  ->width()
                                                        : -1.0)
                                            << "x"
                                            << (postExportViewport
                                                        ? postExportViewport
                                                                  ->height()
                                                        : -1.0)
                                            << "/message="
                                            << whiteboard->operationMessage()
                                                       .toStdString()
                                            << ", optimizedRenderState="
                                            << optimizedRenderState
                                            << ", daylightEnvironment="
                                            << daylightEnvironment
                                            << ", themeSceneInvariant="
                                            << loadedSceneThemeInvariant
                                            << ", clipNear="
                                            << (viewCamera
                                                        ? viewCamera
                                                                  ->property(
                                                                          "clip"
                                                                          "Nea"
                                                                          "r")
                                                                  .toDouble()
                                                        : -1.0)
                                            << ", clipFar="
                                            << (viewCamera
                                                        ? viewCamera
                                                                  ->property(
                                                                          "clip"
                                                                          "Far")
                                                                  .toDouble()
                                                        : -1.0)
                                            << ", mainCastsShadow="
                                            << (mainMapLight &&
                                                mainMapLight
                                                        ->property(
                                                                "castsShadow")
                                                        .toBool())
                                            << ", editorStructure="
                                            << editorStructure
                                            << ", cameraShortcutKeys="
                                            << cameraShortcutKeysValid
                                            << ", freeCameraManualRouting="
                                            << freeCameraManualRoutingValid
                                            << ", manualActionKeys="
                                            << manualActionKeysValid
                                            << ", selectedCar="
                                            << selectedCarRenderingValid
                                            << ", worldDrag="
                                            << worldDragValid
                                            << ", undoRedo="
                                            << undoRedoValid
                                            << ", whiteboardUndo="
                                            << whiteboardUndoValid << '\n';
                                }
                                static_cast<void>(quickWindow);
                                application.quit();
                            });
                });
            });

    QTimer::singleShot(170000, &application, [&]() {
        if (completed) {
            return;
        }
        completed = true;
        std::cerr << "viewer QML smoke test timed out\n";
        application.quit();
    });

    viewer.loadMap(QString::fromLocal8Bit(argv[1]),
                   QString::fromLocal8Bit(argv[2]));
    application.exec();
    return exitCode;
}
