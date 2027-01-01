// Real room protocol, no public relay: one host, two native worker processes.
// CPU is the default. CUDA/HIP routes are opt-in and fail if either worker
// doesn't actually enter and complete the specified compute backend.
#include "searches/window_clock_evidence.h"
#include "remote_parity_fixtures.h"
#include "remote_parity_loopback_broker.h"
#include "app/compute_modules.h"
#include "app/remote/remote_codec.h"
#include "app/remote/remote_hub.h"
#include "app/remote/remote_worker.h"
#include "app/remote/search_capabilities.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QWebSocket>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

using namespace forevertas;
using namespace forevertas::app;
using namespace forevertas::app::remote;
using room_parity::Check;
namespace {
using Backend = PhysicsBackend;

void Pump() {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    QThread::msleep(1);
}
template<class F> void Until(F f, int ms, const char* message) {
    QElapsedTimer clock;
    clock.start();
    while (!f() && clock.elapsed() < ms) Pump();
    Check(f(), message);
}
Backend BackendFor(const QString& mode) {
    if(mode=="cpu") return Backend::MultiThreadedCpu;
    if(mode=="cuda") return Backend::Cuda;
    if(mode=="hip") return Backend::Hip;
    throw std::invalid_argument("worker route must be cpu, cuda or hip");
}
void Record(const QString& path,const QJsonObject& item) {
    QFile f(path);
    Check(f.open(QIODevice::WriteOnly|QIODevice::Append),"cannot open worker evidence");
    const QByteArray row=QJsonDocument(item).toJson(QJsonDocument::Compact)+'\n';
    Check(f.write(row)==row.size() && f.flush(),"cannot write native worker evidence");
}
constexpr auto kClientEnv = "FTQA_GROUP_CLIENT_URL";
constexpr auto kLenderOneEnv = "FTQA_GROUP_WORKER_URL_1";
constexpr auto kLenderTwoEnv = "FTQA_GROUP_WORKER_URL_2";
constexpr auto kOwnEndpointEnv = "FTQA_NATIVE_WORKER_WS";

// Every fixture that reads the last improvement's car.
bool IsLast(const QString &feature) { return feature.startsWith("last"); }
bool EveryBestShown(const SearchRequest &req) {
    return req.condition && req.condition->UsesLastImprovementState();
}

QUrl PrivateLoopback(const char *variable) {
    // The local launcher supplies ephemeral membership credentials in the
    // path/query. Never echo a URL (including on failure) or resolve a host name.
    const auto url = QUrl::fromEncoded(qgetenv(variable), QUrl::StrictMode);
    Check(url.isValid() && url.scheme() == "ws" && url.host() == "127.0.0.1" &&
          url.port() > 0 && url.userInfo().isEmpty() && !url.hasFragment() && !url.path().isEmpty(),
          "expected an explicit ws://127.0.0.1 endpoint from the local QA launcher");
    return url;
}

// A real elapsed-time control between native baseline and mutation/batch.
// Never inject a timestamp or require clocks on different devices to match.
void DelayFirstMutation(SearchRunControl &control) {
    auto before=control.beginIteration;
    auto once=std::make_shared<std::once_flag>();
    control.beginIteration=[before,once] {
        if(before && !before()) return false;
        std::call_once(*once,[]{std::this_thread::sleep_for(std::chrono::milliseconds(850));});
        return true;
    };
}

int Worker(const QStringList& args) {
    Check(args.size()==7,"--worker URL PACKS NAME ROUTE TRACE");
    const bool privateEndpoint = args[2] == "--private-worker-endpoint";
    const QUrl url = privateEndpoint ? PrivateLoopback(kOwnEndpointEnv) : QUrl(args[2]);
    if (privateEndpoint) {
        qunsetenv(kOwnEndpointEnv);
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    }
    Check(url.isValid() && url.scheme()=="ws" && url.host()=="127.0.0.1" && url.port()>0,
          "test workers can only connect to a loopback room");
    const Backend expected=BackendFor(args[5]);
    auto& modules=ComputeModules::Instance();
    if(IsGpuBackend(expected)) Check(modules.Has(expected),"requested native GPU module unavailable");
    const bool wide = qEnvironmentVariableIsSet("FTQA_WINDOW_WIDE_CPU");
    QJsonObject lends{{"machine",args[4]},{"gpus",QJsonArray{}},{"cpu",QJsonObject{{"name","loopback"},{"threads",wide ? 2 : 1}}}};
    if(IsGpuBackend(expected)) lends["gpus"]=QJsonArray{QJsonObject{{"backend",args[5]},{"name","native"}}};
    std::mutex writer;
    RemoteWorker worker(args[3],[&](const SearchRequest& req,const SearchRunControl* control) {
        const auto actual=QString::fromStdString(std::string(PhysicsBackendId(req.backend)));
        if (wide) Check(req.backend==Backend::MultiThreadedCpu && req.parallelSampleCount==2u,
                        "requested two actual CPU worker threads, got a different route");
        if(expected==Backend::MultiThreadedCpu)
            Check(req.backend==Backend::MultiThreadedCpu || req.backend==Backend::OptimizedCpu,
                  "room dispatched a non-CPU route to CPU worker");
        else Check(req.backend==expected,"room silently changed requested GPU backend");
        // Observe an existing ordered admission callback; do not install
        // a callback on an ordinary route that did not have one.
        std::mutex observations;
        QJsonArray rows;
        std::optional<SearchRunControl> observed;
        if(control && control->attemptCompleted) {
            observed=*control;
            auto next=control->attemptCompleted;
            observed->attemptCompleted=[&observations,&rows,next](auto id,auto update) {
                if(id) {const std::lock_guard<std::mutex> hold(observations); rows.append(QString::number(*id));}
                next(id,std::move(update));
            };
        }
        if (control && AttemptWindowNeedsClock(req)) {
            if (!observed) observed=*control;
            DelayFirstMutation(*observed);
        }
        const auto minScoreTime=req.evaluationTarget.settings.find("minTimeMs");
        const bool improvementClock=control && AttemptWindowNeedsClock(req) &&
                minScoreTime!=req.evaluationTarget.settings.end() && minScoreTime->second=="300";
        std::optional<double> firstPhysicalSpeed;
        if(improvementClock) {
            if(!observed) observed=*control;
            const auto prior=observed->liveChanged;
            observed->liveChanged=[&,prior](const SearchLiveUpdate &u) {
                if(u.winningIterationIndex==0u && u.bestEvaluationTimeMs==300.0)
                    firstPhysicalSpeed=u.bestScore;
                if(prior)prior(u);
            };
        }
        const bool indexed=qEnvironmentVariableIsSet("FTQA_WINDOW_INDEXED_MT");
        std::atomic<unsigned> began{0};
        std::atomic<bool> publishedMidSearch{false};
        if (indexed) {
            Check(control && control->iterationIndexOffset==1u && control->iterationIndexStride==2u &&
                  control->iterationLimit==32u, "expected the real offset/stride native lender control");
            if (!observed) observed=*control;
            const auto prior=observed->beginIteration;
            observed->beginIteration=[&,prior] {
                if (prior && !prior()) return false;
                ++began;
                // Give the real 100ms live reducer time to publish. Never
                // wait for its callback while holding an admission lock.
                std::this_thread::sleep_for(std::chrono::milliseconds(32));
                return true;
            };
            const auto live=observed->liveChanged;
            observed->liveChanged=[&,live](const SearchLiveUpdate &update) {
                if (update.winningIterationIndex==1u && began.load()<32u) publishedMidSearch=true;
                if(live) live(update);
            };
        }
        auto run = [&] {
            try { return modules.RunSearch(req,observed ? &*observed : control); }
            catch (const NoEligibleEvaluation &error) {
                if (error.attemptWindow) {
                    const std::lock_guard<std::mutex> lock(writer);
                    Record(args[6],{{"machine",args[4]},{"pid",QCoreApplication::applicationPid()},
                                   {"backend",actual},{"iterations",QString::number(error.attemptWindow->iterations)},
                                   {"attemptRows",rows},{"noEligible",true}});
                }
                throw;
            }
        };
        auto result=run();
        if (indexed) {
            Check(began==32u && publishedMidSearch,
                  "nonzero-offset, strided scripted worker only published after its final attempt");
            std::cout<<"Strided CPU lender published ID1 before finishing its 32 attempts.\n";
        }
        if (req.condition && AttemptWindowNeedsClock(req)) {
            Check(result.windowClock && !result.windowClock->observations.empty(), "missing original worker-clock receipt");
            const auto &w=*result.windowClock;
            Check(w.ordinal==2 && w.observations.back().second-w.restart>=0.65,
                  "native worker was not beyond the controlled real-clock threshold");
            if (improvementClock) {
                Check(w.improvement-w.restart>=0.65 && w.observations.front().second-w.improvement<0.65 &&
                      firstPhysicalSpeed && *firstPhysicalSpeed<result.bestScore && result.bestEvaluationTimeMs==800.0,
                      "native clock did not preserve the intervening actual speed improvement");
                std::cout<<"Native improvements: car speed "<<*firstPhysicalSpeed<<" at 300 ms then "
                         <<result.bestScore<<" at 800 ms; original last-improvement and restart epochs differ.\n";
            }
        }
        const std::lock_guard<std::mutex> lock(writer);
        Record(args[6],{{"machine",args[4]},{"pid",QCoreApplication::applicationPid()},
                        {"backend",actual},{"iterations",QString::number(result.iterations)},
                        {"winningId",result.winningIterationIndex ? QString::number(*result.winningIterationIndex) : QString{}},
                        {"clockBatch",result.windowClock && result.windowClock->batch},
                        {"clockOrdinal",result.windowClock ? QString::number(result.windowClock->ordinal) : QString{}},
                        {"nativeClockRows",result.windowClock ? qint64(result.windowClock->observations.size()) : 0},
                        {"attemptRows",rows}});
        return result;
    },lends);
    QObject::connect(&worker,&RemoteWorker::finished,QCoreApplication::instance(),&QCoreApplication::quit);
    // The parent places this private sentinel only after the final response
    // and trace have been consumed. Return normally through RemoteWorker's
    // destructor so backend and sanitizer teardown can complete.
    const QString quitFile = args[6] + QStringLiteral(".quit");
    QTimer quitCheck;
    QObject::connect(&quitCheck, &QTimer::timeout, &worker, [quitFile] {
        if (QFileInfo::exists(quitFile)) QCoreApplication::quit();
    });
    quitCheck.start(100);
    worker.setGroup(args[1] == "--group-worker");
    worker.connectTo(url);
    if (privateEndpoint) {
        // Test-only observations of this worker's own native socket. The
        // production hello is queued on connected; post our ping after it.
        auto *wire = worker.findChild<QWebSocket *>(QString(), Qt::FindDirectChildrenOnly);
        Check(wire != nullptr, "native group worker did not create its own socket");
        const auto mark = [base = args[6]](const QString &suffix) {
            QFile f(base + suffix);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) QCoreApplication::exit(2);
        };
        QObject::connect(wire, &QWebSocket::connected, &worker, [wire] {
            QMetaObject::invokeMethod(wire, [wire] { wire->ping("native-hello-sent"); }, Qt::QueuedConnection);
        });
        QObject::connect(wire, &QWebSocket::pong, &worker, [mark](quint64, const QByteArray &v) {
            if (v == "native-hello-sent") mark(".joined");
        });
        QObject::connect(wire, &QWebSocket::textMessageReceived, &worker, [mark](const QString &msg) {
            const auto packet = QJsonDocument::fromJson(msg.toUtf8()).object();
            if (packet.value("search").toString().isEmpty()) return;
            if (packet.value("type") == "ordered-reserve") mark(".reserved");
            if (packet.value("type") == "stop" && !packet.contains("job")) mark(".stopped");
        });
    }
    return QCoreApplication::exec();
}

struct Children {
    std::array<QProcess,2> processes;
    std::array<QString,2> names{QStringLiteral("parity-one"),QStringLiteral("parity-two")};
    std::array<QString,2> files;
    QTemporaryDir root;
    std::array<qint64, 2> nativePids{};
    std::array<bool, 2> instrumented{};
    std::optional<bool> closed;

    bool nativeChild(std::size_t lane, qint64 pid) const {
        if (!instrumented[lane]) return pid == nativePids[lane];
#if defined(Q_OS_LINUX)
        // The directly launched sanitizer owns its inferior. Check the
        // live child ancestry, not merely a backend string in the log.
        for (int edge = 0; edge < 6 && pid > 1; ++edge) {
            if (pid == nativePids[lane]) return edge > 0;
            QFile status(QStringLiteral("/proc/%1/status").arg(pid));
            if (!status.open(QIODevice::ReadOnly)) return false;
            qint64 parent = 0;
            // procfs advertises size 0, so QFile::atEnd() can be true
            // until the first read even though status contains PPid.
            const auto lines = status.read(64 * 1024).split('\n');
            for (const auto &line : lines) {
                if (line.startsWith("PPid:")) { parent = line.mid(5).trimmed().toLongLong(); break; }
            }
            pid = parent;
        }
#endif
        return false;
    }

    bool close() {
        if (closed) return *closed;
        bool clean = true;
        for (std::size_t i = 0; i < processes.size(); ++i) {
            if (processes[i].state() == QProcess::NotRunning) continue;
            QFile quit(files[i] + QStringLiteral(".quit"));
            if (!quit.open(QIODevice::WriteOnly | QIODevice::Truncate)) clean = false;
        }
        // One deadline for both workers, not eight seconds per worker. Pump
        // Qt so any final socket close and process notification is delivered.
        QElapsedTimer timer;
        timer.start();
        const auto running = [&] {
            return std::any_of(processes.cbegin(), processes.cend(),
                               [](const QProcess &p) { return p.state() != QProcess::NotRunning; });
        };
        while (running() && timer.elapsed() < 8000) Pump();
        for (std::size_t i = 0; i < processes.size(); ++i) {
            auto &child = processes[i];
            if (child.state() != QProcess::NotRunning) {
                clean = false;
                child.terminate();
                if (!child.waitForFinished(2000)) { child.kill(); child.waitForFinished(2000); }
            }
            if (nativePids[i] == 0) continue;
            if (child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0) clean = false;
            std::cout << names[i].toStdString() << " pid " << nativePids[i] << ": exit " << child.exitCode()
                      << (child.exitStatus() == QProcess::NormalExit ? " (normal)" : " (abnormal)") << std::endl;
        }
        closed = clean;
        return clean;
    }
    void finish() { Check(close(), "native worker did not exit cleanly after its quit request"); }
    ~Children() { (void)close(); }
    void start(const QUrl& url,const QString& packs,const std::array<QString,2>& routes, std::size_t count = 2, bool group = false,
               const std::array<QUrl, 2> *privateEndpoints = nullptr) {
        Check(count > 0 && count <= processes.size(), "invalid native worker count");
        Check(root.isValid(),"no temporary path for isolated worker traces");
        for(size_t i=0;i<count;++i) {
            files[i]=root.filePath(names[i]+".jsonl");
            auto &child = processes[i];
            QString address = url.toString();
            if (privateEndpoints) {
                // A lender receives only its own ephemeral endpoint; no
                // credential-bearing URL is placed in argv or forwarded logs.
                auto env = QProcessEnvironment::systemEnvironment();
                env.remove(kClientEnv); env.remove(kLenderOneEnv); env.remove(kLenderTwoEnv);
                env.insert(kOwnEndpointEnv, QString::fromLatin1(privateEndpoints->at(i).toEncoded()));
                child.setProcessEnvironment(env);
                child.setProcessChannelMode(QProcess::SeparateChannels);
                address = QStringLiteral("--private-worker-endpoint");
            } else {
                child.setProcessChannelMode(QProcess::ForwardedChannels);
            }
            const auto executable = QCoreApplication::applicationFilePath();
            const QStringList args{group ? "--group-worker" : "--worker", address, packs, names[i], routes[i], files[i]};
#if defined(Q_OS_LINUX)
            instrumented[i] = routes[i] == "cuda" &&
                              qEnvironmentVariableIntValue("FTQA_DIRECT_CUDA_MEMCHECK") == 1;
#endif
            if (instrumented[i]) {
                const QStringList sanitizer{"--tool", "memcheck", "--error-exitcode", "99", "--print-limit", "12",
                                            "--leak-check", "full", executable};
                child.start(QStringLiteral("/usr/local/cuda/bin/compute-sanitizer"), sanitizer + args);
            } else {
                child.start(executable, args);
            }
            Check(child.waitForStarted(4000),"native worker subprocess failed to start");
            nativePids[i] = child.processId();
            Check(nativePids[i] > 0, "native worker started without a PID");
        }
    }
    void evidence(const std::array<QString,2>& routes, std::size_t count = 2) const {
        Check(count > 0 && count <= files.size(), "invalid worker evidence count");
        for(size_t i=0;i<count;++i) {
            QFile f(files[i]);Check(f.open(QIODevice::ReadOnly),"one of the two workers never completed a dispatched search");
            std::uint64_t total=0;unsigned jobs=0;qsizetype rows=0;
            while(!f.atEnd()) {
                const QJsonObject j=QJsonDocument::fromJson(f.readLine()).object();
                const auto kind=j.value("backend").toString();
                bool ok=false;const auto n=j.value("iterations").toString().toULongLong(&ok);
                const auto pid = j.value("pid").toInteger();
                Check(ok && j.value("machine").toString() == names[i] && nativeChild(i, pid),
                      "worker evidence lacks native identity or iterations");
                if (instrumented[i]) std::cout << names[i].toStdString() << " CUDA inferior pid " << pid
                                                << " owns work under sanitizer pid " << nativePids[i] << '\n';
                const auto want=BackendFor(routes[i]);
                Check(kind==QString::fromStdString(std::string(PhysicsBackendId(want))) ||
                    (want==Backend::MultiThreadedCpu && kind==QString::fromStdString(std::string(PhysicsBackendId(Backend::OptimizedCpu)))),
                      "reported native worker route differs");
                total+=n;++jobs;rows+=j.value("attemptRows").toArray().size();
            }
            std::cout << names[i].toStdString()<<": "<<routes[i].toStdString()<<" completed "<<total<<" attempts in "<<jobs<<" native jobs ("<<rows<<" observed ordered rows)\n";
            Check(jobs!=0 && total!=0,"one worker completed zero attempts");
        }
    }
};
// Keep accepted events rather than the whole progress stream; elapsed time
// and worker-local counters are deliberately not part of deterministic data.
using Trace = std::vector<SearchLiveUpdate>;

template<class W> void CheckWinner(const W &a, const W &b) {
    Check(a.winnerSource == b.winnerSource && a.winningIterationIndex == b.winningIterationIndex,
          "winning source or iteration differs");
    Check(a.bestScore == b.bestScore && a.metricValues == b.metricValues && a.objectiveScores == b.objectiveScores,
          "winning score, objectives or metrics differ");
    const auto &x = a.bestState;
    const auto &y = b.bestState;
    auto eq = [](const auto &l, const auto &r) { return l.x == r.x && l.y == r.y && l.z == r.z; };
    Check(a.bestEvaluationTimeMs == b.bestEvaluationTimeMs && x.timeMs == y.timeMs &&
          x.stuntsScore == y.stuntsScore && x.checkpointsCollected == y.checkpointsCollected &&
          x.respawnCount == y.respawnCount && eq(x.car.position, y.car.position) && eq(x.car.linearSpeed, y.car.linearSpeed) &&
          eq(x.car.angularSpeed, y.car.angularSpeed) && x.car.rotationX == y.car.rotationX &&
          x.car.rotationY == y.car.rotationY && x.car.rotationZ == y.car.rotationZ && x.car.rotationW == y.car.rotationW,
          "winning pose, time, counters or native Stunts points differ");
    Check(std::equal(a.bestInputs.begin(), a.bestInputs.end(), b.bestInputs.begin(), b.bestInputs.end(), SameInputEvent),
          "real winning input events differ");
}
template<class F> SearchResult Search(F run,std::uint64_t budget,Trace& trace,std::function<void()> abortPending={}) {
    std::mutex lock;
    std::atomic<bool> stop{false};
    SearchRunControl control;
    control.iterationLimit=budget;
    control.sampleBestTimeline=false;control.sampleImprovementTimelines=false;
    control.stopRequested=[&]{return stop.load();};
    control.liveChanged=[&](const SearchLiveUpdate& u) {
        if(u.winnerSource!=SearchWinnerSource::Mutation || !u.winningIterationIndex) return;
        const std::lock_guard<std::mutex> hold(lock);
        if (trace.empty() || trace.back().winningIterationIndex != u.winningIterationIndex ||
            trace.back().bestScore != u.bestScore) trace.push_back(u);
    };
    auto task=std::async(std::launch::async,[&]{return run(&control);});
    QElapsedTimer clock; clock.start();
    for(;;) {
        if(task.wait_for(std::chrono::milliseconds(0))==std::future_status::ready)break;
        if(clock.elapsed()>90000)stop=true;
        if(clock.elapsed()>95000 && abortPending){abortPending();abortPending={};}
        Pump();
    }
    Check(!stop,"timed out waiting for native result");
    return task.get();
}
// Last Improvement reads the preceding accepted state, so the complete
// ordered publication stream is part of its result. Other searches may
// legally coalesce ordinary latest-best UI notifications.
void CompareCausalTrace(const Trace &at, const Trace &bt) {
    if (at.size() != bt.size()) {
        auto print = [](const Trace &v) {
            for (const auto &event : v) std::cerr << ' ' << *event.winningIterationIndex << '@' << event.bestScore;
        };
        std::cerr << "local:"; print(at); std::cerr << " remote:"; print(bt); std::cerr << '\n';
        throw std::runtime_error("ordered sequence of published winners differs in length");
    }
    for (std::size_t i = 0; i < at.size(); ++i) {
        try { CheckWinner(at[i], bt[i]); }
        catch (const std::exception &error) {
            throw std::runtime_error("published winner #" + std::to_string(i) + ": " + error.what());
        }
    }
}
void Compare(const SearchResult &a, const SearchResult &b, const Trace &at, const Trace &bt,
             std::uint64_t budget, bool needsCausalTrace) {
    Check(a.iterations == budget && b.iterations == budget, "iteration budget differs");
    if (needsCausalTrace) CompareCausalTrace(at, bt);
    CheckWinner(a, b);
    Check(!a.bestInputs.empty() && std::isfinite(a.bestScore),"fixture produced no usable inputs or score");
}
void LocalPool(ComputeModules &modules, const SearchRequest &req, std::uint64_t budget,
               const SearchResult &oracle, const Trace &oracleTrace, const QString &feature, Backend second) {
    // Two explicit device entries, each with a single native lane. The activity
    // oracle is the pool's per-device completion callback, not the configured
    // device count, aggregate iterations, or an installed-module label.
    // (second: OptimizedCpu, or the GPU of local-mixed-cuda / local-mixed-hip)
    const std::array<Backend, 2> routes{Backend::OptimizedCpu, second};
    if (second == Backend::Cuda)
        Check(modules.Has(Backend::Cuda) && modules.Status(Backend::Cuda).ready,
              "local-mixed-cuda requires a ready native CUDA backend");
    if (second == Backend::Hip)
        Check(modules.Has(Backend::Hip) && modules.Status(Backend::Hip).ready,
              "local-mixed-hip requires a ready native HIP backend");
    const std::vector<SearchDevice> devices{{routes[0], 1u, false, {}}, {routes[1], 1u, false, {}}};
    std::array<std::uint64_t, 2> peaks{};
    bool badWidth = false;
    std::mutex counters;
    Trace poolTrace;
    const auto pooled = Search([&](const SearchRunControl *base) {
        auto control = *base;
        if(feature.endsWith("-clock")) DelayFirstMutation(control);
        control.deviceIterationsChanged = [&](const std::vector<std::uint64_t> &counts) {
            const std::lock_guard<std::mutex> hold(counters);
            if (counts.size() != peaks.size()) { badWidth = true; return; }
            for (std::size_t i = 0; i < peaks.size(); ++i) peaks[i] = std::max(peaks[i], counts[i]);
        };
        return modules.RunSearch(req, devices, &control);
    }, budget, poolTrace);
    Check(!badWidth, "local pool reported a device count different from its two configured slots");
    for (std::size_t i = 0; i < routes.size(); ++i) {
        std::cout << "local slot " << i << " (" << PhysicsBackendId(routes[i]) << "): "
                  << peaks[i] << " observed completed attempts" << std::endl;
    }
    Check(peaks[0] > 0 && peaks[1] > 0, "missing positive completion evidence for one or both local routes");
    Compare(oracle, pooled, oracleTrace, poolTrace, budget, EveryBestShown(req));
    std::cout << "PASS exact local pool " << feature.toStdString()
              << (second == Backend::Cuda ? " CPU + CUDA" : second == Backend::Hip ? " CPU + HIP" : " CPU + CPU")
              << ", " << budget << " attempts"
              << (IsLast(feature) ? ", ordered causal winners" : "")
              << ", final score/metrics, pose/time and winning inputs match.\n";
}
void GateOldApplication(RemoteHub &hub, const QUrl &endpoint) {
    // The existing application-version gate is independent of family/codec negotiation.
    QWebSocket old;
    QString rejection;
    bool sawJob = false;
    const auto previous = QStringLiteral("0.4.7");
    Check(QCoreApplication::applicationVersion() != previous, "use an older application-version control");
    QObject::connect(&old, &QWebSocket::connected, &old, [&] {
        const QJsonObject hello{{"type", "hello"}, {"version", previous}, {"machine", "previous-release"},
                                {"gpus", QJsonArray{}}, {"cpu", QJsonObject{{"threads", 1}}}};
        old.sendTextMessage(QString::fromUtf8(QJsonDocument(hello).toJson(QJsonDocument::Compact)));
    });
    QObject::connect(&old, &QWebSocket::textMessageReceived, &old, [&](const QString &wire) {
        const auto obj = QJsonDocument::fromJson(wire.toUtf8()).object();
        if (obj.value("type") == "error") rejection = obj.value("message").toString();
        if (obj.value("type") == "job") sawJob = true;
    });
    old.open(endpoint);
    Until([&] { return !rejection.isEmpty(); }, 5000, "earlier release got no version diagnostic");
    Check(rejection.contains(previous) && rejection.contains(QCoreApplication::applicationVersion()) &&
          hub.workers().empty() && !sawJob, "earlier release was admitted or did not receive a version explanation");
    old.close();
    Until([&] { return old.state() == QAbstractSocket::UnconnectedState; }, 5000, "older socket did not close");
}
struct LimitedPeer {
    QWebSocket socket;
    bool sawJob = false;
    bool pong = false;

    void open(const QUrl &endpoint, bool preWindow = false) {
        QObject::connect(&socket, &QWebSocket::connected, &socket, [this,preWindow] {
            // Legitimate preceding preview: same app version,
            // without the new room-protocol/ABI/family advertisement.
            QJsonObject hello{{"type", "hello"}, {"version", QCoreApplication::applicationVersion()},
                                    {"machine", "legacy-control"}, {"gpus", QJsonArray{}},
                                    {"cpu", QJsonObject{{"threads", 1}}}};
            if (preWindow) {
                auto caps=SearchCapabilities(); QJsonArray filtered;
                for(const auto &feature:caps["features"].toArray())
                    if(!feature.toString().startsWith("attemptWindow")) filtered.append(feature);
                caps["features"]=filtered;hello["searchCapabilities"]=caps;hello[kExtendedSearchFeature]=true;
            }
            socket.sendTextMessage(QString::fromUtf8(QJsonDocument(hello).toJson(QJsonDocument::Compact)));
        });
        QObject::connect(&socket, &QWebSocket::textMessageReceived, &socket, [this](const QString &wire) {
            const auto type = QJsonDocument::fromJson(wire.toUtf8()).object().value("type").toString();
            if (type == "job" || type == "ordered-reserve" || type == "ordered-command" || type == "stop") {
                sawJob = true;
                socket.close(); // unsupported job delivered: fail promptly; never run it
            }
        });
        QObject::connect(&socket, &QWebSocket::pong, &socket, [this](quint64, const QByteArray &payload) {
            if (payload == "post-search") pong = true;
        });
        socket.open(endpoint);
    }
    void barrier() {
        pong = false;
        socket.ping("post-search");
        Until([&] { return pong || sawJob; }, 5000, "limited peer did not stay connected through the search");
        Check(!sawJob, "limited peer received a job during capable peer execution");
    }
};

QString IdByName(const RemoteHub &hub, const QString &name) {
    for (const auto &id : hub.workers())
        if (hub.workerHello(id).value("machine").toString() == name) return id;
    return {};
}

QString ConfirmRefusal(RemoteHub &hub, LimitedPeer &peer, const QString &id, const SearchRequest &req) {
    Trace ignored;
    std::string reason;
    try {
        (void)Search([&](auto *c) { return hub.runOnWorker(id, req, c); }, 1, ignored, [&] { peer.socket.close(); });
    } catch (const std::exception &error) { reason = error.what(); }
    Check(!peer.sawJob, "sent a feature job to an older worker lacking the capability");
    const auto text = QString::fromStdString(reason).toLower();
    Check(!text.contains("tminterface") && text.contains("worker") &&
          (text.contains("build") || text.contains("version") || text.contains("support") ||
           text.contains("capab") || text.contains("updated search-families protocol")),
          "older worker was not explicitly refused for compatibility");
    std::cout << "older same-version worker refused before dispatch: " << reason << std::endl;
    return text;
}

void Gate(RemoteHub &hub, const QUrl &endpoint, const SearchRequest &req) {
    LimitedPeer peer;
    peer.open(endpoint,req.condition && req.condition->WindowsUseAttemptContext());
    Until([&] { return !IdByName(hub, "legacy-control").isEmpty(); }, 5000, "legacy transport never registered");
    (void)ConfirmRefusal(hub, peer, IdByName(hub, "legacy-control"), req);
}

void MixedGate(ComputeModules &modules, const QString &packs, const QString &feature, const SearchRequest &req,
               std::uint64_t budget, const SearchResult &oracle, const Trace &oracleTrace, bool hybrid=false, bool claimed=false) {
    const std::map<QString, QString> familyNames{{"last", "lastimprovementcar"},
        {"last-tree", "lastimprovementcar"}, {"last-adaptive", "lastimprovementcar"},
        {"trigger", "cartriggerdistance"}, {"stunts", "stuntsexpressions"},
        {"history-custom", "temporaltickpredicatesv1"}, {"history-condition", "temporaltickpredicatesv1"}};
    RemoteHub hub;
    const auto port = hub.listen();
    Check(port != 0, "cannot open mixed-version native room");
    const QUrl endpoint(QStringLiteral("ws://127.0.0.1:%1").arg(port));
    const std::array<QString, 2> routes{QStringLiteral("cpu"), QStringLiteral("cpu")};
    Children capable;
    LimitedPeer limited;
    capable.start(endpoint, packs, routes, 1);
    limited.open(endpoint,req.condition && req.condition->WindowsUseAttemptContext());
    Until([&] { return hub.workers().size() == 2; }, 20000, "capable and limited peers did not join the same room");
    const auto oldId = IdByName(hub, "legacy-control");
    const auto newId = IdByName(hub, capable.names[0]);
    Check(!oldId.isEmpty() && !newId.isEmpty() && oldId != newId, "mixed room peer identities are not distinct");
    const auto refusal = ConfirmRefusal(hub, limited, oldId, req);
    const auto expectedFamily=feature.startsWith("window-") ?
        (AttemptWindowNeedsClock(req)?QStringLiteral("attemptwindowclockv1"):QStringLiteral("attemptwindowordinalv1"))
        : familyNames.at(feature);
    Check(refusal.contains(expectedFamily), "refusal did not identify this fixture's required family");

    std::vector<SearchDevice> devices{{Backend::MultiThreadedCpu, 1u, false, newId.toStdString()}};
    if (hybrid) devices.push_back({Backend::OptimizedCpu,1u,false,{}});
    modules.SetRemoteRunner([&hub](const SearchRequest &share, const SearchRunControl *c) {
        return hub.runOnWorker(QString::fromStdString(share.remoteDevice), share, c);
    });
    Trace remoteTrace;
    std::vector<std::uint64_t> counts;
    std::uint64_t nextClaim=1; unsigned claimCalls=0;
    const auto result = Search([&](const SearchRunControl *c) {
        auto actual=*c;actual.deviceIterationsChanged=[&](auto values){counts=values;};
        if(qEnvironmentVariableIsSet("FTQA_WINDOW_INDEXED_MT")){
            actual.iterationIndexOffset=1u;actual.iterationIndexStride=2u;
        }
        if (claimed) actual.claimIterations=[&](std::uint32_t count) {
            const auto first=nextClaim; nextClaim+=count+17u; ++claimCalls; return first;
        };
        if(hybrid && AttemptWindowNeedsClock(req)) DelayFirstMutation(actual);
        if(!hybrid && feature.startsWith("window-")) return hub.runOnWorker(newId,req,&actual);
        return modules.RunSearch(req,devices,&actual);
    }, budget, remoteTrace,
                               [&] { (void)capable.close(); });
    modules.SetRemoteRunner({});
    capable.evidence(routes, 1);
    if(claimed) Check(claimCalls && result.winningIterationIndex==1u,
                      "dynamic native lender did not use a real host grant");
    if(hybrid) Check(counts.size()==2 && counts[0]>0 && counts[1]>0 &&
        counts[0]+counts[1]==budget, "mixed local/remote CPU pool did not account for both native shares");
    Compare(oracle, result, oracleTrace, remoteTrace, budget, EveryBestShown(req));
    limited.barrier();
    Check(IdByName(hub, "legacy-control") == oldId && IdByName(hub, capable.names[0]) == newId,
          "peer membership changed during mixed-version comparison");
    capable.finish();
    std::cout << "PASS mixed-version " << feature.toStdString()
              << ": required family refused on old peer, zero old jobs, capable worker exactly matched local.\n";
}
void BrokerParity(const QString &packs, const SearchRequest &req, std::uint64_t budget, const SearchResult &oracle,
                  const Trace &oracleTrace, std::size_t nativeCount) {
    room_parity::LoopbackBroker broker;
    RemoteHub hub;
    Children children;
    LimitedPeer limited;
    const std::array<QString, 2> routes{QStringLiteral("cpu"), QStringLiteral("cpu")};
    const auto lender = broker.address("/lender");
    hub.openGroup(broker.address("/host"));
    children.start(lender, packs, routes, nativeCount, true);
    if (nativeCount == 1) limited.open(lender);
    Until([&] { return broker.failed() || (broker.ready() && hub.groupOpen()); }, 20000,
          "local broker did not receive all genuine hellos");
    broker.checkTransport();

    Trace brokerTrace;
    const auto result = Search([&](auto *c) { return hub.runOnGroup(req, c); }, budget, brokerTrace, [&] {
        hub.closeRoom();
        (void)children.close();
    });
    Until([&] { return broker.failed() || broker.complete(); }, 6000, "broker did not observe group stop and finals");
    broker.verify(nativeCount);
    children.evidence(routes, nativeCount);
    Compare(oracle, result, oracleTrace, brokerTrace, budget, EveryBestShown(req));
    if (nativeCount == 1) limited.barrier();
    children.finish();
    std::cout << "PASS loopback mock broker: " << nativeCount << " real workers, " << (2 - nativeCount)
              << " excluded old peers, ordered Last Improvement matches local with exact inputs and state.\n";
}
// The CI launcher owns the real local workerd Group/Shard and memberships.
// This executable neither creates rooms nor contacts a deployed relay.
void RealBrokerParity(const QString &packs, const SearchRequest &req, std::uint64_t budget, const SearchResult &oracle,
                      const Trace &oracleTrace, std::size_t nativeCount) {
    const auto host = PrivateLoopback(kClientEnv);
    const std::array<QUrl, 2> lenders{PrivateLoopback(kLenderOneEnv), PrivateLoopback(kLenderTwoEnv)};
    Check(lenders[0].port() == host.port() && lenders[1].port() == host.port() &&
          host != lenders[0] && host != lenders[1] && lenders[0] != lenders[1],
          "expected distinct memberships on one explicit loopback port");
    qunsetenv(kClientEnv); qunsetenv(kLenderOneEnv); qunsetenv(kLenderTwoEnv);
    QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    RemoteHub hub;
    Children children;
    LimitedPeer limited;
    const std::array<QString, 2> routes{QStringLiteral("cpu"), QStringLiteral("cpu")};
    hub.openGroup(host);
    children.start(QUrl{}, packs, routes, nativeCount, true, &lenders);
    if (nativeCount == 1) limited.open(lenders[1],req.condition && req.condition->WindowsUseAttemptContext());
    const auto allMarked = [&](const QString &suffix) {
        for (std::size_t i = 0; i < nativeCount; ++i)
            if (!QFileInfo::exists(children.files[i] + suffix)) return false;
        return true;
    };
    Until([&] { return hub.groupOpen() && allMarked(".joined") &&
                       (nativeCount == 2 || limited.socket.state() == QAbstractSocket::ConnectedState); },
          20000, "real loopback group did not connect its host and both lenders");
    if (nativeCount == 1) limited.barrier(); // its same-version hello precedes the round trip, too
    Trace runTrace;
    const auto result = Search([&](auto *c) { return hub.runOnGroup(req, c); }, budget, runTrace, [&] {
        hub.closeRoom();
        (void)children.close();
    });
    Compare(oracle, result, oracleTrace, runTrace, budget, EveryBestShown(req));
    children.evidence(routes, nativeCount);
    Until([&] { return allMarked(".reserved") && allMarked(".stopped"); }, 6000,
          "real native lender did not observe group reservation and scoped stop");
    if (nativeCount == 1) limited.barrier(); // detect any late job on the ineligible, still-connected lender
    children.finish();
    std::cout << "PASS real local broker host + " << nativeCount << " native CPU lender(s) + " << (2 - nativeCount)
              << " excluded peer(s); exact final state, scoring and winning inputs.\n";
}
int Host(const QStringList& args) {
    Check(args.size()==5,"PACKS REPLAY FEATURE oracle|gate|mixed-gate|cpu|cuda|hip|mixed-cuda|mixed-hip|local-cpu|local-mixed-cuda|local-mixed-hip|broker-mixed|broker-two|real-broker-mixed|real-broker-two");
    const auto packs=args[1],replay=args[2],feature=args[3],mode=args[4];
    auto fixture = room_parity::Fixture(feature.toStdString(), packs.toLocal8Bit().constData(),
                                        replay.toLocal8Bit().constData());
    auto &req = fixture.request;
    const bool indexed=mode=="mixed-gate-indexed";
    const auto budget = indexed ? 32u : fixture.attempts;
    req.backend = Backend::OptimizedCpu;
    req.parallelSampleCount = 1u;
    req.calibrateCudaParallelSampleCount = false;
    auto& modules=ComputeModules::Instance();
    if(mode=="gate"){
        RemoteHub hub;
        const auto port=hub.listen();
        Check(port!=0,"cannot open loopback endpoint");
        const QUrl endpoint(QStringLiteral("ws://127.0.0.1:%1").arg(port));
        GateOldApplication(hub, endpoint);
        Gate(hub, endpoint, req);
        return 0;
    }
    if(feature.endsWith("-none")) {
        Check(mode=="cpu","no-score control requires two real CPU workers");
        const auto exhausted=[&](auto runner) {
            Trace empty;
            try { (void)Search(runner,budget,empty); }
            catch(const NoEligibleEvaluation& error) {
                Check(error.attemptWindow && error.attemptWindow->iterations==budget && empty.empty(),
                      "all-rejected run lost its work or fabricated a winner");
                return;
            }
            throw std::runtime_error("impossible ordinal window fabricated a winner");
        };
        exhausted([&](auto *c){return forevertas::RunSearch(req,c);});
        RemoteHub hub;
        const auto port=hub.listen();Check(port,"could not open no-score room");
        Children children; const std::array<QString,2> routes{QStringLiteral("cpu"),QStringLiteral("cpu")};
        children.start(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(port)),packs,routes);
        Until([&]{return hub.workers().size()==2;},20000,"empty-run workers did not join");
        std::vector<SearchDevice> devices;
        for(const auto &name:children.names) {
            auto id=IdByName(hub,name);Check(!id.isEmpty(),"missing no-score worker");
            devices.push_back({Backend::MultiThreadedCpu,1u,false,id.toStdString()});
        }
        modules.SetRemoteRunner([&](const SearchRequest& work,const SearchRunControl *c) {
            return hub.runOnWorker(QString::fromStdString(work.remoteDevice),work,c);
        });
        exhausted([&](auto *c){return modules.RunSearch(req,devices,c);});
        modules.SetRemoteRunner({});children.evidence(routes);children.finish();
        std::cout<<"PASS impossible window: no winner on native CPU or room, all four attempts accounted.\n";
        return 0;
    }
    Trace oracleTrace;
    const auto local=Search([&](const SearchRunControl* c){
        if(indexed) {
            Check(feature=="window-basic-once","strided CPU reducer witness is the A12 Basic/Once fixture");
            auto share=*c;share.iterationIndexOffset=1u;share.iterationIndexStride=2u;
            return forevertas::RunSearch(req,&share);
        }
        if (!feature.endsWith("-clock")) return forevertas::RunSearch(req,c);
        auto slowed=*c;
        DelayFirstMutation(slowed);
        return forevertas::RunSearch(req,&slowed);
    },budget,oracleTrace);
    Check(local.iterations==budget,"local fixture failed its budget");
    if(feature.startsWith("window-")) {
        const auto expected = feature.endsWith("-always") ? 2u : 1u;
        Check(local.winnerSource==SearchWinnerSource::Mutation && local.winningIterationIndex==expected &&
              local.bestState.timeMs==800u && local.bestEvaluationTimeMs==800.0 && !local.bestInputs.empty(),
              "wrong A12 attempt-local window winner, inputs, or scoring time");
    }
    if(IsLast(feature)) Check(local.mutationImprovementCount>=2,"local Last Improvement never advanced twice");
    if(feature=="trigger") Check(local.bestEvaluationTimeMs==6370 && local.bestScore<0 &&
          local.bestScore > -0.84 && !local.metricValues.empty() && local.winningIterationIndex == 4u &&
          local.mutationImprovementCount == 2u, "A12 did not stage the two audited wheel-aware improvements");
    if(feature=="stunts") Check(local.bestState.stuntsScore && *local.bestState.stuntsScore>2 &&
          local.bestScore==3.0*(*local.bestState.stuntsScore),"fixture did not score a live stunt");
    if(feature.startsWith("history-")) Check(local.winnerSource==SearchWinnerSource::Mutation &&
          local.bestEvaluationTimeMs>=610, "no attempt won with its latest ticks read");
    std::cout<<std::setprecision(17)<<feature.toStdString()<<": local attempts "<<local.iterations<<" best "<<local.bestScore
             <<" at "<<local.bestEvaluationTimeMs<<" ms, "<<local.bestInputs.size()<<" inputs, published IDs";
    for(const auto &e:oracleTrace) std::cout<<' '<<*e.winningIterationIndex;
    std::cout<<std::endl;
    if(mode=="oracle") return 0;
    if (mode == "real-broker-mixed" || mode == "real-broker-two") {
        Check(IsLast(feature) || feature.startsWith("window-"), "real broker mode requires a reserved-wire fixture");
        RealBrokerParity(packs, req, budget, local, oracleTrace, mode == "real-broker-two" ? 2u : 1u);
        return 0;
    }
    if (mode == "broker-mixed" || mode == "broker-two") {
        Check(IsLast(feature), "ordered broker fixture requires the Last Improvement search");
        BrokerParity(packs, req, budget, local, oracleTrace, mode == "broker-two" ? 2u : 1u);
        return 0;
    }
    if (mode == "mixed-gate" || mode == "mixed-gate-wide" || mode == "mixed-gate-claims" || indexed || mode == "local-remote") {
        if(indexed){qputenv("FTQA_WINDOW_INDEXED_MT","1");qputenv("FTQA_WINDOW_WIDE_CPU","1");req.parallelSampleCount=2u;}
        if (mode == "mixed-gate-wide") {
            Check(feature.endsWith("-clock"), "wide CPU clock fixture required");
            qputenv("FTQA_WINDOW_WIDE_CPU", "1");
            req.parallelSampleCount = 2u;
        }
        MixedGate(modules, packs, feature, req, budget, local, oracleTrace,mode=="local-remote",mode=="mixed-gate-claims");
        return 0;
    }
    if (mode == "local-cpu" || mode == "local-mixed-cuda" || mode == "local-mixed-hip") {
        LocalPool(modules, req, budget, local, oracleTrace, feature,
                  mode == "local-mixed-cuda" ? Backend::Cuda
                  : mode == "local-mixed-hip" ? Backend::Hip : Backend::OptimizedCpu);
        return 0;
    }
    RemoteHub hub;
    const bool mixed=mode.startsWith("mixed-");
    std::array<QString,2> routes{mixed ? QStringLiteral("cpu") : mode, mixed ? mode.mid(6) : mode};
    const bool cudaFirst = qEnvironmentVariableIntValue("FTQA_CUDA_FIRST") == 1;
    if (cudaFirst) {
        Check(mode == "mixed-cuda" && feature.endsWith("-clock"),
              "CUDA-first requires a two-worker mixed CUDA clock fixture");
        std::swap(routes[0],routes[1]);
    }
    for(const auto& r:routes)(void)BackendFor(r);
    const auto port=hub.listen();Check(port!=0,"cannot open native loopback room");
    QUrl endpoint(QStringLiteral("ws://127.0.0.1:%1").arg(port));
    Children children;
    children.start(endpoint,packs,routes);
    Until([&]{return hub.workers().size()==2;},20000,"two real workers did not join");
    std::map<QString,QString> ids;
    for(const auto& id:hub.workers())ids.emplace(hub.workerHello(id).value("machine").toString(),id);
    std::vector<SearchDevice> devices;
    for(size_t i=0;i<routes.size();++i){
        auto it=ids.find(children.names[i]);Check(it!=ids.end(),"native worker hello lacks expected identity");
        devices.push_back({BackendFor(routes[i]),1u,false,it->second.toStdString()});
    }
    modules.SetRemoteRunner([&hub](const SearchRequest& share,const SearchRunControl* c){
        return hub.runOnWorker(QString::fromStdString(share.remoteDevice),share,c);
    });
    Trace remoteTrace;
    const auto remote=Search([&](auto* c){return modules.RunSearch(req,devices,c);},budget,remoteTrace,[&]{
        (void)children.close();
    });
    modules.SetRemoteRunner({});
    children.evidence(routes);
    Compare(local, remote, oracleTrace, remoteTrace, budget, EveryBestShown(req));
    if (cudaFirst) {
        Check(remote.winningIterationIndex.has_value(),"mixed CUDA room returned no winning ordinal");
        const auto id=*remote.winningIterationIndex;
        bool produced=false;
        QFile file(children.files[0]); Check(file.open(QIODevice::ReadOnly),"no CUDA-first native evidence");
        while(!file.atEnd()) {
            const auto j=QJsonDocument::fromJson(file.readLine()).object();
            produced=produced || (j.value("backend").toString()=="cuda" &&
                    children.nativeChild(0,j.value("pid").toInteger()) &&
                    j.value("winningId").toString()==QString::number(id) &&
                    j.value("clockOrdinal").toString()==QString::number(id+1u) &&
                    j.value("clockBatch").toBool() && j.value("nativeClockRows").toInteger()==1);
        }
        Check(produced,"the winning attempt did not originate on the CUDA worker with its own native batch clock");
        std::cout<<"CUDA worker produced the winner ID "<<id<<" and its original one-row batch-clock receipt.\n";
    }
    children.finish();
    std::cout << "PASS exact " << feature.toStdString() << ": " << budget << " attempts, ";
    if (IsLast(feature)) std::cout << oracleTrace.size() << " ordered causal winners, ";
    std::cout << "winning score/metrics, pose/time and actual winning inputs match.\n";
    return 0;
}
} // namespace
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    app.setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));
    app.setOrganizationName(QStringLiteral("ForeverTASTests"));
    app.setApplicationName(QStringLiteral("NativeRoomParity"));
    QStandardPaths::setTestModeEnabled(true);
    const auto releaseWarmSearchCaches = qScopeGuard([] { ComputeModules::ReleaseSearchCachesAtExit(); });
    try {const auto a=app.arguments();return (a.value(1)=="--worker" || a.value(1)=="--group-worker") ? Worker(a):Host(a);}
    catch(const std::exception& e){std::cerr<<"room parity: "<<e.what()<<'\n';return 1;}
}
