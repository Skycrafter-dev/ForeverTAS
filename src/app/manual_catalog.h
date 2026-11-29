#ifndef FOREVERTAS_APP_MANUAL_CATALOG_H
#define FOREVERTAS_APP_MANUAL_CATALOG_H

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <vector>

namespace forevertas::app {

// The in-app manual (QML: Manual): chapters in :/help/manual/<id>.md, in
// reading order. A chapter is Markdown: "# Title", then sections
// "## Title {#anchor}"; a line "[[diagram:kind]]" is a diagram (ManualDiagram).
// A place is "chapter" or "chapter#anchor" (the Help panel's links).
class ManualCatalog : public QObject {
    Q_OBJECT
    // [{id, number, title, sections: [{anchor, title}]}]
    Q_PROPERTY(QVariantList chapters READ chapters CONSTANT)
    // The chapter shown: its id, number and title, its blocks ([{kind:
    // "title" | "heading" | "text" | "diagram", text, diagram, anchor}]), the
    // chapters before and after it ({id, title}, {} none).
    Q_PROPERTY(QString chapter READ chapter NOTIFY chapterChanged)
    Q_PROPERTY(int chapterNumber READ chapterNumber NOTIFY chapterChanged)
    Q_PROPERTY(QString chapterTitle READ chapterTitle NOTIFY chapterChanged)
    Q_PROPERTY(QVariantList blocks READ blocks NOTIFY chapterChanged)
    Q_PROPERTY(QVariantMap previousChapter READ previousChapter NOTIFY chapterChanged)
    Q_PROPERTY(QVariantMap nextChapter READ nextChapter NOTIFY chapterChanged)
    // The block a place asked for (-1 none).
    Q_PROPERTY(int targetBlock READ targetBlock NOTIFY placeChanged)
    // Asked to be shown (Help > Manual, the Help panel's button).
    Q_PROPERTY(bool shown READ shown WRITE setShown NOTIFY shownChanged)
    Q_PROPERTY(int chapterCount READ chapterCount CONSTANT)

public:
    static ManualCatalog &Instance();

    QVariantList chapters() const;
    QString chapter() const { return chapter_; }
    int chapterNumber() const;
    QString chapterTitle() const;
    QVariantList blocks() const;
    QVariantMap previousChapter() const;
    QVariantMap nextChapter() const;
    int targetBlock() const { return targetBlock_; }
    bool shown() const { return shown_; }
    void setShown(bool shown);
    int chapterCount() const { return static_cast<int>(chapters_.size()); }

    // Shows a place ("passes#window"); an unknown one shows the first chapter.
    Q_INVOKABLE void open(const QString &place);
    // The block of an anchor in the chapter shown (-1 none).
    Q_INVOKABLE int blockOf(const QString &anchor) const;
    // The section a block of the chapter shown is in ("" before the first).
    Q_INVOKABLE QString sectionOf(int block) const;
    // Where words are found, best first: [{place, chapter, title, snippet}]
    // (every word of the query, in a section's title or text).
    Q_INVOKABLE QVariantList search(const QString &query) const;

signals:
    void chapterChanged();
    void placeChanged();
    void shownChanged();

private:
    struct Block {
        QString kind;
        QString text;
        QString diagram;
        QString anchor;
    };
    struct Section {
        QString anchor;
        QString title;
        QString plain;   // its text without Markdown, for search
    };
    struct Chapter {
        QString id;
        QString title;
        std::vector<Section> sections;
        std::vector<Block> blocks;
        QString introPlain;
    };

    ManualCatalog();
    void load();
    int indexOf(const QString &id) const;
    QVariantMap chapterAt(int index) const;

    std::vector<Chapter> chapters_;
    QString chapter_;
    int targetBlock_ = -1;
    bool shown_ = false;
};

}  // namespace forevertas::app

#endif
