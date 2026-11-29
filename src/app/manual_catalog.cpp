#include "app/manual_catalog.h"

#include "diagnostics/diagnostics_log.h"

#include <QFile>
#include <QRegularExpression>

#include <algorithm>

namespace forevertas::app {
namespace {

// Reading order.
constexpr const char *kChapters[] = {"setup",   "start",    "inputs",     "passes",  "targets", "searching",
                                     "physics", "results",  "tabs",       "sharing", "together",
                                     "viewer",  "graphics", "whiteboard", "panels",  "mcp"};

// Markdown as plain words (search and its snippets).
QString Plain(QString text) {
    static const QRegularExpression marks(QStringLiteral("[*`_#>]|\\[\\[diagram:[a-z-]+\\]\\]"));
    // a link: its words
    static const QRegularExpression link(QStringLiteral("\\[([^\\]]+)\\]\\([^)]*\\)"));
    text.replace(link, QStringLiteral("\\1"));
    text.remove(marks);
    return text.simplified();
}

}  // namespace

ManualCatalog &ManualCatalog::Instance() {
    static ManualCatalog *catalog = new ManualCatalog();
    return *catalog;
}

ManualCatalog::ManualCatalog() { load(); }

void ManualCatalog::load() {
    static const QRegularExpression section(QStringLiteral("^## (.*?)\\s*\\{#([a-z0-9-]+)\\}\\s*$"));
    static const QRegularExpression diagram(QStringLiteral("^\\[\\[diagram:([a-z0-9-]+)\\]\\]\\s*$"));
    for (const char *id : kChapters) {
        QFile file(QStringLiteral(":/help/manual/%1.md").arg(QLatin1String(id)));
        if (!file.open(QIODevice::ReadOnly)) {
            diagnostics::Log("manual: no chapter %s (%s)", id, qUtf8Printable(file.errorString()));
            continue;
        }
        Chapter chapter;
        chapter.id = QString::fromLatin1(id);
        QString text;
        const auto flush = [&] {
            if (!text.trimmed().isEmpty()) {
                chapter.blocks.push_back({QStringLiteral("text"), text.trimmed(), {}, {}});
                (chapter.sections.empty() ? chapter.introPlain : chapter.sections.back().plain) +=
                        Plain(text) + QLatin1Char(' ');
            }
            text.clear();
        };
        for (const QString &line : QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'))) {
            if (line.startsWith(QStringLiteral("# ")) && chapter.title.isEmpty()) {
                chapter.title = line.mid(2).trimmed();
                chapter.blocks.push_back({QStringLiteral("title"), chapter.title, {}, {}});
            } else if (const auto found = section.match(line); found.hasMatch()) {
                flush();
                chapter.sections.push_back({found.captured(2), found.captured(1), {}});
                chapter.blocks.push_back({QStringLiteral("heading"), found.captured(1), {}, found.captured(2)});
            } else if (const auto drawn = diagram.match(line); drawn.hasMatch()) {
                flush();
                chapter.blocks.push_back({QStringLiteral("diagram"), {}, drawn.captured(1), {}});
            } else {
                text += line + QLatin1Char('\n');
            }
        }
        flush();
        chapters_.push_back(std::move(chapter));
    }
    if (!chapters_.empty()) chapter_ = chapters_.front().id;
}

int ManualCatalog::indexOf(const QString &id) const {
    for (std::size_t i = 0; i < chapters_.size(); ++i) {
        if (chapters_[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

QVariantMap ManualCatalog::chapterAt(int index) const {
    if (index < 0 || index >= static_cast<int>(chapters_.size())) return {};
    const Chapter &chapter = chapters_[static_cast<std::size_t>(index)];
    return {{QStringLiteral("id"), chapter.id}, {QStringLiteral("title"), chapter.title}};
}

QVariantList ManualCatalog::chapters() const {
    QVariantList result;
    for (std::size_t i = 0; i < chapters_.size(); ++i) {
        const Chapter &chapter = chapters_[i];
        QVariantList sections;
        for (const Section &section : chapter.sections) {
            sections.push_back(QVariantMap{{QStringLiteral("anchor"), section.anchor},
                                           {QStringLiteral("title"), section.title}});
        }
        result.push_back(QVariantMap{{QStringLiteral("id"), chapter.id},
                                     {QStringLiteral("number"), static_cast<int>(i) + 1},
                                     {QStringLiteral("title"), chapter.title},
                                     {QStringLiteral("sections"), sections}});
    }
    return result;
}

int ManualCatalog::chapterNumber() const { return indexOf(chapter_) + 1; }

QString ManualCatalog::chapterTitle() const {
    const int index = indexOf(chapter_);
    return index < 0 ? QString() : chapters_[static_cast<std::size_t>(index)].title;
}

QVariantList ManualCatalog::blocks() const {
    QVariantList result;
    const int index = indexOf(chapter_);
    if (index < 0) return result;
    for (const Block &block : chapters_[static_cast<std::size_t>(index)].blocks) {
        result.push_back(QVariantMap{{QStringLiteral("kind"), block.kind},
                                     {QStringLiteral("text"), block.text},
                                     {QStringLiteral("diagram"), block.diagram},
                                     {QStringLiteral("anchor"), block.anchor}});
    }
    return result;
}

QVariantMap ManualCatalog::previousChapter() const { return chapterAt(indexOf(chapter_) - 1); }

QVariantMap ManualCatalog::nextChapter() const {
    const int index = indexOf(chapter_);
    return index < 0 ? QVariantMap() : chapterAt(index + 1);
}

int ManualCatalog::blockOf(const QString &anchor) const {
    const int index = indexOf(chapter_);
    if (index < 0 || anchor.isEmpty()) return -1;
    const auto &blocks = chapters_[static_cast<std::size_t>(index)].blocks;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        if (blocks[i].anchor == anchor) return static_cast<int>(i);
    }
    return -1;
}

QString ManualCatalog::sectionOf(int block) const {
    const int index = indexOf(chapter_);
    if (index < 0) return {};
    const auto &blocks = chapters_[static_cast<std::size_t>(index)].blocks;
    for (int i = std::min(block, static_cast<int>(blocks.size()) - 1); i >= 0; --i) {
        if (!blocks[static_cast<std::size_t>(i)].anchor.isEmpty()) return blocks[static_cast<std::size_t>(i)].anchor;
    }
    return {};
}

QVariantList ManualCatalog::search(const QString &query) const {
    const QStringList words = query.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.isEmpty()) return {};
    struct Found {
        int score;
        QVariantMap row;
    };
    std::vector<Found> found;
    const auto consider = [&](const Chapter &chapter, const QString &anchor, const QString &title,
                              const QString &plain) {
        int score = 0;
        for (const QString &word : words) {
            const bool inTitle = title.contains(word, Qt::CaseInsensitive);
            if (!inTitle && !plain.contains(word, Qt::CaseInsensitive)) return;
            score += inTitle ? 10 : 1;
        }
        // a snippet around the first word found in the text
        QString snippet;
        const qsizetype at = plain.indexOf(words.front(), 0, Qt::CaseInsensitive);
        if (at >= 0) {
            qsizetype from = std::max<qsizetype>(0, at - 40);
            // from the start of a word
            if (from > 0) {
                const qsizetype space = plain.indexOf(QLatin1Char(' '), from);
                from = space >= 0 && space < at ? space + 1 : at;
            }
            snippet = (from > 0 ? QStringLiteral("…") : QString()) + plain.mid(from, 120).trimmed() +
                    (from + 120 < plain.size() ? QStringLiteral("…") : QString());
        } else {
            snippet = plain.left(120) + (plain.size() > 120 ? QStringLiteral("…") : QString());
        }
        found.push_back({score, {{QStringLiteral("place"), anchor.isEmpty() ? chapter.id : chapter.id + QLatin1Char('#') + anchor},
                                 {QStringLiteral("chapter"), chapter.title},
                                 {QStringLiteral("title"), title},
                                 {QStringLiteral("snippet"), snippet}}});
    };
    for (const Chapter &chapter : chapters_) {
        consider(chapter, {}, chapter.title, chapter.introPlain);
        for (const Section &section : chapter.sections) consider(chapter, section.anchor, section.title, section.plain);
    }
    std::stable_sort(found.begin(), found.end(), [](const Found &a, const Found &b) { return a.score > b.score; });
    QVariantList result;
    for (std::size_t i = 0; i < found.size() && i < 40; ++i) result.push_back(found[i].row);
    return result;
}

void ManualCatalog::setShown(bool shown) {
    if (shown == shown_) return;
    shown_ = shown;
    emit shownChanged();
}

void ManualCatalog::open(const QString &place) {
    const qsizetype hash = place.indexOf(QLatin1Char('#'));
    QString id = hash < 0 ? place : place.left(hash);
    if (indexOf(id) < 0 && !chapters_.empty()) id = chapters_.front().id;
    if (id != chapter_) {
        chapter_ = id;
        emit chapterChanged();
    }
    targetBlock_ = hash < 0 ? 0 : std::max(0, blockOf(place.mid(hash + 1)));
    emit placeChanged();
    setShown(true);
}

}  // namespace forevertas::app
