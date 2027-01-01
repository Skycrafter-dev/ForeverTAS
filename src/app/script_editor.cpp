#include "app/script_editor.h"

#include <QClipboard>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickWindow>
#include <QSGRectangleNode>
#include <QSGTextNode>
#include <QStyleHints>
#include <QTextLayout>

#include <algorithm>
#include <cmath>
#include <optional>

namespace forevertas::app {
namespace {

// Undo keeps this many changes (a change may hold a whole pasted script).
constexpr std::size_t kUndoLimit = 200;
// Wide enough for any line: lines do not wrap.
constexpr qreal kNoWrapWidth = 1.0e6;

// A word's characters, for double-clicks and Ctrl+arrows: letters and digits,
// spaces, or the rest.
int CharacterClass(QChar character) {
    if (character.isSpace()) return 0;
    if (character.isLetterOrNumber() || character == QLatin1Char('_')) return 1;
    return 2;
}

// One line laid out as drawn.
struct LaidOutLine {
    QTextLayout layout;
    QTextLine line;

    LaidOutLine(const QString &text, const QFont &font) : layout(text, font) {
        QTextOption option;
        option.setWrapMode(QTextOption::NoWrap);
        layout.setTextOption(option);
        layout.beginLayout();
        line = layout.createLine();
        line.setLineWidth(kNoWrapWidth);
        line.setPosition(QPointF(0.0, 0.0));
        layout.endLayout();
    }
};

}  // namespace

ScriptEditor::ScriptEditor(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    setFlag(ItemAcceptsInputMethod, true);
    setActiveFocusOnTab(true);
    setAcceptedMouseButtons(Qt::LeftButton);
    setCursor(Qt::IBeamCursor);
    font_.setFamily(QStringLiteral("monospace"));
    font_.setStyleHint(QFont::Monospace);
    font_.setPixelSize(12);
    const int flash = QGuiApplication::styleHints()->cursorFlashTime();
    blink_.setInterval(flash > 0 ? flash / 2 : 500);
    connect(&blink_, &QTimer::timeout, this, [this] {
        cursorShown_ = !cursorShown_;
        update();
    });
    scrollTimer_.setInterval(50);
    connect(&scrollTimer_, &QTimer::timeout, this, &ScriptEditor::autoScroll);
    updateSize();
}

QString ScriptEditor::text() const { return lines_.join(QLatin1Char('\n')); }

void ScriptEditor::setText(const QString &text) {
    QStringList lines = text.split(QLatin1Char('\n'));
    const bool changed = lines != lines_;
    replaceAll(std::move(lines), {});
    if (changed) setModified(true);
}

QPointF ScriptEditor::replaceTextKeepingView(const QString &text) {
    QStringList lines = text.split(QLatin1Char('\n'));
    if (lines == lines_) {
        setModified(false);
        return viewport_.topLeft();
    }

    // One replaced range bounded by complete unchanged lines. This follows
    // the same line when an edit inserts/deletes lines above it, without a
    // full diff or text layout on a long script.
    const int oldCount = lineCount();
    const int newCount = static_cast<int>(lines.size());
    const int sharedCount = std::min(oldCount, newCount);
    int prefix = 0;
    while (prefix < sharedCount && lines_[prefix] == lines[prefix]) ++prefix;
    int suffix = 0;
    while (suffix < sharedCount - prefix &&
           lines_[oldCount - 1 - suffix] == lines[newCount - 1 - suffix]) ++suffix;
    const auto mapped = [=](int line) {
        if (line < prefix) return line;
        if (line >= oldCount - suffix) return line + newCount - oldCount;
        return std::min(line, std::max(prefix, newCount - 1 - suffix));
    };

    const qreal height = lineHeight();
    const int topLine = std::clamp(
            static_cast<int>(std::floor((viewport_.y() - padding_) / height)), 0, oldCount - 1);
    const QPointF origin(viewport_.x(), viewport_.y() + (mapped(topLine) - topLine) * height);
    replaceAll(std::move(lines), {mapped(cursor_.line), cursor_.column});
    return origin;
}

void ScriptEditor::replaceAll(QStringList lines, Position cursor) {
    lines_ = std::move(lines);
    undo_.clear();
    redo_.clear();
    cursor_ = anchor_ = clamp(cursor);
    preferredX_ = -1.0;
    setModified(false);
    emit undoChanged();
    contentChanged();
}

void ScriptEditor::setModified(bool modified) {
    if (modified == modified_) return;
    modified_ = modified;
    emit modifiedChanged();
}

void ScriptEditor::setFont(const QFont &font) {
    if (font == font_) return;
    font_ = font;
    updateSize();
    emit fontChanged();
    emit cursorRectangleChanged();
    update();
}

void ScriptEditor::setColor(const QColor &color) {
    if (color == color_) return;
    color_ = color;
    emit colorsChanged();
    update();
}

void ScriptEditor::setSelectionColor(const QColor &color) {
    if (color == selectionColor_) return;
    selectionColor_ = color;
    emit colorsChanged();
    update();
}

void ScriptEditor::setSelectedTextColor(const QColor &color) {
    if (color == selectedTextColor_) return;
    selectedTextColor_ = color;
    emit colorsChanged();
    update();
}

void ScriptEditor::setPlaceholderText(const QString &text) {
    if (text == placeholderText_) return;
    placeholderText_ = text;
    updateSize();
    emit placeholderChanged();
    update();
}

void ScriptEditor::setPlaceholderTextColor(const QColor &color) {
    if (color == placeholderTextColor_) return;
    placeholderTextColor_ = color;
    emit placeholderChanged();
    update();
}

void ScriptEditor::setReadOnly(bool readOnly) {
    if (readOnly == readOnly_) return;
    readOnly_ = readOnly;
    emit readOnlyChanged();
    update();
}

void ScriptEditor::setPadding(qreal padding) {
    if (qFuzzyCompare(padding, padding_)) return;
    padding_ = padding;
    updateSize();
    emit paddingChanged();
    emit cursorRectangleChanged();
    update();
}

void ScriptEditor::setViewport(const QRectF &viewport) {
    if (viewport == viewport_) return;
    viewport_ = viewport;
    emit viewportChanged();
    update();
}

qreal ScriptEditor::lineHeight() const { return std::ceil(QFontMetricsF(font_).height()); }

QRectF ScriptEditor::cursorRectangle() const {
    return {xOf(cursor_), padding_ + lineHeight() * cursor_.line, 1.0, lineHeight()};
}

QString ScriptEditor::selectedText() const {
    const Position from = std::min(cursor_, anchor_);
    const Position to = std::max(cursor_, anchor_);
    return textBetween(from, to);
}

int ScriptEditor::countLines(const QString &text) { return static_cast<int>(text.count(QLatin1Char('\n'))) + 1; }

void ScriptEditor::selectAll() {
    anchor_ = {};
    moveCursor({lineCount() - 1, static_cast<int>(lines_.back().size())}, true);
}

void ScriptEditor::deselect() { moveCursor(cursor_, false); }

void ScriptEditor::copy() {
    if (cursor_ == anchor_) return;
    if (QClipboard *clipboard = QGuiApplication::clipboard()) clipboard->setText(selectedText());
}

void ScriptEditor::cut() {
    if (readOnly_ || cursor_ == anchor_) return;
    copy();
    edit({}, false);
}

void ScriptEditor::paste() {
    const QClipboard *clipboard = QGuiApplication::clipboard();
    if (clipboard != nullptr) edit(clipboard->text(), false);
}

void ScriptEditor::insert(const QString &text) { edit(text, false); }

void ScriptEditor::undo() {
    if (readOnly_ || undo_.empty()) return;
    Edit last = std::move(undo_.back());
    undo_.pop_back();
    replaceRange(last.at, endOf(last.at, last.inserted), last.removed);
    cursor_ = last.cursorBefore;
    anchor_ = last.anchorBefore;
    preferredX_ = -1.0;
    redo_.push_back(std::move(last));
    setModified(true);
    emit undoChanged();
    contentChanged();
}

void ScriptEditor::redo() {
    if (readOnly_ || redo_.empty()) return;
    Edit next = std::move(redo_.back());
    redo_.pop_back();
    cursor_ = anchor_ = replaceRange(next.at, endOf(next.at, next.removed), next.inserted);
    preferredX_ = -1.0;
    next.typing = false;
    undo_.push_back(std::move(next));
    setModified(true);
    emit undoChanged();
    contentChanged();
}

ScriptEditor::Position ScriptEditor::replaceRange(Position from, Position to, const QString &text) {
    QStringList parts = text.split(QLatin1Char('\n'));
    const Position end{from.line + static_cast<int>(parts.size()) - 1,
                       static_cast<int>(parts.size() == 1 ? from.column + parts.first().size()
                                                          : parts.last().size())};
    parts.first().prepend(lines_.at(from.line).left(from.column));
    parts.last().append(lines_.at(to.line).mid(to.column));
    const qsizetype replaced = to.line - from.line + 1;
    if (replaced != parts.size()) {
        // (one move of the lines after each way, however many change)
        lines_.remove(from.line, replaced);
        lines_.insert(from.line, parts.size(), QString());
    }
    for (qsizetype part = 0; part < parts.size(); ++part) lines_[from.line + part] = std::move(parts[part]);
    return end;
}

void ScriptEditor::edit(const QString &text, bool typing) {
    if (readOnly_) return;
    QString inserted = text;
    inserted.remove(QLatin1Char('\r'));
    const Position from = std::min(cursor_, anchor_);
    const Position to = std::max(cursor_, anchor_);
    if (from == to && inserted.isEmpty()) return;
    Edit change{from, textBetween(from, to), inserted, cursor_, anchor_, typing};
    const Position end = replaceRange(from, to, inserted);
    // typed characters one after the other undo together
    Edit *const previous = undo_.empty() ? nullptr : &undo_.back();
    if (typing && previous != nullptr && previous->typing && change.removed.isEmpty() &&
        !inserted.contains(QLatin1Char('\n')) && endOf(previous->at, previous->inserted) == from) {
        previous->inserted += inserted;
    } else {
        undo_.push_back(std::move(change));
        if (undo_.size() > kUndoLimit) undo_.erase(undo_.begin());
    }
    redo_.clear();
    cursor_ = anchor_ = end;
    preferredX_ = -1.0;
    setModified(true);
    emit undoChanged();
    contentChanged();
}

QString ScriptEditor::textBetween(Position from, Position to) const {
    if (from.line == to.line) return lines_.at(from.line).mid(from.column, to.column - from.column);
    QString result = lines_.at(from.line).mid(from.column);
    for (int line = from.line + 1; line < to.line; ++line) {
        result += QLatin1Char('\n');
        result += lines_.at(line);
    }
    result += QLatin1Char('\n');
    result += lines_.at(to.line).left(to.column);
    return result;
}

ScriptEditor::Position ScriptEditor::endOf(Position at, const QString &text) const {
    const int newlines = static_cast<int>(text.count(QLatin1Char('\n')));
    if (newlines == 0) return {at.line, at.column + static_cast<int>(text.size())};
    return {at.line + newlines, static_cast<int>(text.size() - text.lastIndexOf(QLatin1Char('\n')) - 1)};
}

ScriptEditor::Position ScriptEditor::clamp(Position at) const {
    at.line = std::clamp(at.line, 0, lineCount() - 1);
    at.column = std::clamp(at.column, 0, static_cast<int>(lines_.at(at.line).size()));
    return at;
}

void ScriptEditor::moveCursor(Position to, bool select, bool keepX) {
    to = clamp(to);
    const bool selectionWas = cursor_ != anchor_;
    cursor_ = to;
    if (!select) anchor_ = to;
    if (!keepX) preferredX_ = -1.0;
    if (selectionWas || cursor_ != anchor_) emit selectionChanged();
    emit cursorRectangleChanged();
    restartBlink();
    update();
}

qreal ScriptEditor::xOf(Position at) const {
    LaidOutLine laidOut(lines_.at(at.line), font_);
    return padding_ + laidOut.line.cursorToX(at.column);
}

ScriptEditor::Position ScriptEditor::positionAt(QPointF point) const {
    const int line = std::clamp(static_cast<int>(std::floor((point.y() - padding_) / lineHeight())), 0,
                                lineCount() - 1);
    LaidOutLine laidOut(lines_.at(line), font_);
    return {line, laidOut.line.xToCursor(point.x() - padding_)};
}

ScriptEditor::Position ScriptEditor::wordLeft(Position at) const {
    if (at.column == 0) return at.line > 0 ? Position{at.line - 1, static_cast<int>(lines_.at(at.line - 1).size())} : at;
    const QString &line = lines_.at(at.line);
    int column = at.column;
    while (column > 0 && CharacterClass(line.at(column - 1)) == 0) --column;
    if (column > 0) {
        const int kind = CharacterClass(line.at(column - 1));
        while (column > 0 && CharacterClass(line.at(column - 1)) == kind) --column;
    }
    return {at.line, column};
}

ScriptEditor::Position ScriptEditor::wordRight(Position at) const {
    const QString &line = lines_.at(at.line);
    if (at.column >= line.size()) return at.line + 1 < lineCount() ? Position{at.line + 1, 0} : at;
    int column = at.column;
    const int kind = CharacterClass(line.at(column));
    while (column < line.size() && CharacterClass(line.at(column)) == kind) ++column;
    while (column < line.size() && CharacterClass(line.at(column)) == 0) ++column;
    return {at.line, column};
}

int ScriptEditor::linesPerPage() const {
    const qreal shown = viewport_.height() > 0.0 ? viewport_.height() : height();
    return std::max(1, static_cast<int>(shown / lineHeight()) - 1);
}

void ScriptEditor::contentChanged() {
    int longest = 0;
    for (const QString &line : std::as_const(lines_)) longest = std::max(longest, static_cast<int>(line.size()));
    longestLine_ = longest;
    updateSize();
    emit textChanged();
    emit lineCountChanged();
    emit selectionChanged();
    emit cursorRectangleChanged();
    restartBlink();
    update();
}

void ScriptEditor::updateSize() {
    const QFontMetricsF metrics(font_);
    const qreal textWidth = std::max(metrics.horizontalAdvance(QLatin1Char('0')) * (longestLine_ + 1),
                                     lines_.size() == 1 && lines_.front().isEmpty()
                                             ? metrics.horizontalAdvance(placeholderText_) : 0.0);
    setImplicitWidth(2.0 * padding_ + textWidth);
    setImplicitHeight(2.0 * padding_ + lineHeight() * static_cast<qreal>(lines_.size()));
}

void ScriptEditor::restartBlink() {
    cursorShown_ = true;
    if (hasActiveFocus() && QGuiApplication::styleHints()->cursorFlashTime() > 0) blink_.start();
}

void ScriptEditor::autoScroll() {
    if (!selecting_) {
        scrollTimer_.stop();
        return;
    }
    const qreal step = lineHeight();
    QPointF point = mouse_;
    if (mouse_.y() < viewport_.top()) point.setY(viewport_.top() - step);
    else if (mouse_.y() > viewport_.bottom()) point.setY(viewport_.bottom() + step);
    else return scrollTimer_.stop();
    moveCursor(positionAt(point), true);
}

bool ScriptEditor::event(QEvent *event) {
    // keys this editor takes before the window's shortcuts (as a TextArea)
    if (event->type() == QEvent::ShortcutOverride) {
        auto *const key = static_cast<QKeyEvent *>(event);
        const bool editingKey =
                key->matches(QKeySequence::SelectAll) || key->matches(QKeySequence::Copy) ||
                key->matches(QKeySequence::Cut) || key->matches(QKeySequence::Paste) ||
                (key->matches(QKeySequence::Undo) && canUndo()) || (key->matches(QKeySequence::Redo) && canRedo()) ||
                key->matches(QKeySequence::MoveToNextWord) || key->matches(QKeySequence::MoveToPreviousWord) ||
                key->matches(QKeySequence::SelectNextWord) || key->matches(QKeySequence::SelectPreviousWord) ||
                key->matches(QKeySequence::MoveToStartOfDocument) || key->matches(QKeySequence::MoveToEndOfDocument) ||
                key->matches(QKeySequence::SelectStartOfDocument) || key->matches(QKeySequence::SelectEndOfDocument) ||
                key->matches(QKeySequence::DeleteStartOfWord) || key->matches(QKeySequence::DeleteEndOfWord) ||
                ((key->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier)) == 0 &&
                 ((!key->text().isEmpty() && key->text().front().isPrint()) || key->key() == Qt::Key_Backspace ||
                  key->key() == Qt::Key_Delete || key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter ||
                  key->key() == Qt::Key_Tab || key->key() == Qt::Key_Home || key->key() == Qt::Key_End ||
                  key->key() == Qt::Key_Left || key->key() == Qt::Key_Right || key->key() == Qt::Key_Up ||
                  key->key() == Qt::Key_Down || key->key() == Qt::Key_PageUp || key->key() == Qt::Key_PageDown));
        if (editingKey) {
            event->accept();
            return true;
        }
    }
    return QQuickItem::event(event);
}

void ScriptEditor::keyPressEvent(QKeyEvent *event) {
    using Key = QKeySequence;
    const auto line = [this](int index) { return static_cast<int>(lines_.at(index).size()); };
    const Position from = std::min(cursor_, anchor_);
    const Position to = std::max(cursor_, anchor_);
    const bool selection = from != to;
    const auto nextCharacter = [&](Position at) {
        return at.column < line(at.line) ? Position{at.line, at.column + 1}
             : at.line + 1 < lineCount() ? Position{at.line + 1, 0}
                                         : at;
    };
    const auto previousCharacter = [&](Position at) {
        return at.column > 0 ? Position{at.line, at.column - 1}
             : at.line > 0   ? Position{at.line - 1, line(at.line - 1)}
                             : at;
    };
    // up and down: the line `lines` away, at the column the cursor was in
    const auto vertical = [&](int lines, bool select) {
        const qreal x = preferredX_ >= 0.0 ? preferredX_ : xOf(cursor_);
        const int target = cursor_.line + lines;
        if (target < 0) {
            moveCursor({0, 0}, select);
        } else if (target >= lineCount()) {
            moveCursor({lineCount() - 1, line(lineCount() - 1)}, select);
        } else {
            moveCursor(positionAt({x, padding_ + (target + 0.5) * lineHeight()}), select, true);
            preferredX_ = x;
        }
    };
    // a deletion: the selection, else from the cursor to `other`
    const auto erase = [&](Position other) {
        if (!selection) anchor_ = other;
        edit({}, false);
    };
    if (event->matches(Key::SelectAll)) selectAll();
    else if (event->matches(Key::Copy)) copy();
    else if (event->matches(Key::Cut)) cut();
    else if (event->matches(Key::Paste)) paste();
    else if (event->matches(Key::Undo)) undo();
    else if (event->matches(Key::Redo)) redo();
    else if (event->matches(Key::MoveToNextChar)) moveCursor(selection ? to : nextCharacter(cursor_), false);
    else if (event->matches(Key::MoveToPreviousChar)) moveCursor(selection ? from : previousCharacter(cursor_), false);
    else if (event->matches(Key::SelectNextChar)) moveCursor(nextCharacter(cursor_), true);
    else if (event->matches(Key::SelectPreviousChar)) moveCursor(previousCharacter(cursor_), true);
    else if (event->matches(Key::MoveToNextWord)) moveCursor(wordRight(cursor_), false);
    else if (event->matches(Key::MoveToPreviousWord)) moveCursor(wordLeft(cursor_), false);
    else if (event->matches(Key::SelectNextWord)) moveCursor(wordRight(cursor_), true);
    else if (event->matches(Key::SelectPreviousWord)) moveCursor(wordLeft(cursor_), true);
    else if (event->matches(Key::MoveToNextLine)) vertical(1, false);
    else if (event->matches(Key::MoveToPreviousLine)) vertical(-1, false);
    else if (event->matches(Key::SelectNextLine)) vertical(1, true);
    else if (event->matches(Key::SelectPreviousLine)) vertical(-1, true);
    else if (event->matches(Key::MoveToNextPage)) vertical(linesPerPage(), false);
    else if (event->matches(Key::MoveToPreviousPage)) vertical(-linesPerPage(), false);
    else if (event->matches(Key::SelectNextPage)) vertical(linesPerPage(), true);
    else if (event->matches(Key::SelectPreviousPage)) vertical(-linesPerPage(), true);
    else if (event->matches(Key::MoveToStartOfLine) || event->matches(Key::MoveToStartOfBlock))
        moveCursor({cursor_.line, 0}, false);
    else if (event->matches(Key::MoveToEndOfLine) || event->matches(Key::MoveToEndOfBlock))
        moveCursor({cursor_.line, line(cursor_.line)}, false);
    else if (event->matches(Key::SelectStartOfLine) || event->matches(Key::SelectStartOfBlock))
        moveCursor({cursor_.line, 0}, true);
    else if (event->matches(Key::SelectEndOfLine) || event->matches(Key::SelectEndOfBlock))
        moveCursor({cursor_.line, line(cursor_.line)}, true);
    else if (event->matches(Key::MoveToStartOfDocument)) moveCursor({0, 0}, false);
    else if (event->matches(Key::MoveToEndOfDocument)) moveCursor({lineCount() - 1, line(lineCount() - 1)}, false);
    else if (event->matches(Key::SelectStartOfDocument)) moveCursor({0, 0}, true);
    else if (event->matches(Key::SelectEndOfDocument)) moveCursor({lineCount() - 1, line(lineCount() - 1)}, true);
    else if (event->matches(Key::DeleteStartOfWord)) erase(wordLeft(cursor_));
    else if (event->matches(Key::DeleteEndOfWord)) erase(wordRight(cursor_));
    else if (event->matches(Key::Delete)) erase(nextCharacter(cursor_));
    else if (event->key() == Qt::Key_Backspace) erase(previousCharacter(cursor_));
    else if (event->matches(Key::InsertParagraphSeparator) || event->matches(Key::InsertLineSeparator))
        edit(QStringLiteral("\n"), false);
    else if (event->key() == Qt::Key_Tab && event->modifiers() == Qt::NoModifier) edit(QStringLiteral("\t"), true);
    else if (!event->text().isEmpty() && event->text().front().isPrint() &&
             !(event->modifiers() & Qt::ControlModifier && !(event->modifiers() & Qt::AltModifier)))
        edit(event->text(), true);
    else {
        event->ignore();
        return;
    }
    event->accept();
}

void ScriptEditor::mousePressEvent(QMouseEvent *event) {
    forceActiveFocus(Qt::MouseFocusReason);
    moveCursor(positionAt(event->position()), event->modifiers() & Qt::ShiftModifier);
    selecting_ = true;
    mouse_ = event->position();
    setKeepMouseGrab(true);
    event->accept();
}

void ScriptEditor::mouseMoveEvent(QMouseEvent *event) {
    if (!selecting_) return;
    mouse_ = event->position();
    moveCursor(positionAt(mouse_), true);
    if (viewport_.isValid() && (mouse_.y() < viewport_.top() || mouse_.y() > viewport_.bottom())) {
        if (!scrollTimer_.isActive()) scrollTimer_.start();
    } else {
        scrollTimer_.stop();
    }
    event->accept();
}

void ScriptEditor::mouseReleaseEvent(QMouseEvent *event) {
    selecting_ = false;
    scrollTimer_.stop();
    setKeepMouseGrab(false);
    event->accept();
}

void ScriptEditor::mouseDoubleClickEvent(QMouseEvent *event) {
    // the word clicked
    const Position at = positionAt(event->position());
    const QString &line = lines_.at(at.line);
    int start = at.column;
    int end = at.column;
    if (!line.isEmpty()) {
        const int kind = CharacterClass(line.at(std::min(at.column, static_cast<int>(line.size()) - 1)));
        while (start > 0 && CharacterClass(line.at(start - 1)) == kind) --start;
        while (end < line.size() && CharacterClass(line.at(end)) == kind) ++end;
    }
    anchor_ = {at.line, start};
    moveCursor({at.line, end}, true);
    selecting_ = false;
    event->accept();
}

void ScriptEditor::focusInEvent(QFocusEvent *event) {
    restartBlink();
    update();
    QQuickItem::focusInEvent(event);
}

void ScriptEditor::focusOutEvent(QFocusEvent *event) {
    blink_.stop();
    selecting_ = false;
    scrollTimer_.stop();
    update();
    emit editingFinished();
    QQuickItem::focusOutEvent(event);
}

void ScriptEditor::inputMethodEvent(QInputMethodEvent *event) {
    if (!event->commitString().isEmpty()) edit(event->commitString(), true);
    event->accept();
}

QVariant ScriptEditor::inputMethodQuery(Qt::InputMethodQuery query) const {
    switch (query) {
    case Qt::ImEnabled:
        return !readOnly_;
    case Qt::ImCursorRectangle:
        return cursorRectangle();
    case Qt::ImCursorPosition:
        return cursor_.column;
    case Qt::ImAnchorPosition:
        return anchor_.line == cursor_.line ? anchor_.column : cursor_.column;
    case Qt::ImSurroundingText:
        return lines_.at(cursor_.line);
    case Qt::ImCurrentSelection:
        return anchor_.line == cursor_.line ? selectedText() : QString();
    case Qt::ImHints:
        return static_cast<int>(Qt::ImhNoPredictiveText | Qt::ImhMultiLine);
    default:
        return QQuickItem::inputMethodQuery(query);
    }
}

QSGNode *ScriptEditor::updatePaintNode(QSGNode *node, UpdatePaintNodeData *) {
    // rebuilt each time: only the lines in view
    delete node;
    QQuickWindow *const shown = window();
    if (shown == nullptr) return nullptr;
    auto *const root = new QSGNode();
    const qreal lineHeight = this->lineHeight();
    const QRectF view = viewport_.isValid() ? viewport_ : QRectF(0.0, 0.0, width(), height());
    const int first = std::max(0, static_cast<int>(std::floor((view.top() - padding_) / lineHeight)));
    const int last = std::min(lineCount() - 1, static_cast<int>(std::floor((view.bottom() - padding_) / lineHeight)));
    const Position from = std::min(cursor_, anchor_);
    const Position to = std::max(cursor_, anchor_);
    const qreal newlineWidth = QFontMetricsF(font_).horizontalAdvance(QLatin1Char(' '));
    const auto rectangle = [&](const QRectF &area, const QColor &color) {
        QSGRectangleNode *const fill = shown->createRectangleNode();
        fill->setRect(area);
        fill->setColor(color);
        root->appendChildNode(fill);
    };

    // the selected characters drawn on their own, in their own color
    QSGTextNode *const text = shown->createTextNode();
    text->setColor(color_);
    QSGTextNode *const selectedText = shown->createTextNode();
    selectedText->setColor(selectedTextColor_);
    const auto addText = [&](QSGTextNode *node, const QString &characters, QPointF at) {
        if (characters.isEmpty()) return;
        LaidOutLine part(characters, font_);
        node->addTextLayout(at, &part.layout);
    };
    std::optional<QRectF> caret;
    for (int row = first; row <= last; ++row) {
        const QString &characters = lines_.at(row);
        LaidOutLine laidOut(characters, font_);
        const qreal top = padding_ + lineHeight * row;
        const QPointF at(padding_, top + (lineHeight - laidOut.line.height()) / 2.0);
        const int start = from != to && row >= from.line && row <= to.line
                ? (row == from.line ? from.column : 0) : 0;
        const int end = from != to && row >= from.line && row <= to.line
                ? (row == to.line ? to.column : static_cast<int>(characters.size())) : 0;
        const bool lineBreakSelected = from != to && row >= from.line && row < to.line;
        if (end > start || lineBreakSelected) {
            const qreal left = laidOut.line.cursorToX(start);
            // a line break selected shows as a space
            const qreal right = laidOut.line.cursorToX(end) + (lineBreakSelected ? newlineWidth : 0.0);
            rectangle(QRectF(padding_ + left, top, right - left, lineHeight), selectionColor_);
        }
        if (end > start) {
            addText(text, characters.left(start), at);
            addText(selectedText, characters.mid(start, end - start), at + QPointF(laidOut.line.cursorToX(start), 0.0));
            addText(text, characters.mid(end), at + QPointF(laidOut.line.cursorToX(end), 0.0));
        } else {
            text->addTextLayout(at, &laidOut.layout);
        }
        if (row == cursor_.line) {
            caret = QRectF(padding_ + laidOut.line.cursorToX(cursor_.column), top, 1.0, lineHeight);
        }
    }
    root->appendChildNode(selectedText);
    root->appendChildNode(text);
    if (lines_.size() == 1 && lines_.front().isEmpty() && !placeholderText_.isEmpty()) {
        LaidOutLine laidOut(placeholderText_, font_);
        QSGTextNode *const placeholder = shown->createTextNode();
        placeholder->setColor(placeholderTextColor_);
        placeholder->addTextLayout(QPointF(padding_, padding_ + (lineHeight - laidOut.line.height()) / 2.0),
                                   &laidOut.layout);
        root->appendChildNode(placeholder);
    }
    if (caret && hasActiveFocus() && cursorShown_ && !readOnly_) rectangle(*caret, color_);
    return root;
}

}  // namespace forevertas::app
