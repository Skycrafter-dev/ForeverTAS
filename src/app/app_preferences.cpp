#include "app/app_preferences.h"
#include "app/voice_feedback_log.h"
#include "app/voice_understanding.h"
#include <QClipboard>
#include <QDateTime>
#include <QStandardPaths>

#include <algorithm>
#include <thread>

#include "app/app_settings.h"
#include "app/compact_number_format.h"
#include "app/compute_modules.h"
#include "app/keyboard_layout.h"
#include "app/packs_directory_finder.h"
#include "app/search_session_store.h"
#include "app/system_file_dialog.h"
#include "diagnostics/diagnostics_log.h"
#include "searches/search_runner.h"
#include "speed_format.h"
#include "viewer/eco_mode.h"
#include "viewer/module_run_preview.h"

#include <QApplication>
#include <QColor>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QPalette>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <atomic>
#include <cmath>
#include <thread>

namespace forevertas::app {
namespace {

constexpr char kPacksDirectoryKey[] = "paths/packsDirectory";
constexpr char kCpuWorkerCountKey[] = "backends/cpu/workerCount";
constexpr char kCudaParallelSampleCountKey[] = "backends/cuda/parallelSampleCount";
constexpr char kHipParallelSampleCountKey[] = "backends/hip/parallelSampleCount";
constexpr char kCudaCalibrationEnabledKey[] = "backends/cuda/calibrationEnabled";
constexpr char kHipCalibrationEnabledKey[] = "backends/hip/calibrationEnabled";
constexpr char kImprovementSoundKey[] = "search/improvementSound";
constexpr char kDrawTargetsThroughBlocksKey[] = "viewer/drawTargetsThroughBlocks";
constexpr char kVoiceFeedbackKey[]="voice/textFeedbackEnabled";
constexpr char kVoiceConfirmConsequencesKey[] = "voice/confirmConsequences";
constexpr char kVoiceRunClearCommandsKey[] = "voice/runClearCommands";
constexpr char kTabGhostsKey[] = "viewer/tabGhosts";
constexpr char kCheckpointNumbersKey[] = "viewer/checkpointNumbers";
constexpr char kTrajectoryTailMsKey[] = "viewer/trajectoryTailMs";
constexpr std::array kGraphicsViewKeys{"texturedWireframe", "simplifiedGameCar"};
constexpr char kPanelsLockedKey[] = "ui/panelsLocked";
constexpr char kPanelGapsKey[] = "ui/panelGaps";
constexpr char kStadiumSphereKey[] = "viewer/stadiumSphere";
constexpr char kTogetherCarsKey[] = "viewer/togetherCars";
constexpr char kTargetMouseEditingLockedKey[] = "viewer/targetMouseEditingLocked";
constexpr char kViewerVisibleKey[] = "viewer/visible";
constexpr char kConditionReferenceShownKey[] = "ui/conditionReferenceShown";
constexpr char kCodesShownKey[] = "remote/codesShown";
constexpr char kBoxHeightsPrefix[] = "ui/boxHeights/";
// The machine's own search for the Packs folder runs once a session.
std::atomic_bool gAutomaticPacksSearchScheduled{false};

QString Stored(const char *key, const QString &fallback) {
    return AppSettings::Instance().value(QLatin1String(key), fallback).toString();
}

bool StoredBool(const char *key, bool fallback) {
    return AppSettings::Instance().value(QLatin1String(key), fallback).toBool();
}

// Calibration is on until the user turns it off, or has set the number of
// attempts at once without ever touching calibration (older versions had it
// off at first: that number stays in use, unless it is their default, 256).
bool StoredCalibration(const char *key, const char *countKey) {
    const QString count = Stored(countKey, QStringLiteral("256"));
    return StoredBool(key, count == QLatin1String("256"));
}

void ApplyApplicationPalette() {
    auto *const application = qobject_cast<QApplication *>(QCoreApplication::instance());
    if (application == nullptr) return;
    QPalette palette;
    const QColor window(QStringLiteral("#171a18"));
    const QColor surface(QStringLiteral("#292e2a"));
    const QColor alternate(QStringLiteral("#242925"));
    const QColor control(QStringLiteral("#343a35"));
    const QColor text(QStringLiteral("#f0f3ef"));
    const QColor muted(QStringLiteral("#aeb8b0"));
    const QColor accent(QStringLiteral("#45b778"));
    const QColor accentText(QStringLiteral("#101411"));
    const QColor disabledSurface(QStringLiteral("#252925"));
    const QColor disabledText(QStringLiteral("#9ea69f"));
    const QColor tooltip(QStringLiteral("#141a17"));
    const QColor tooltipText(QStringLiteral("#f0f3ef"));
    palette.setColor(QPalette::Window, window);
    palette.setColor(QPalette::WindowText, text);
    palette.setColor(QPalette::Base, surface);
    palette.setColor(QPalette::AlternateBase, alternate);
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::Button, control);
    palette.setColor(QPalette::ButtonText, text);
    palette.setColor(QPalette::BrightText, text);
    palette.setColor(QPalette::Highlight, accent);
    palette.setColor(QPalette::HighlightedText, accentText);
    palette.setColor(QPalette::ToolTipBase, tooltip);
    palette.setColor(QPalette::ToolTipText, tooltipText);
    palette.setColor(QPalette::PlaceholderText, muted);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    palette.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    palette.setColor(QPalette::Disabled, QPalette::Button, disabledSurface);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, disabledText);
    application->setPalette(palette);
}

}  // namespace

AppPreferences &AppPreferences::Instance() {
    static AppPreferences *const instance = new AppPreferences;
    return *instance;
}

AppPreferences::AppPreferences() {
    reload();
    ApplyApplicationPalette();
    readComputeBackends();
    connect(this, &AppPreferences::packsDirectoryChanged, this, &AppPreferences::searchPreferencesChanged);
    connect(this, &AppPreferences::cpuWorkerCountChanged, this, &AppPreferences::searchPreferencesChanged);
    connect(this, &AppPreferences::cudaParallelSampleCountChanged, this,
            &AppPreferences::searchPreferencesChanged);
    connect(this, &AppPreferences::hipParallelSampleCountChanged, this,
            &AppPreferences::searchPreferencesChanged);
    connect(this, &AppPreferences::cudaCalibrationEnabledChanged, this,
            &AppPreferences::searchPreferencesChanged);
    connect(this, &AppPreferences::hipCalibrationEnabledChanged, this,
            &AppPreferences::searchPreferencesChanged);
    connect(this, &AppPreferences::computeBackendsChanged, this, &AppPreferences::searchPreferencesChanged);
    connect(&viewer::EcoMode::Instance(), &viewer::EcoMode::changed, this, &AppPreferences::ecoModeChanged);
}

void AppPreferences::reload() {
    packsDirectory_ = Stored(kPacksDirectoryKey, {});
    cpuWorkerCount_ = Stored(kCpuWorkerCountKey, QString::number(DefaultCpuWorkerCount()));
    cudaParallelSampleCount_ =
            Stored(kCudaParallelSampleCountKey, QString::number(kDefaultCudaParallelSampleCount));
    hipParallelSampleCount_ =
            Stored(kHipParallelSampleCountKey, QString::number(kDefaultCudaParallelSampleCount));
    cudaCalibrationEnabled_ = StoredCalibration(kCudaCalibrationEnabledKey, kCudaParallelSampleCountKey);
    hipCalibrationEnabled_ = StoredCalibration(kHipCalibrationEnabledKey, kHipParallelSampleCountKey);
    improvementSound_ = Stored(kImprovementSoundKey, QStringLiteral("off"));
    if (improvementSound_ != QLatin1String("first") && improvementSound_ != QLatin1String("every"))
        improvementSound_ = QStringLiteral("off");
    drawTargetsThroughBlocks_ = StoredBool(kDrawTargetsThroughBlocksKey, false);
    voiceFeedbackEnabled_ = StoredBool(kVoiceFeedbackKey,false);
    voiceConfirmConsequences_ = StoredBool(kVoiceConfirmConsequencesKey, false);
    voiceRunClearCommands_ = StoredBool(kVoiceRunClearCommandsKey, false);
    tabGhosts_ = StoredBool(kTabGhostsKey, false);
    checkpointNumbers_ = StoredBool(kCheckpointNumbersKey, true);
    trajectoryTailMs_ = std::clamp(Stored(kTrajectoryTailMsKey, {}).toInt(), 0, kMaxTrajectoryTailMs);
    for (size_t i = 0; i < graphicsView_.size(); ++i) {
        auto &state = graphicsView_[i];
        const bool enabled = uiSetting(QLatin1String(kGraphicsViewKeys[i]), false).toString() == QLatin1String("true");
        if (enabled == state.enabled) continue;
        state = {enabled, state.revision + 1, state.externalRevision + 1};
    }
    panelsLocked_ = StoredBool(kPanelsLockedKey, false);
    panelGaps_ = StoredBool(kPanelGapsKey, true);
    stadiumSphere_ = StoredBool(kStadiumSphereKey, false);
    togetherCars_ = StoredBool(kTogetherCarsKey, true);
    targetMouseEditingLocked_ = StoredBool(kTargetMouseEditingLockedKey, false);
    viewerVisible_ = StoredBool(kViewerVisibleKey, true);
    conditionReferenceShown_ = StoredBool(kConditionReferenceShownKey, true);
    codesShown_ = StoredBool(kCodesShownKey, false);
    emit packsDirectoryChanged();
    emit cpuWorkerCountChanged();
    emit cudaParallelSampleCountChanged();
    emit hipParallelSampleCountChanged();
    emit cudaCalibrationEnabledChanged();
    emit hipCalibrationEnabledChanged();
    emit improvementSoundChanged();
    emit drawTargetsThroughBlocksChanged();
    emit voiceRunClearCommandsChanged();
    emit voiceFeedbackEnabledChanged();
    emit voiceConfirmConsequencesChanged();
    emit tabGhostsChanged();
    emit checkpointNumbersChanged();
    emit trajectoryTailMsChanged();
    emit graphicsViewChanged();
    emit panelsLockedChanged();
    emit panelGapsChanged();
    emit stadiumSphereChanged();
    emit togetherCarsChanged();
    emit viewerVisibleChanged();
    emit conditionReferenceShownChanged();
    emit codesShownChanged();
    emit targetMouseEditingLockedChanged();
    emit resultsSavingChanged();
    emit resultFileNameChanged();
}

AppPreferences::~AppPreferences() {
    if (autoDetectionThread_ != nullptr) {
        autoDetectionThread_->wait();
        delete autoDetectionThread_;
    }
}

std::optional<std::uint32_t> AppPreferences::cpuThreads() const {
    bool parsed = false;
    const QString trimmed = cpuWorkerCount_.trimmed();
    const uint value = trimmed.toUInt(&parsed);
    if (!parsed || trimmed != cpuWorkerCount_ || value == 0u || value > kMaximumCpuWorkerCount)
        return std::nullopt;
    return value;
}

void AppPreferences::readComputeBackends() {
    // GPU backends: compiled in (developer builds) or a module installed
    // for this computer's GPU.
    ComputeModules &modules = ComputeModules::Instance();
    const compute::GpuStatus cuda = modules.Status(PhysicsBackend::Cuda);
    cudaAvailable_ = modules.Has(PhysicsBackend::Cuda) && cuda.ready;
    cudaStatusText_ = modules.UnavailableText(PhysicsBackend::Cuda);
    if (cudaStatusText_.isEmpty()) {
        cudaStatusText_ = QStringLiteral("CUDA ready: %1 (compute capability %2.%3).")
                                  .arg(QString::fromStdString(cuda.deviceName))
                                  .arg(cuda.computeMajor)
                                  .arg(cuda.computeMinor);
    }
    const compute::GpuStatus hip = modules.Status(PhysicsBackend::Hip);
    hipAvailable_ = modules.Has(PhysicsBackend::Hip) && hip.ready;
    hipStatusText_ = modules.UnavailableText(PhysicsBackend::Hip);
    if (hipStatusText_.isEmpty()) hipStatusText_ = QStringLiteral("HIP ready: %1").arg(QString::fromStdString(hip.deviceName));
    cudaCardName_ = cuda.ready && !cuda.deviceName.empty() ? QString::fromStdString(cuda.deviceName)
                                                           : QStringLiteral("NVIDIA graphics card");
    hipCardName_ = hip.ready && !hip.deviceName.empty() ? QString::fromStdString(hip.deviceName)
                                                        : QStringLiteral("AMD graphics card");
    diagnostics::Log("backend CUDA: %s", qUtf8Printable(cudaStatusText_));
    diagnostics::Log("backend HIP: %s", qUtf8Printable(hipStatusText_));
}

void AppPreferences::refreshComputeBackends() {
    readComputeBackends();
    emit computeBackendsChanged();
}

bool AppPreferences::multipleGpus() const {
    return ComputeModules::Instance().Has(PhysicsBackend::Cuda) &&
            ComputeModules::Instance().Has(PhysicsBackend::Hip);
}

void AppPreferences::setPacksDirectory(const QString &value) {
    clearAutoDetectedPacksDirectory();
    if (packsDirectory_ == value) return;
    packsDirectory_ = value;
    diagnostics::Log("packs folder: %s", qUtf8Printable(value));
    AppSettings::Instance().setValue(QLatin1String(kPacksDirectoryKey), value);
    emit packsDirectoryChanged();
}

bool AppPreferences::browseForPacksDirectory() {
    const QFileInfo current(packsDirectory_.isEmpty() ? autoDetectedPacksDirectory_ : packsDirectory_);
    const QString selected = OpenSystemDirectoryDialog(
            QStringLiteral("Select Packs directory"),
            current.isDir() ? current.absoluteFilePath() : QDir::homePath());
    if (selected.isEmpty()) return false;
    setPacksDirectory(selected);
    return true;
}

void AppPreferences::applyAutoDetectedPacksDirectory() {
    if (autoDetectedPacksDirectory_.isEmpty()) return;
    const QString detected = autoDetectedPacksDirectory_;
    setPacksDirectory(detected);
}

void AppPreferences::detectPacksDirectory(const QStringList *patterns) {
    if (autoDetectionScheduled_ || shuttingDown_ || !packsDirectory_.trimmed().isEmpty()) return;
    if (patterns == nullptr && gAutomaticPacksSearchScheduled.exchange(true, std::memory_order_relaxed))
        return;
    autoDetectionScheduled_ = true;
    const std::optional<QStringList> searched =
            patterns == nullptr ? std::nullopt : std::optional<QStringList>(*patterns);
    QTimer::singleShot(0, this, [this, searched]() {
        if (shuttingDown_ || !packsDirectory_.trimmed().isEmpty() || autoDetectionThread_ != nullptr) {
            autoDetectionScheduled_ = false;
            return;
        }
        QThread *const thread = QThread::create([this, searched]() {
            const QString detected =
                    searched ? FindInstalledPacksDirectory(*searched) : FindInstalledPacksDirectory();
            QMetaObject::invokeMethod(
                    this, [this, detected]() { publishAutoDetectedPacksDirectory(detected); },
                    Qt::QueuedConnection);
        });
        autoDetectionThread_ = thread;
        connect(thread, &QThread::finished, this, [this, thread]() {
            if (autoDetectionThread_ == thread) autoDetectionThread_ = nullptr;
            autoDetectionScheduled_ = false;
            thread->deleteLater();
        }, Qt::QueuedConnection);
        thread->start();
    });
}

void AppPreferences::publishAutoDetectedPacksDirectory(const QString &detected) {
    if (detected.isEmpty() || !packsDirectory_.trimmed().isEmpty()) return;
    autoDetectedPacksDirectory_ = detected;
    emit autoDetectedPacksDirectoryChanged();
}

void AppPreferences::clearAutoDetectedPacksDirectory() {
    if (autoDetectedPacksDirectory_.isEmpty()) return;
    autoDetectedPacksDirectory_.clear();
    emit autoDetectedPacksDirectoryChanged();
}

void AppPreferences::requestShutdown() {
    shuttingDown_ = true;
    if (autoDetectionThread_ != nullptr) autoDetectionThread_->requestInterruption();
}

bool AppPreferences::shutdownReady() const {
    return autoDetectionThread_ == nullptr || !autoDetectionThread_->isRunning();
}

QString AppPreferences::cpuWorkerWarning() const {
    bool parsed = false;
    const unsigned value = cpuWorkerCount_.trimmed().toUInt(&parsed);
    const unsigned threads = std::thread::hardware_concurrency();
    if (!parsed || threads == 0u || value <= threads) return {};
    return tr("This computer has %1 threads: more workers than that make the search slower, not faster.").arg(threads);
}

void AppPreferences::setCpuWorkerCount(const QString &value) {
    if (cpuWorkerCount_ == value) return;
    cpuWorkerCount_ = value;
    AppSettings::Instance().setValue(QLatin1String(kCpuWorkerCountKey), value);
    emit cpuWorkerCountChanged();
}

void AppPreferences::setCudaParallelSampleCount(const QString &value) {
    if (cudaParallelSampleCount_ == value) return;
    cudaParallelSampleCount_ = value;
    AppSettings::Instance().setValue(QLatin1String(kCudaParallelSampleCountKey), value);
    emit cudaParallelSampleCountChanged();
}

void AppPreferences::setHipParallelSampleCount(const QString &value) {
    if (hipParallelSampleCount_ == value) return;
    hipParallelSampleCount_ = value;
    AppSettings::Instance().setValue(QLatin1String(kHipParallelSampleCountKey), value);
    emit hipParallelSampleCountChanged();
}

void AppPreferences::noteCalibratedSampleCount(bool hip, const QString &value) {
    // (stored first: a count alone in the settings is one set by hand)
    AppSettings::Instance().setValue(QLatin1String(hip ? kHipCalibrationEnabledKey : kCudaCalibrationEnabledKey),
                                     hip ? hipCalibrationEnabled_ : cudaCalibrationEnabled_);
    if (hip)
        setHipParallelSampleCount(value);
    else
        setCudaParallelSampleCount(value);
}

void AppPreferences::setCudaCalibrationEnabled(bool value) {
    if (cudaCalibrationEnabled_ == value) return;
    cudaCalibrationEnabled_ = value;
    AppSettings::Instance().setValue(QLatin1String(kCudaCalibrationEnabledKey), value);
    emit cudaCalibrationEnabledChanged();
}

void AppPreferences::setHipCalibrationEnabled(bool value) {
    if (hipCalibrationEnabled_ == value) return;
    hipCalibrationEnabled_ = value;
    AppSettings::Instance().setValue(QLatin1String(kHipCalibrationEnabledKey), value);
    emit hipCalibrationEnabledChanged();
}

void AppPreferences::setImprovementSound(const QString &value) {
    const QString mode = value == QLatin1String("first") || value == QLatin1String("every")
            ? value : QStringLiteral("off");
    if (improvementSound_ == mode) return;
    improvementSound_ = mode;
    AppSettings::Instance().setValue(QLatin1String(kImprovementSoundKey), mode);
    emit improvementSoundChanged();
}

void AppPreferences::playImprovementSound() {
    chime_.Play();
}

void AppPreferences::setDrawTargetsThroughBlocks(bool value) {
    if (drawTargetsThroughBlocks_ == value) return;
    drawTargetsThroughBlocks_ = value;
    AppSettings::Instance().setValue(QLatin1String(kDrawTargetsThroughBlocksKey), value);
    emit drawTargetsThroughBlocksChanged();
}

namespace {
VoiceFeedbackLog feedbackFile(){
    return VoiceFeedbackLog(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("voice-feedback"));
}
// Read, append and clear are ordered by the GUI thread posting to one event
// queue. No filesystem sync or clipboard aggregation on the recognition path.
std::atomic<bool> feedbackQueued{false};
class FeedbackQueue {
public:
    FeedbackQueue() {
        feedbackQueued=true;
        target.moveToThread(&worker);
        worker.setObjectName("voice-feedback");
        worker.start();
        // The shipping app uses _Exit after app.exec(). Flush the accepted
        // text rows at normal close without relying on static destructors.
        if(auto *app=QCoreApplication::instance())
            QObject::connect(app,&QCoreApplication::aboutToQuit,&target,[]{},Qt::BlockingQueuedConnection);
    }
    ~FeedbackQueue() {
        QMetaObject::invokeMethod(&target, []{}, Qt::BlockingQueuedConnection);
        worker.quit();worker.wait();
    }
    QThread worker;
    QObject target;
};
FeedbackQueue &feedbackQueue(){static FeedbackQueue queue;return queue;}
template<class Fn> void queueFeedback(Fn fn){
    QMetaObject::invokeMethod(&feedbackQueue().target,std::move(fn),Qt::QueuedConnection);
}
}
void AppPreferences::FlushVoiceFeedback(){
    if(feedbackQueued)QMetaObject::invokeMethod(&feedbackQueue().target,[]{},Qt::BlockingQueuedConnection);
}
void AppPreferences::feedbackNotice(const QString &text){
    voiceFeedbackNotice_=text;emit voiceFeedbackNoticeChanged();
}
void AppPreferences::setVoiceFeedbackEnabled(bool enabled){
    if(voiceFeedbackEnabled_==enabled)return;
    voiceFeedbackEnabled_=enabled;
    AppSettings::Instance().setValue(QLatin1String(kVoiceFeedbackKey),enabled);
    feedbackNotice({});emit voiceFeedbackEnabledChanged();
}
void AppPreferences::beginVoiceFeedback(){ResetAnsweredVoiceVersion();}
QString AppPreferences::feedbackModuleVersion()const{return AnsweredVoiceVersion();}
void AppPreferences::recordVoiceFeedback(const QString &source,const QString &engine,const QString &version,
    const QString &transcript,const QString &command,const QString &status,const QString &message,const QString &configuredVersion){
    if(!voiceFeedbackEnabled_)return;
    const auto file=feedbackFile();
    const auto time=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    queueFeedback([=]{
        if(!file.append(true,source,engine,version,transcript,command,status,message,time,configuredVersion))
            QMetaObject::invokeMethod(this,[this]{feedbackNotice(tr("Couldn’t write the local feedback log."));});
    });
}
void AppPreferences::openVoiceFeedbackFolder(){
    const auto file=feedbackFile();
    if(!file.exists()){feedbackNotice(tr("No logged commands yet."));return;}
    if(!QDesktopServices::openUrl(QUrl::fromLocalFile(file.folder()))) feedbackNotice(tr("Couldn’t open the log folder."));
}
void AppPreferences::copyFailedVoiceFeedback(){
    const auto file=feedbackFile();
    queueFeedback([this,file]{
        bool readOk=false;const auto text=file.failedText(&readOk);
        QMetaObject::invokeMethod(this,[this,text,readOk]{
            if(!readOk){feedbackNotice(tr("Couldn’t read the local feedback log. Try again."));return;}
            if(text.isEmpty()){feedbackNotice(tr("No failed commands to copy."));return;}
            QApplication::clipboard()->setText(text);feedbackNotice(tr("Copied unsuccessful commands."));
        });
    });
}
void AppPreferences::clearVoiceFeedback(){
    const auto file=feedbackFile();
    queueFeedback([this,file]{const auto ok=file.clear();
        QMetaObject::invokeMethod(this,[this,ok]{feedbackNotice(ok?tr("Log cleared."):tr("Couldn’t clear the log."));});
    });
}
void AppPreferences::setVoiceConfirmConsequences(bool value) {
    if (voiceConfirmConsequences_ == value) return;
    voiceConfirmConsequences_ = value;
    AppSettings::Instance().setValue(QLatin1String(kVoiceConfirmConsequencesKey), value);
    emit voiceConfirmConsequencesChanged();
}
void AppPreferences::setVoiceRunClearCommands(bool value) {
    if (voiceRunClearCommands_ == value) return;
    voiceRunClearCommands_ = value;
    AppSettings::Instance().setValue(QLatin1String(kVoiceRunClearCommandsKey), value);
    emit voiceRunClearCommandsChanged();
}

bool AppPreferences::ecoMode() const {
    return viewer::EcoMode::Instance().on();
}

QString AppPreferences::ecoModeNote() const {
    const viewer::EcoMode &eco = viewer::EcoMode::Instance();
    if (!eco.automatic() || !eco.on()) return {};
    return tr("On by itself: this graphics card has %1 of memory.").arg(viewer::EcoMode::CardMemoryText());
}

void AppPreferences::setEcoMode(bool value) {
    viewer::EcoMode::Instance().setOn(value);
    // (the map the cards' previews keep loaded goes too)
    if (value) viewer::ModuleRunPreview::ReleaseMap();
    diagnostics::Log("settings: eco mode %s", value ? "on" : "off");
    emit ecoModeChanged();
}

void AppPreferences::setTabGhosts(bool value) {
    if (tabGhosts_ == value) return;
    tabGhosts_ = value;
    AppSettings::Instance().setValue(QLatin1String(kTabGhostsKey), value);
    emit tabGhostsChanged();
}

void AppPreferences::setStadiumSphere(bool value) {
    if (stadiumSphere_ == value) return;
    stadiumSphere_ = value;
    AppSettings::Instance().setValue(QLatin1String(kStadiumSphereKey), value);
    emit stadiumSphereChanged();
}

void AppPreferences::setCheckpointNumbers(bool value) {
    if (checkpointNumbers_ == value) return;
    checkpointNumbers_ = value;
    AppSettings::Instance().setValue(QLatin1String(kCheckpointNumbersKey), value);
    emit checkpointNumbersChanged();
}

void AppPreferences::setTrajectoryTailMs(int value) {
    value = std::clamp(value, 0, kMaxTrajectoryTailMs);
    if (trajectoryTailMs_ == value) return;
    trajectoryTailMs_ = value;
    AppSettings::Instance().setValue(QLatin1String(kTrajectoryTailMsKey), value);
    emit trajectoryTailMsChanged();
}

void AppPreferences::setPanelsLocked(bool value) {
    if (panelsLocked_ == value) return;
    panelsLocked_ = value;
    AppSettings::Instance().setValue(QLatin1String(kPanelsLockedKey), value);
    emit panelsLockedChanged();
}

void AppPreferences::setPanelGaps(bool value) {
    if (panelGaps_ == value) return;
    panelGaps_ = value;
    AppSettings::Instance().setValue(QLatin1String(kPanelGapsKey), value);
    emit panelGapsChanged();
}

void AppPreferences::setTogetherCars(bool value) {
    if (togetherCars_ == value) return;
    togetherCars_ = value;
    AppSettings::Instance().setValue(QLatin1String(kTogetherCarsKey), value);
    emit togetherCarsChanged();
}

void AppPreferences::setViewerVisible(bool value) {
    if (viewerVisible_ == value) return;
    viewerVisible_ = value;
    AppSettings::Instance().setValue(QLatin1String(kViewerVisibleKey), value);
    emit viewerVisibleChanged();
}

void AppPreferences::setConditionReferenceShown(bool value) {
    if (conditionReferenceShown_ == value) return;
    conditionReferenceShown_ = value;
    AppSettings::Instance().setValue(QLatin1String(kConditionReferenceShownKey), value);
    emit conditionReferenceShownChanged();
}

void AppPreferences::setCodesShown(bool value) {
    if (codesShown_ == value) return;
    codesShown_ = value;
    AppSettings::Instance().setValue(QLatin1String(kCodesShownKey), value);
    emit codesShownChanged();
}

double AppPreferences::boxHeight(const QString &box, double fallback) const {
    bool number = false;
    const double height =
            AppSettings::Instance().value(QLatin1String(kBoxHeightsPrefix) + box).toDouble(&number);
    return number && height > 0.0 ? height : fallback;
}

void AppPreferences::setBoxHeight(const QString &box, double height) {
    if (box.isEmpty()) return;
    if (height > 0.0) AppSettings::Instance().setValue(QLatin1String(kBoxHeightsPrefix) + box, std::round(height));
    else AppSettings::Instance().remove(QLatin1String(kBoxHeightsPrefix) + box);
}

void AppPreferences::setTargetMouseEditingLocked(bool value) {
    if (targetMouseEditingLocked_ == value) return;
    targetMouseEditingLocked_ = value;
    AppSettings::Instance().setValue(QLatin1String(kTargetMouseEditingLockedKey), value);
    emit targetMouseEditingLockedChanged();
}

QString AppPreferences::resultsFolder() const {
    return QDir::toNativeSeparators(SearchSessionStore::Root());
}

bool AppPreferences::resultsFolderChosen() const {
    return !AppSettings::Instance().value(QLatin1String(SearchSessionStore::kResultsFolderKey)).toString().isEmpty();
}

QString AppPreferences::resultFileName() const {
    return AppSettings::Instance().value(QLatin1String(SearchSessionStore::kResultFileNameKey)).toString();
}

void AppPreferences::setResultsFolder(const QString &value) {
    const QString folder = value.isEmpty() ? QString() : QDir::cleanPath(value);
    if (AppSettings::Instance().value(QLatin1String(SearchSessionStore::kResultsFolderKey)).toString() == folder)
        return;
    AppSettings::Instance().setValue(QLatin1String(SearchSessionStore::kResultsFolderKey), folder);
    diagnostics::Log("settings: results folder %s", qUtf8Printable(SearchSessionStore::Root()));
    emit resultsSavingChanged();
}

void AppPreferences::setResultFileName(const QString &value) {
    if (resultFileName() == value) return;
    AppSettings::Instance().setValue(QLatin1String(SearchSessionStore::kResultFileNameKey), value);
    emit resultFileNameChanged();
}

void AppPreferences::openResultsFolder() const {
    const QString folder = SearchSessionStore::Root();
    QDir().mkpath(folder);
    QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

bool AppPreferences::browseForResultsFolder() {
    const QString selected =
            OpenSystemDirectoryDialog(QStringLiteral("Save search results to"), SearchSessionStore::Root());
    if (selected.isEmpty()) return false;
    setResultsFolder(selected);
    return true;
}

QStringList AppPreferences::compactPanels() const {
    return AppSettings::Instance().value(QStringLiteral("ui/compactPanels")).toStringList();
}

void AppPreferences::toggleCompactPanel(const QString &panelId) {
    QStringList panels = compactPanels();
    if (!panels.removeAll(panelId)) panels.append(panelId);
    AppSettings::Instance().setValue(QStringLiteral("ui/compactPanels"), panels);
    emit compactPanelsChanged();
}

QVariantList AppPreferences::questions() const {
    const auto choice = [](const QString &label, const QString &value) {
        return QVariantMap{{QStringLiteral("label"), label}, {QStringLiteral("value"), value}};
    };
    const QVariantMap ask = choice(tr("Ask each time"), QStringLiteral("ask"));
    return {
            QVariantMap{{QStringLiteral("id"), QStringLiteral("openRun")},
                        {QStringLiteral("title"), tr("Opening a map or replay while this tab has something")},
                        {QStringLiteral("choices"),
                         QVariantList{ask,
                                      choice(tr("A new TAS, in a new tab"), QStringLiteral("newTas-newTab")),
                                      choice(tr("A new TAS, in this tab"), QStringLiteral("newTas-thisTab")),
                                      choice(tr("The TAS it comes from (else a new one), in a new tab"),
                                             QStringLiteral("suggestedTas-newTab")),
                                      choice(tr("The TAS it comes from (else a new one), in this tab"),
                                             QStringLiteral("suggestedTas-thisTab"))}}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("replaceBase")},
                        {QStringLiteral("title"), tr("Extracting a replay's inputs over the base inputs")},
                        {QStringLiteral("choices"),
                         QVariantList{ask, choice(tr("Replace them"), QStringLiteral("replace"))}}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("closeSearchingTab")},
                        {QStringLiteral("title"), tr("Closing a tab that is searching")},
                        {QStringLiteral("choices"),
                         QVariantList{ask, choice(tr("Close it (its search stops)"), QStringLiteral("close"))}}},
    };
}

QString AppPreferences::answer(const QString &question) const {
    return AppSettings::Instance().value(QStringLiteral("questions/") + question, QStringLiteral("ask")).toString();
}

void AppPreferences::setAnswer(const QString &question, const QString &choice) {
    if (answer(question) == choice) return;
    AppSettings::Instance().setValue(QStringLiteral("questions/") + question, choice);
    ++answersRevision_;
    emit answersChanged();
}

QVariant AppPreferences::uiSetting(const QString &key, const QVariant &fallback) const {
    return AppSettings::Instance().value(QStringLiteral("ui/") + key, fallback);
}

void AppPreferences::setUiSetting(const QString &key, const QVariant &value) {
    for (size_t i = 0; i < kGraphicsViewKeys.size(); ++i) {
        if (key != QLatin1String(kGraphicsViewKeys[i])) continue;
        setGraphicsView(static_cast<GraphicsViewOption>(i), value.toString() == QLatin1String("true"), true);
        return;
    }
    AppSettings::Instance().setValue(QStringLiteral("ui/") + key, value);
    emit uiSettingChanged(key);
}

void AppPreferences::setGraphicsView(GraphicsViewOption option, bool value, bool external) {
    const auto index = static_cast<size_t>(option);
    auto &state = graphicsView_[index];
    if (state.enabled == value) return;
    state = {value, state.revision + 1, state.externalRevision + (external ? 1 : 0)};
    const QString key = QLatin1String(kGraphicsViewKeys[index]);
    AppSettings::Instance().setValue(QStringLiteral("ui/") + key, value);
    emit graphicsViewChanged();
    emit uiSettingChanged(key);
}

bool AppPreferences::applyLocalGraphicsView(GraphicsViewOption option, bool expected, bool wanted, quint64 externalRevision) {
    const auto before = graphicsViewPreference(option);
    if (before.enabled != expected || before.externalRevision != externalRevision) return false;
    setGraphicsView(option, wanted, false);
    const auto after = graphicsViewPreference(option);
    return after.enabled == wanted && after.externalRevision == externalRevision;
}

bool AppPreferences::keyboardIsAzerty() const {
    return KeyboardLettersAreAzerty();
}

QString AppPreferences::formatCompactNumber(double value) const {
    return FormatCompactNumber(value);
}

QString AppPreferences::formatSpeed(double metersPerSecond) const {
    return QString::fromStdString(FormatDisplaySpeed(metersPerSecond));
}

}  // namespace forevertas::app
