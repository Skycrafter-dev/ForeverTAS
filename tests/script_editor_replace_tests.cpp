#include "app/script_editor.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeyEvent>

#include <cmath>
#include <cstdio>

using forevertas::app::ScriptEditor;

namespace {

void key(ScriptEditor &editor, Qt::Key key) {
    QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
    QCoreApplication::sendEvent(&editor, &event);
}

bool near(qreal a, qreal b) {
    return std::abs(a - b) < 0.01;
}

bool check(bool good, const char *why) {
    if (!good) std::fprintf(stderr, "%s\n", why);
    return good;
}

} // namespace

int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    ScriptEditor editor;
    QStringList lines;
    for (int i = 0; i != 1200; ++i) {
        lines << QStringLiteral("%1 steer %2").arg(i).arg(i % 8191);
    }
    const QString script = lines.join(QLatin1Char('\n'));
    editor.setText(script);
    const qreal firstRow = editor.cursorRectangle().y();
    for (int i = 0; i != 740; ++i) key(editor, Qt::Key_Down);
    key(editor, Qt::Key_Right);
    const QPointF caret = editor.cursorRectangle().topLeft();
    const qreal rowHeight = (caret.y() - firstRow) / 740.0;
    const QRectF viewport(27, firstRow + 720.0 * rowHeight + 3, 560, 200);
    editor.setViewport(viewport);
    bool ok = check(rowHeight > 2.0, "test placed cursor at row 740");
    // Inserting rows above an untouched viewport follows the text, not the
    // old numerical y, and the caret remains in its column.
    const QString inserted = QStringLiteral("new first\nnew second\n") + script;
    const QPointF p = editor.replaceTextKeepingView(inserted);
    ok &= check(p.x() == viewport.x() && near(p.y(), viewport.y() + 2.0 * rowHeight),
                "insertion above viewport displaced the first visible input");
    ok &= check(near(editor.cursorRectangle().x(), caret.x()) &&
                near(editor.cursorRectangle().y(), caret.y() + 2.0 * rowHeight),
                "replacement displaced the caret from the unchanged input");
    editor.setViewport(QRectF(p, viewport.size()));
    // Removing the earlier inserted rows reverses the mapping.
    const QPointF q = editor.replaceTextKeepingView(script);
    ok &= check(near(q.y(), viewport.y()) && near(editor.cursorRectangle().y(), caret.y()),
                "removed leading lines did not restore the scroll and caret anchor");
    editor.setViewport(QRectF(q, viewport.size()));
    // A changed caret row that stays at the same line keeps its position.
    lines[740] = QStringLiteral("740 steer -32");
    const QPointF changed = editor.replaceTextKeepingView(lines.join(QLatin1Char('\n')));
    ok &= check(near(changed.y(), viewport.y()) && near(editor.cursorRectangle().y(), caret.y()),
                "editing the current line reset the view");
    // The selection/undo of a different document still resets.
    editor.setText(QStringLiteral("another TAS\nshort script"));
    ok &= check(near(editor.cursorRectangle().y(), firstRow) && !editor.canUndo(),
                "new-document setText must still reset");
    editor.insert(QStringLiteral("local "));
    const auto editedAt = editor.cursorRectangle();
    const auto edited = editor.text();
    editor.replaceTextKeepingView(edited);
    ok &= check(editor.canUndo() && editor.cursorRectangle() == editedAt,
                "same-text controller notification consumed the cursor/typing undo");
    editor.undo();
    ok &= check(editor.text() == QStringLiteral("another TAS\nshort script"),
                "same-text notification changed the undo result");
    // What is typed is not stored yet; a text loaded is.
    editor.replaceTextKeepingView(QStringLiteral("loaded"));
    ok &= check(!editor.modified(), "a loaded text counts as typed");
    editor.insert(QStringLiteral("x"));
    ok &= check(editor.modified(), "typing does not count as typed");
    editor.replaceTextKeepingView(editor.text());
    ok &= check(!editor.modified(), "the same text loaded still counts as typed");
    editor.undo();
    ok &= check(editor.modified(), "a text undone away from the stored one counts as stored");
    editor.setModified(false);
    editor.setText(editor.text());
    ok &= check(!editor.modified(), "the same text set counts as an edit");
    editor.setText(QStringLiteral("other"));
    ok &= check(editor.modified(), "another text set does not count as an edit");
    if (ok) std::puts("ScriptEditor: scroll, caret, tab-reset and typing undo passed");
    return ok ? 0 : 1;
}
