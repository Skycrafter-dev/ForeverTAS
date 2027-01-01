#include "app/tab_session.h"

#include "app/app_preferences.h"
#include "app/compute_shares.h"
#include "app/input_preview_binding.h"

namespace forevertas::app {

TabSession::TabSession(QString id, const QVariantMap &setup, Tas *tas, QObject *parent)
    : QObject(parent), id_(std::move(id)) {
    setup_ = new SetupStore(setup, this);
    controller_ = new SearchController(setup_, tas, this);
    viewer_ = new viewer::RaceViewerController(this);
    viewer_->setActive(false);
    controller_->setTab(id_, name());
    // its share of this computer while other tabs search too
    controller_->setControlHooks([](std::uint64_t searchId, const SearchRequest &request,
                                    const std::vector<SearchDevice> &devices) {
        const auto participant = ComputeShares::Instance().join(searchId, request, devices);
        return std::function<void(SearchRunControl &)>([participant](SearchRunControl &control) {
            ComputeShares::Install(participant, control);
        });
    });
    BindInputPreview(*controller_, *viewer_);
    connect(controller_, &SearchController::searchStarted, viewer_,
            &viewer::RaceViewerController::beginSearchPreview);
    connect(controller_, &SearchController::runningChanged, viewer_, [this] {
        if (!controller_->running()) viewer_->endSearchPreview();
    });
    connect(controller_, &SearchController::searchImprovement, viewer_,
            [this](SearchImprovementPtr improvement) {
                viewer_->addSearchImprovement(improvement->packsDirectory, improvement->replayPath,
                                              improvement->timeline, improvement->simulationBackendId,
                                              improvement->searchId, improvement->improvementNumber,
                                              improvement->restartNumber, improvement->generatedAt);
            });
    connect(controller_, &SearchController::searchCompleted, viewer_,
            [this](SearchCompletionPtr completion) { viewer_->completeSearchPreview(std::move(completion)); });
    // the TAS's map in the viewer as soon as there is one
    connect(controller_, &SearchController::replayPathChanged, viewer_,
            &viewer::RaceViewerController::invalidateComparisonSource);
    connect(controller_, &SearchController::replayPathChanged, this, &TabSession::loadMap);
    connect(&AppPreferences::Instance(), &AppPreferences::packsDirectoryChanged, this, &TabSession::loadMap);
    connect(controller_, &SearchController::tasChanged, this, [this] {
        // Two TASes can share the exact same map file, so a map load serial
        // alone cannot distinguish their in-flight comparison choices.
        viewer_->invalidateComparisonSource();
        // its number was among the tabs on the TAS it showed
        copyNumber_ = 0;
        watchTas();
        controller_->setTab(id_, name());
        emit tasChanged();
        emit nameChanged();
        emit setupChanged();
        emit changed();
    });
    connect(setup_, &SetupStore::changed, this, [this] {
        emit setupChanged();
        emit changed();
    });
    watchTas();
}

TabSession::~TabSession() {
    // the search's and the viewer's threads end before their objects go
    controller_->requestShutdown();
    viewer_->requestShutdown();
    delete controller_;
    delete viewer_;
}

void TabSession::watchTas() {
    if (watchedTas_) disconnect(watchedTas_, nullptr, this, nullptr);
    watchedTas_ = controller_->tas();
    if (!watchedTas_) return;
    connect(watchedTas_, &Tas::nameChanged, this, [this] {
        if (customName_.isEmpty()) {
            controller_->setTab(id_, name());
            emit nameChanged();
        }
    });
    connect(watchedTas_, &Tas::defaultSetupChanged, this, &TabSession::setupChanged);
    // Until the TAS is stored, the open-tab record is the only durable
    // copy of its draft inputs and pending scenario path.
    const auto draftChanged = [this] {
        if (watchedTas_ && !watchedTas_->stored()) emit changed();
    };
    connect(watchedTas_, &Tas::baseChanged, this, draftChanged);
    connect(watchedTas_, &Tas::mapChanged, this, draftChanged);
    connect(watchedTas_, &Tas::storedChanged, this, [this] {
        // a new tab's TAS saved: the tab goes by its name now (its searches' History rows too)
        controller_->setTab(id_, name());
        emit nameChanged();
        emit changed();
    });
}

QString TabSession::name() const {
    if (!customName_.isEmpty()) return customName_;
    const Tas *const tas = controller_->tas();
    if (tas == nullptr || !tas->stored()) return QStringLiteral("New tab");
    return copyNumber_ > 1 ? QStringLiteral("%1 (%2)").arg(tas->name()).arg(copyNumber_) : tas->name();
}

void TabSession::setCopyNumber(int number) {
    if (number == copyNumber_) return;
    copyNumber_ = number;
    controller_->setTab(id_, name());
    emit nameChanged();
    emit changed();
}

void TabSession::setCustomName(const QString &name) {
    const QString trimmed = name.trimmed();
    if (trimmed == customName_) return;
    customName_ = trimmed;
    controller_->setTab(id_, this->name());
    emit nameChanged();
    emit changed();
}

void TabSession::setViewState(const QVariantMap &state) {
    if (viewState_ == state) return;
    viewState_ = state;
    emit viewStateChanged();
    emit changed();
}

void TabSession::setActive(bool active) {
    if (active_ == active) return;
    active_ = active;
    viewer_->setActive(active);
    emit activeChanged();
}

bool TabSession::setupDiffersFromTas() const {
    const Tas *const tas = controller_->tas();
    return tas != nullptr && tas->defaultSetup() != setup_->values();
}

void TabSession::loadMap() {
    const QString packs = AppPreferences::Instance().packsDirectory();
    const QString scenario = controller_->replayPath();
    // a map rebuilt from a run code starts from the run's seed
    viewer_->setValidationSeed(controller_->validationSeed());
    if (packs.isEmpty() || scenario.isEmpty() || viewer_->isMapLoaded(packs, scenario) ||
        viewer_->manualDriving())
        return;
    if (viewer_->loading()) {
        // the map being loaded may not be this one (another seed): look again once it is in
        if (!loadAgain_)
            loadAgain_ = connect(viewer_, &viewer::RaceViewerController::stateChanged, this, [this] {
                if (viewer_->loading()) return;
                disconnect(loadAgain_);
                loadAgain_ = {};
                loadMap();
            });
        return;
    }
    viewer_->loadMap(packs, scenario);
}

QVariantMap TabSession::record() const {
    const Tas *const tas = controller_->tas();
    QVariantMap record{{QStringLiteral("id"), id_},
                       {QStringLiteral("name"), customName_},
                       {QStringLiteral("copy"), copyNumber_},
                       {QStringLiteral("setup"), setup_->values()},
                       {QStringLiteral("view"), viewState_}};
    if (tas != nullptr && tas->stored()) {
        record.insert(QStringLiteral("tasId"), tas->id());
        record.insert(QStringLiteral("mapKey"), tas->mapKey());
    } else if (tas != nullptr) {
        // a tab with no map yet: what it has so far
        record.insert(QStringLiteral("draft"),
                      QVariantMap{{QStringLiteral("baseScript"), tas->baseScript()},
                                  {QStringLiteral("scenarioPath"), tas->scenarioPath()}});
    }
    return record;
}

}  // namespace forevertas::app
