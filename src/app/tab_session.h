#ifndef FOREVERTAS_APP_TAB_SESSION_H
#define FOREVERTAS_APP_TAB_SESSION_H

#include "app/search_controller.h"
#include "app/setup_store.h"
#include "app/tas.h"
#include "viewer/race_viewer_controller.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantMap>

namespace forevertas::app {

// One tab (docs/TABS.md): a window onto a TAS with a setup of its own. It
// has its own search (SearchController) and race viewer, both kept while it
// is in the background: its search goes on, and switching back shows it as
// it was.
class TabSession final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString id READ id CONSTANT)
    // The name on the tab: given by the user, else the TAS's name.
    Q_PROPERTY(QString name READ name NOTIFY nameChanged)
    Q_PROPERTY(QString customName READ customName NOTIFY nameChanged)
    Q_PROPERTY(int copyNumber READ copyNumber NOTIFY nameChanged)
    Q_PROPERTY(forevertas::app::SearchController *controller READ controller CONSTANT)
    Q_PROPERTY(forevertas::viewer::RaceViewerController *viewer READ viewer CONSTANT)
    Q_PROPERTY(forevertas::app::Tas *tas READ tas NOTIFY tasChanged)
    // The window's own state of this tab (its camera...), kept by the window
    // and saved with the tabs.
    Q_PROPERTY(QVariantMap viewState READ viewState WRITE setViewState NOTIFY viewStateChanged)
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    // The TAS's default setup differs from this tab's ("Save to TAS" would
    // change it).
    Q_PROPERTY(bool setupDiffersFromTas READ setupDiffersFromTas NOTIFY setupChanged)

public:
    TabSession(QString id, const QVariantMap &setup, Tas *tas, QObject *parent = nullptr);
    ~TabSession() override;

    QString id() const { return id_; }
    QString name() const;
    QString customName() const { return customName_; }
    // "" goes back to the TAS's name.
    void setCustomName(const QString &name);
    // A second tab on a TAS is named "<TAS> (2)": its number (0 or 1: none).
    int copyNumber() const { return copyNumber_; }
    void setCopyNumber(int number);
    SearchController *controller() const { return controller_; }
    viewer::RaceViewerController *viewer() const { return viewer_; }
    Tas *tas() const { return controller_->tas(); }
    SetupStore *setup() const { return setup_; }
    QVariantMap viewState() const { return viewState_; }
    void setViewState(const QVariantMap &state);
    bool active() const { return active_; }
    void setActive(bool active);
    bool setupDiffersFromTas() const;
    // Loads the TAS's map in the viewer (when it has one and it is not loaded).
    Q_INVOKABLE void loadMap();
    // Saved form (TabManager): id, name, copy (its number), tas, setup, view.
    QVariantMap record() const;

signals:
    void nameChanged();
    void tasChanged();
    void viewStateChanged();
    void activeChanged();
    void setupChanged();
    // Anything saved with the tabs changed.
    void changed();

private:
    void watchTas();
    QString id_;
    QString customName_;
    int copyNumber_ = 0;
    SetupStore *setup_ = nullptr;
    SearchController *controller_ = nullptr;
    viewer::RaceViewerController *viewer_ = nullptr;
    QVariantMap viewState_;
    bool active_ = false;
    QPointer<Tas> watchedTas_;
    QMetaObject::Connection loadAgain_;
};

}  // namespace forevertas::app

#endif
