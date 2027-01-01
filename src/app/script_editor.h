#ifndef FOREVERTAS_APP_SCRIPT_EDITOR_H
#define FOREVERTAS_APP_SCRIPT_EDITOR_H

#include <QColor>
#include <QFont>
#include <QPointF>
#include <QQuickItem>
#include <QRectF>
#include <QStringList>
#include <QTimer>

#include <vector>

namespace forevertas::app {

// A plain text editor for scripts of any length (a run's inputs reach
// hundreds of thousands of lines, which a TextArea lays out in full: seconds
// at every change and resize). It holds the lines and draws only those in
// `viewport` (the part of it a Flickable shows), with what a TextArea does
// otherwise: a cursor and a selection over any lines, the keyboard's moves,
// the clipboard, undo and redo. Put it in a ScrollView: its implicit size
// is all of its text.
class ScriptEditor : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY textChanged)
    Q_PROPERTY(QFont font READ font WRITE setFont NOTIFY fontChanged)
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor selectionColor READ selectionColor WRITE setSelectionColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor selectedTextColor READ selectedTextColor WRITE setSelectedTextColor NOTIFY colorsChanged)
    Q_PROPERTY(QString placeholderText READ placeholderText WRITE setPlaceholderText NOTIFY placeholderChanged)
    Q_PROPERTY(QColor placeholderTextColor READ placeholderTextColor WRITE setPlaceholderTextColor
                       NOTIFY placeholderChanged)
    Q_PROPERTY(bool readOnly READ readOnly WRITE setReadOnly NOTIFY readOnlyChanged)
    Q_PROPERTY(qreal padding READ padding WRITE setPadding NOTIFY paddingChanged)
    // What a Flickable around it shows, in its own coordinates.
    Q_PROPERTY(QRectF viewport READ viewport WRITE setViewport NOTIFY viewportChanged)
    Q_PROPERTY(QRectF cursorRectangle READ cursorRectangle NOTIFY cursorRectangleChanged)
    Q_PROPERTY(int lineCount READ lineCount NOTIFY lineCountChanged)
    Q_PROPERTY(QString selectedText READ selectedText NOTIFY selectionChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY undoChanged)
    // Changed since its owner loaded it (replaceTextKeepingView) or stored it
    // (sets this false).
    Q_PROPERTY(bool modified READ modified WRITE setModified NOTIFY modifiedChanged)

public:
    explicit ScriptEditor(QQuickItem *parent = nullptr);

    QString text() const;
    // Replaces all of it (cursor at the start, no undo across).
    void setText(const QString &text);
    // A replacement in the same document. Returns the new scroll origin for
    // the enclosing Flickable, anchored to the previous first visible row.
    Q_INVOKABLE QPointF replaceTextKeepingView(const QString &text);
    QFont font() const { return font_; }
    void setFont(const QFont &font);
    QColor color() const { return color_; }
    void setColor(const QColor &color);
    QColor selectionColor() const { return selectionColor_; }
    void setSelectionColor(const QColor &color);
    QColor selectedTextColor() const { return selectedTextColor_; }
    void setSelectedTextColor(const QColor &color);
    QString placeholderText() const { return placeholderText_; }
    void setPlaceholderText(const QString &text);
    QColor placeholderTextColor() const { return placeholderTextColor_; }
    void setPlaceholderTextColor(const QColor &color);
    bool readOnly() const { return readOnly_; }
    void setReadOnly(bool readOnly);
    qreal padding() const { return padding_; }
    void setPadding(qreal padding);
    QRectF viewport() const { return viewport_; }
    void setViewport(const QRectF &viewport);
    QRectF cursorRectangle() const;
    int lineCount() const { return static_cast<int>(lines_.size()); }
    QString selectedText() const;
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    bool modified() const { return modified_; }
    void setModified(bool modified);

    // The lines of a text, without splitting it.
    Q_INVOKABLE static int countLines(const QString &text);
    Q_INVOKABLE void selectAll();
    Q_INVOKABLE void deselect();
    Q_INVOKABLE void copy();
    Q_INVOKABLE void cut();
    Q_INVOKABLE void paste();
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    // `text` in place of the selection (or at the cursor), as typed.
    Q_INVOKABLE void insert(const QString &text);

signals:
    void textChanged();
    void fontChanged();
    void colorsChanged();
    void placeholderChanged();
    void readOnlyChanged();
    void paddingChanged();
    void viewportChanged();
    void cursorRectangleChanged();
    void lineCountChanged();
    void selectionChanged();
    void undoChanged();
    void modifiedChanged();
    // The focus left (as a TextArea's editingFinished).
    void editingFinished();

protected:
    QSGNode *updatePaintNode(QSGNode *node, UpdatePaintNodeData *data) override;
    bool event(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

private:
    struct Position {
        int line = 0;
        int column = 0;
        bool operator==(const Position &other) const { return line == other.line && column == other.column; }
        bool operator!=(const Position &other) const { return !(*this == other); }
        bool operator<(const Position &other) const {
            return line < other.line || (line == other.line && column < other.column);
        }
    };
    // One change: `removed` at `at` became `inserted`, with the cursor and
    // anchor before it.
    struct Edit {
        Position at;
        QString removed;
        QString inserted;
        Position cursorBefore;
        Position anchorBefore;
        bool typing = false;
    };

    // [from, to) replaced by `text`: the position right after it.
    void replaceAll(QStringList lines, Position cursor);
    Position replaceRange(Position from, Position to, const QString &text);
    void edit(const QString &text, bool typing);
    void applyUndo(std::vector<Edit> &from, std::vector<Edit> &to, bool forward);
    QString textBetween(Position from, Position to) const;
    Position endOf(Position at, const QString &text) const;
    void moveCursor(Position to, bool select, bool keepX = false);
    Position clamp(Position at) const;
    Position positionAt(QPointF point) const;
    qreal xOf(Position at) const;
    Position wordLeft(Position at) const;
    Position wordRight(Position at) const;
    int linesPerPage() const;
    void contentChanged();
    void updateSize();
    void restartBlink();
    void autoScroll();
    qreal lineHeight() const;

    QStringList lines_{QString()};
    QFont font_;
    QColor color_{Qt::black};
    QColor selectionColor_{0x30, 0x8c, 0xc6};
    QColor selectedTextColor_{Qt::white};
    QString placeholderText_;
    QColor placeholderTextColor_{Qt::gray};
    bool readOnly_ = false;
    bool modified_ = false;
    qreal padding_ = 6.0;
    QRectF viewport_;
    Position cursor_;
    Position anchor_;
    // Up and down keep the column the cursor was at.
    qreal preferredX_ = -1.0;
    int longestLine_ = 0;
    std::vector<Edit> undo_;
    std::vector<Edit> redo_;
    bool cursorShown_ = true;
    QTimer blink_;
    // Selecting with the mouse held past the edge: scrolls on.
    QTimer scrollTimer_;
    QPointF mouse_;
    bool selecting_ = false;
};

}  // namespace forevertas::app

#endif
