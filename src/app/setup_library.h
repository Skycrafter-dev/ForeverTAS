#ifndef FOREVERTAS_APP_SETUP_LIBRARY_H
#define FOREVERTAS_APP_SETUP_LIBRARY_H

#include "share/share_code.h"

#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <memory>
#include <optional>
#include <vector>

namespace forevertas::app {

class SearchController;
class SetupStore;
class TabManager;
class Tas;

// The setups (Edit > Setups): yours, kept on this computer, and the built-in
// ones. A setup is parts, each ticked or not: passes, target, the target's
// place and window, conditions, search, search end and autorestart.
// A tab a setup is used in takes its ticked parts and keeps its own others.
//
// The Setups window edits a setup through editor: a search controller of its
// own, on a copy of the shown tab's setup with the setup's parts in it; each
// change is saved a moment later. The built-in setups are not changed: they
// are copied (duplicate), or hidden.
class SetupLibrary final : public QObject {
    Q_OBJECT
    // Yours in their order, then every built-in one: [{id, name, description,
    // builtIn, hidden (a built-in one left out of the Setups menu), parts (the
    // ticked ones' ids), ticked {part id: bool}, included {page id: bool},
    // partsText ("Passes · Target · Search"), summaries {part id: text},
    // mapName (the map its place belongs to, empty for any map)}].
    Q_PROPERTY(QVariantList setups READ setups NOTIFY setupsChanged)
    // The window's two lists: yours, and every built-in one.
    Q_PROPERTY(QVariantList own READ own NOTIFY setupsChanged)
    Q_PROPERTY(QVariantList builtIn READ builtIn NOTIFY setupsChanged)
    // The Setups menu's: yours, then the built-in ones not hidden.
    Q_PROPERTY(QVariantList menuSetups READ menuSetups NOTIFY setupsChanged)
    // The window's part pages in order: [{id, label, sets, on, off}]; the
    // target's page holds the place too (placeSets, placeOn, placeOff).
    Q_PROPERTY(QVariantList partPages READ partPages CONSTANT)
    // The setup the window shows, and the controller its editors work on
    // (null when none). Not editable: a built-in setup.
    Q_PROPERTY(QString editingId READ editingId NOTIFY editingChanged)
    Q_PROPERTY(QObject *editor READ editor NOTIFY editingChanged)
    Q_PROPERTY(bool editable READ editable NOTIFY editingChanged)
    // The shown setup's row (as in setups) with canMoveUp and canMoveDown
    // (yours); empty when none.
    Q_PROPERTY(QVariantMap shown READ shown NOTIFY shownChanged)

public:
    explicit SetupLibrary(TabManager &tabs, QObject *parent = nullptr);
    ~SetupLibrary() override;

    static const QStringList &Parts();
    // A target setting that belongs to the map: a place, a direction, a
    // checkpoint, a time window (part "place").
    static bool PlaceSetting(const std::string &key);

    QVariantList setups() const;
    QVariantList own() const;
    QVariantList builtIn() const;
    QVariantList menuSetups() const;
    QVariantList partPages() const;
    QVariantMap shown() const;
    QString editingId() const { return editingId_; }
    QObject *editor() const;
    bool editable() const;

    // A new setup of yours from a tab (every part ticked), named; its id.
    Q_INVOKABLE QString createFromTab(int tabIndex, const QString &name);
    // A copy of a setup (a built-in one too), as yours; its id.
    Q_INVOKABLE QString duplicate(const QString &id);
    // A settings code as a setup of yours (its parts ticked); its id, empty
    // when the text is no settings code (refused says why).
    Q_INVOKABLE QString paste(const QString &text);
    Q_INVOKABLE QString pasteClipboard();
    // The ticked parts a settings code can hold, to the clipboard.
    Q_INVOKABLE bool copyCode(const QString &id);
    // Yours only. The window then shows the next one.
    Q_INVOKABLE void remove(const QString &id);
    // Yours only: one place up (-1) or down (1) among yours.
    Q_INVOKABLE void moveBy(const QString &id, int step);
    Q_INVOKABLE void setHidden(const QString &id, bool hidden);
    Q_INVOKABLE void setName(const QString &id, const QString &name);
    Q_INVOKABLE void setDescription(const QString &id, const QString &description);
    Q_INVOKABLE void setPart(const QString &id, const QString &part, bool ticked);
    // The setup's ticked parts into a tab (its other parts stay).
    Q_INVOKABLE bool use(const QString &id, int tabIndex);

    // A tab's setup as a search saves it (SearchTags::setup): {code,
    // autorestart}; empty when it can't be put in a settings code.
    static QVariantMap SearchSetup(const SearchController &controller);
    // The setup a History row searched with (HistoryModel::setupOf: SearchSetup's
    // keys and a name): every part of it into a tab, saved as a setup of yours
    // (its id), or its settings code to the clipboard.
    Q_INVOKABLE bool useSearchSetup(const QVariantMap &setup, int tabIndex);
    Q_INVOKABLE QString saveSearchSetup(const QVariantMap &setup);
    Q_INVOKABLE bool copySearchSetupCode(const QVariantMap &setup);

    // The window shows a setup: its editor, on the tab's setup and map.
    Q_INVOKABLE bool edit(const QString &id, int tabIndex);
    Q_INVOKABLE void stopEditing();
    // The setup shown back as it was when the window showed it.
    Q_INVOKABLE void revert();

signals:
    void setupsChanged();
    void editingChanged();
    void shownChanged();
    void used(const QString &message);
    void refused(const QString &reason);

private:
    struct Entry {
        QString id;
        QString name;
        QString description;
        bool builtIn = false;
        share::ShareSettings settings;
        QStringList parts;
        QVariantMap autorestart;
        // saved by an older version for approximate search, and not used since
        bool wasApproximate = false;
        // its settings as last saved: what stays saved while they do not
        // fit a settings code
        QString code;
    };
    // A setup of yours this version cannot read (saved by a newer one):
    // saved again as it is, after this many of those shown.
    struct Unread {
        std::size_t after = 0;
        QJsonObject saved;
    };
    // The place a setup had when its editor opened, and the map it belongs to.
    struct Place {
        std::string mapKey;
        std::string mapName;
        share::ShareSettings settings;
    };

    static std::optional<Entry> FromSearch(const QVariantMap &setup);
    bool useEntry(const Entry &entry, int tabIndex);
    bool copyEntryCode(const Entry &entry);
    Entry *find(const QString &id);
    const Entry *find(const QString &id) const;
    QString freeName(const QString &name) const;
    QVariantMap row(const Entry &entry) const;
    QString add(Entry entry);
    void load();
    void save();
    void capture();
    // Says why a setup's settings cannot be saved; empty when they can.
    static QString UnsavableReason(const share::ShareSettings &settings);
    static bool SamePlace(const share::ShareSettings &first, const share::ShareSettings &second);
    void openEditor(const Entry &entry, int tabIndex);
    void loadEditor(const Entry &entry);

    TabManager &tabs_;
    std::vector<Entry> own_;
    std::vector<Entry> builtIn_;
    QStringList hiddenBuiltIns_;
    std::vector<Unread> unread_;

    QString editingId_;
    int editingTab_ = -1;
    std::unique_ptr<SetupStore> editorSetup_;
    std::unique_ptr<Tas> editorTas_;
    std::unique_ptr<SearchController> editor_;
    std::unique_ptr<Entry> original_;
    std::optional<Place> loadedPlace_;
    bool unsavableSaid_ = false;
    bool loading_ = false;
    QTimer saveTimer_;
};

}  // namespace forevertas::app

#endif
