#include "aiservice.h"
#include "automaticresearchpolicy.h"
#include "capabilitystore.h"
#include "../secure-ipc/securecredentialstore.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QSaveFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrl>
#include <QUuid>
#include <QtConcurrentRun>

namespace {
constexpr qint64 kProgramCheckTtlMs = 12 * 60 * 60 * 1000;
constexpr int kModelConnectionTestTimeoutMs = 120000;
constexpr int kResearchObservationVersion = 8;
constexpr qsizetype kRecentFailures = 80;
constexpr qint64 kFailureLogBytes = 1024 * 1024;
QString researchScopeFingerprint(const QJsonObject &scope) {
    const QJsonObject relevant{{"roots", scope.value("roots").toArray()}, {"exclusions", scope.value("exclusions").toArray()}};
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(relevant).toJson(QJsonDocument::Compact),
                                                       QCryptographicHash::Sha256).toHex());
}
QString failureLogBackup(const QString &path) { return path + ".1"; }
QJsonArray readFailureLog(const QString &path) {
    QJsonArray recent;
    for (const auto &name : {failureLogBackup(path), path}) {
        QFile file(name);
        if (ScopedScanner::isLinkedPath(name) || !file.open(QIODevice::ReadOnly) || file.size() > kFailureLogBytes) continue;
        while (!file.atEnd()) {
            const auto line = file.readLine();
            if (line.size() > 8192) continue;
            const auto entry = QJsonDocument::fromJson(line).object();
            if (entry.value("code").toString().isEmpty() || entry.value("finishedAt").toString().isEmpty()) continue;
            recent.append(entry);
            if (recent.size() > kRecentFailures) recent.removeFirst();
        }
    }
    return recent;
}
bool appendFailureLog(const QString &path, const QJsonObject &entry) {
    const auto backup = failureLogBackup(path);
    if (ScopedScanner::isLinkedPath(path) || ScopedScanner::isLinkedPath(backup)
        || !QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    const auto bytes = QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
    if (QFileInfo(path).size() + bytes.size() > kFailureLogBytes) {
        if ((QFileInfo::exists(backup) && !QFile::remove(backup)) || !QFile::rename(path, backup)) return false;
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Append) && file.write(bytes) == bytes.size() && file.flush();
}
QJsonObject defaults() { return {{"baseUrl", "https://api.deepseek.com"}, {"model", "deepseek-flash"}, {"pythonExecutable", ""}, {"apiKey", ""},
    {"storeKey", SecureCredentialStore::platformEncryptionAvailable()}, {"shareToolOutput", false},
    {"maxSteps", 8}}; }
QJsonObject errorResult(const QString &error) { return {{"ok", false}, {"error", error}}; }
QString cleanReportText(QString text) {
    // Free-form model descriptions can mention paths; keep those private too.
    text.replace(QRegularExpression("(?:[A-Za-z]:[\\\\/]|(?<![A-Za-z0-9:])/)[^\\s\"'<>]+"), "[本地路径]");
    return text;
}
}
AiService::AiService(AgentRuntime *runtime, SoftwareDiscovery *discovery, const QString &storageRoot, QObject *parent)
    : QObject(parent), m_runtime(runtime), m_discovery(discovery), m_gateway(runtime),
      m_storageRoot(storageRoot.isEmpty() ? QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("MyFolder/AgentService/perception") : storageRoot) {
    connect(&m_io, &QFutureWatcher<QJsonObject>::finished, this, [this] {
        m_ioActive = false;
        if (m_runningGeneration != m_generation) { if (!m_owner.isEmpty()) restore(); return; }
        QJsonObject result; try { result = m_io.result(); } catch (...) { result = errorResult(tr("AI 本地状态操作异常")); }
        if (m_operation == "AUTO_ANALYSIS") {
            const auto saved = m_autoSaving;
            m_autoSaving = {};
            if (result.value("ok").toBool()) {
                m_catalog = result;
                m_healthAttempts.remove(saved.context.value("softwareId").toString());
                // A metadata-only report replaces previous local claims rather
                // than carrying them into a changed software environment.
                if (saved.epoch == m_environmentEpoch && m_invalidated.remove(saved.context.value("softwareId").toString()))
                    persistInvalidations();
                ++m_viewRevision; rebuildWatches();
                recordAutomatic(saved.context, true, "OK", tr("能力描述已保存"));
            } else {
                recordAutomatic(saved.context, false, "CAPABILITY_SAVE_FAILED", result.value("error").toString(tr("保存能力描述失败")));
            }
            QTimer::singleShot(0, this, &AiService::saveNextAutomatic);
            return;
        }
        if (m_operation == "AUTO_CHECK") {
            const auto context = m_autoSaving.context;
            const auto id = context.value("softwareId").toString();
            m_autoSaving = {};
            if (result.value("ok").toBool()) {
                m_healthAttempts.remove(id);
                m_catalog = result;
                ++m_viewRevision;
            } else {
                recordAutomatic(context, false, "CAPABILITY_SAVE_FAILED", result.value("error").toString(tr("保存可用性检测结果失败")));
            }
            announce();
            QTimer::singleShot(0, this, &AiService::saveNextAutomatic);
            return;
        }
        if (!result.value("ok").toBool()) {
            m_error = result.value("error").toString(tr("AI 本地状态操作失败"));
            if (m_operation == "ANALYSIS" || m_operation == "PROBE") finishJob(false, "CAPABILITY_SAVE_FAILED", m_error);
            else { m_state = "FAILED"; announce(); }
            return;
        }
        m_error.clear();
        if (m_operation == "LOAD") {
            m_configuration = result.value("configuration").toObject(); m_catalog = result.value("catalog").toObject();
            m_failureEntries = result.value("failureEntries").toArray();
            for (const auto &id : result.value("invalidations").toArray()) m_invalidated.insert(id.toString());
            m_ready = true; m_state = "IDLE"; rebuildWatches();
        } else if (m_operation == "CONFIGURE") {
            m_configuration = result.value("configuration").toObject(); m_state = "IDLE";
            m_autoPaused = false; m_autoAttempts.clear(); m_healthAttempts.clear(); m_missingRootLogged.clear();
        } else if (m_operation == "ANALYSIS") {
            m_catalog = result;
            m_healthAttempts.remove(m_context.value("softwareId").toString());
            if (m_context.value("kind").toString() == "EXPLORE" && m_environmentEpoch == m_jobEnvironmentEpoch) {
                m_invalidated.remove(m_context.value("softwareId").toString()); persistInvalidations();
            }
            if (m_cancel && m_cancel->load()) finishJob(false, "JOB_CANCELLED", tr("保存阶段收到取消；已提交的结果不会回滚"));
            else finishJob(true, "OK", tr("能力描述已保存，自动检测阶段将更新可用性"));
            rebuildWatches();
        } else if (m_operation == "PROBE") {
            m_catalog = result; finishJob(true, "CHECK_SAVED", tr("独立复查结果已保存；通过的仅是该探测入口，不代表完整业务验收"));
        } else if (m_operation == "EVIDENCE") {
            m_lastEvidence = result; m_state = "IDLE";
        } else if (m_operation == "HISTORY") {
            m_lastHistory = result; m_state = "IDLE";
        }
        ++m_viewRevision;
        announce();
    });
    connect(&m_worker, &AiWorkerBridge::statusChanged, this, [this](const QJsonObject &) { announce(); });
    connect(&m_worker, &AiWorkerBridge::toolRequested, this, [this](const QString &job, const QString &correlation, const QJsonObject &request) {
        if (job != m_context.value("jobId").toString() || m_context.value("kind").toString() != "EXPLORE") {
            m_worker.sendToolResult(correlation, {{"ok", false}, {"code", "EXPLORATION_NOT_ACTIVE"}, {"message", tr("当前任务不允许请求执行工具")}}); return;
        }
        m_gateway.dispatch(job, correlation, request);
    });
    connect(&m_gateway, &LocalExecutionGateway::toolResult, this, [this](const QString &job, const QString &correlation, const QJsonObject &result) {
        if (job != m_context.value("jobId").toString()) return;
        if (m_context.value("kind").toString() == "CHECK") onProbeFinished(result);
        else m_worker.sendToolResult(correlation, result);
    });
    connect(&m_gateway, &LocalExecutionGateway::statusChanged, this, [this](const QJsonObject &) { announce(); });
    connect(&m_worker, &AiWorkerBridge::cancellationRequested, &m_gateway, &LocalExecutionGateway::cancel);
    connect(&m_worker, &AiWorkerBridge::jobFinished, this, &AiService::onWorkerFinished);
    connect(m_discovery, &SoftwareDiscovery::statusChanged, this, [this](const QJsonObject &status) {
        if (status.value("revision").toInteger() != m_sourceRevision || status.value("state").toString() == "LOADING") rebuildSoftwareIndex();
        announce();
    });
    auto invalidate = [this](const QString &path) {
        const auto affected = m_watchOwners.value(path);
        m_invalidated.unite(affected); ++m_environmentEpoch;
        for (const auto &id : affected) m_healthAttempts.remove(id);
        for (const auto &id : affected) {
            bool running = id == m_context.value("softwareId").toString()
                || id == m_autoSaving.context.value("softwareId").toString();
            for (const auto &lane : m_autoLanes)
                running = running || (lane && id == lane->context.value("softwareId").toString());
            for (const auto &save : m_autoSaves)
                running = running || id == save.context.value("softwareId").toString();
            if (!running) m_autoAttempts.remove(id);
        }
        persistInvalidations(); ++m_viewRevision; announce();
    };
    connect(&m_changes, &QFileSystemWatcher::fileChanged, this, invalidate);
    connect(&m_changes, &QFileSystemWatcher::directoryChanged, this, invalidate);
    m_freshness.setInterval(30000);
    connect(&m_freshness, &QTimer::timeout, this, [this] { if (m_ready) { ++m_viewRevision; announce(); } });
    m_freshness.start();
    for (auto &owned : m_autoLanes) {
        owned = std::make_unique<AutoLane>(runtime);
        auto *lane = owned.get();
        const auto scopeChanged = [this, lane] {
            return lane->context.value("kind").toString() == "EXPLORE"
                && lane->context.value("researchScopeFingerprint").toString() != researchScopeFingerprint(
                    m_discovery->status().value("metadata").toObject().value("configuration").toObject());
        };
        const QJsonObject obsoleteScopeResult{{"ok", false}, {"code", "RESEARCH_SCOPE_CHANGED"},
            {"message", tr("本机扫描范围已变更，下轮按最新设置重新探索")}};
        connect(&lane->worker, &AiWorkerBridge::progress, this,
                [this, lane](const QString &job, const QJsonObject &update) {
            if (lane->context.value("jobId").toString() != job) return;
            const auto stage = update.value("stage").toString();
            const auto code = update.value("code").toString();
            if (stage == "WEB_RESEARCH_UNAVAILABLE" && code.startsWith("WEB_SEARCH_")) {
                logAutomaticFailure(lane->context, code, update.value("message").toString());
            } else if (stage == "RESEARCH_PARTIAL_REPORT") {
                static const QRegularExpression safeCode(R"(\A[A-Z0-9_]{1,96}\z)");
                const auto reason = safeCode.match(code).hasMatch() ? code : QStringLiteral("UNKNOWN");
                const auto message = tr("模型未完成完整报告，改用已有证据生成简报（%1）。").arg(reason);
                // A recovery event is diagnostic only. The following result still follows the normal save path.
                logAutomaticFailure(lane->context, "RESEARCH_PARTIAL_REPORT", message, tr("降级保留报告"));
            } else return;
            announce();
        });
        connect(&lane->worker, &AiWorkerBridge::toolRequested, this,
                [lane, scopeChanged, obsoleteScopeResult](const QString &job, const QString &correlation, const QJsonObject &request) {
            const auto kind = lane->context.value("kind").toString();
            if (lane->context.value("jobId").toString() != job || (kind != "EXPLORE" && kind != "CHECK_AVAILABILITY")) return;
            if (scopeChanged()) {
                lane->worker.sendToolResult(correlation, obsoleteScopeResult);
                return;
            }
            lane->gateway.dispatch(job, correlation, request);
        });
        connect(&lane->worker, &AiWorkerBridge::cancellationRequested, &lane->gateway, &LocalExecutionGateway::cancel);
        connect(&lane->gateway, &LocalExecutionGateway::toolResult, this,
                [lane, scopeChanged, obsoleteScopeResult](const QString &job, const QString &correlation, const QJsonObject &result) {
            // An asynchronous scan can outlive the authorization it started with.
            if (lane->context.value("jobId").toString() == job)
                lane->worker.sendToolResult(correlation, scopeChanged() ? obsoleteScopeResult : result);
        });
        connect(&lane->worker, &AiWorkerBridge::jobFinished, this,
                [this, lane, scopeChanged](const QString &job, bool ok, const QJsonObject &result, const QString &code, const QString &message) {
            if (lane->context.value("jobId").toString() != job) return;
            const auto context = lane->context;
            const auto kind = context.value("kind").toString();
            auto proofs = (kind == "EXPLORE" || kind == "CHECK_AVAILABILITY") && !scopeChanged()
                ? AiWorkerBridge::redactData(lane->gateway.evidence(job), m_configuration.value("apiKey").toString())
                : QJsonObject{};
            lane->context = {};
            lane->gateway.end();
            if (kind == "CHECK_AVAILABILITY") {
                if (!ok && code == "MODEL_TOOL_REQUEST_INVALID")
                    proofs.insert("worker-protocol", QJsonObject{{"tool", "worker_protocol"}, {"code", code}});
                if (!ok) recordAutomatic(context, false, code, message);
                if (ok || !proofs.isEmpty()) {
                    m_autoSaves.enqueue({context, ok ? result : QJsonObject{}, proofs, lane->epoch});
                    saveNextAutomatic();
                }
                return;
            }
            if (!ok) { recordAutomatic(context, false, code, message); return; }
            m_autoSaves.enqueue({context, result, proofs, lane->epoch});
            saveNextAutomatic();
        });
    }
    m_automatic.setInterval(3000);
    connect(&m_automatic, &QTimer::timeout, this, &AiService::advanceAutomatic);
    m_automatic.start();
}
AiService::~AiService() {
    disconnect(&m_worker, nullptr, this, nullptr); disconnect(&m_gateway, nullptr, this, nullptr); disconnect(&m_io, nullptr, this, nullptr);
    if (m_cancel) m_cancel->store(true); m_worker.stop(); m_gateway.end(); m_io.waitForFinished();
    for (auto &lane : m_autoLanes) {
        disconnect(&lane->worker, nullptr, this, nullptr);
        disconnect(&lane->gateway, nullptr, this, nullptr);
        lane->context = {}; lane->worker.stop(); lane->gateway.end();
    }
}
QString AiService::ownedPath(const QString &name) const { return QDir(m_storageRoot).filePath(m_owner + "/" + name); }
void AiService::announce() { emit statusChanged(status()); }
void AiService::configureIdentity(const QString &server, const QString &deviceId) {
    if (deviceId.isEmpty()) { clearIdentity(); return; }
    const auto key = QJsonDocument(QJsonArray{server.trimmed(), deviceId}).toJson(QJsonDocument::Compact);
    const auto owner = QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex());
    if (owner == m_owner) return;
    clearIdentity(); m_owner = owner; m_state = "LOADING"; rebuildSoftwareIndex(); if (!m_ioActive) restore(); announce();
}
void AiService::clearIdentity() {
    ++m_generation; m_ready = false; m_owner.clear(); m_context = {}; m_queue = {}; m_batch = {};
    if (m_cancel) m_cancel->store(true); m_worker.stop(); m_gateway.end();
    m_configuration = {}; m_catalog = {}; m_lastJob = {}; m_lastEvidence = {}; m_lastHistory = {}; m_error.clear(); m_state = "UNCONFIGURED";
    m_autoStatus = {}; m_autoAttempts.clear(); m_autoPaused = false;
    m_failureEntries = {}; m_failureLogError.clear(); m_missingRootLogged.clear();
    m_healthAttempts.clear();
    m_pendingConfiguration = {}; m_pendingModelTest = false;
    m_autoSaves.clear(); m_autoSaving = {};
    for (auto &lane : m_autoLanes) { lane->context = {}; lane->worker.stop(); lane->gateway.end(); }
    m_softwareIndex.clear(); m_sourceRevision = -1;
    m_invalidated.clear(); m_watchOwners.clear();
    const auto watched = m_changes.files() + m_changes.directories(); if (!watched.isEmpty()) m_changes.removePaths(watched);
    ++m_viewRevision; announce();
}
void AiService::restore() {
    m_ioActive = true; m_runningGeneration = m_generation; m_operation = "LOAD";
    const auto settingsPath = ownedPath("ai-model.bin"), catalogPath = ownedPath("capabilities.sqlite"), invalidationPath = ownedPath("environment-invalidations.json");
    const auto resetPath = ownedPath("rebuild-capabilities.once");
    const auto failurePath = ownedPath("logs/ai-failures.jsonl");
    m_io.setFuture(QtConcurrent::run([settingsPath, catalogPath, invalidationPath, resetPath, failurePath] {
        QString error; auto configuration = SecureCredentialStore(settingsPath).load(&error);
        if (!error.isEmpty()) return errorResult(QStringLiteral("读取模型设置失败，请检查当前用户及配置文件"));
        auto merged = defaults(); for (auto it = configuration.begin(); it != configuration.end(); ++it) if (merged.contains(it.key())) merged.insert(it.key(), it.value());
        QJsonObject catalog;
        if (QFileInfo::exists(resetPath)) {
            QFile request(resetPath);
            if (ScopedScanner::isLinkedPath(resetPath) || !request.open(QIODevice::ReadOnly) || request.size() > 64)
                return errorResult(QStringLiteral("无法读取能力表重建请求"));
            const auto resetId = QString::fromUtf8(request.readAll()).trimmed();
            request.close();
            catalog = CapabilityStore::resetWithBackup(catalogPath, resetId);
            if (!catalog.value("ok").toBool()) return catalog;
            if (QFileInfo::exists(invalidationPath)) {
                const auto backup = QFileInfo(invalidationPath).dir().filePath("environment-invalidations-before-" + resetId + ".json");
                if (ScopedScanner::isLinkedPath(invalidationPath) || !QFile::rename(invalidationPath, backup))
                    return errorResult(QStringLiteral("无法归档旧能力的环境状态标记"));
            }
            if (!QFile::remove(resetPath)) return errorResult(QStringLiteral("重建完成，但未能移除重建标记"));
        } else catalog = CapabilityStore::load(catalogPath);
        if (!catalog.value("ok").toBool()) return catalog;
        QJsonArray invalidations;
        if (QFileInfo::exists(invalidationPath)) {
            QFile input(invalidationPath);
            if (ScopedScanner::isLinkedPath(invalidationPath) || !input.open(QIODevice::ReadOnly) || input.size() > 128 * 1024) return errorResult(QStringLiteral("无法读取环境失效标记，未恢复旧能力结论"));
            const auto document = QJsonDocument::fromJson(input.readAll());
            if (!document.isArray() || document.array().size() > 2000) return errorResult(QStringLiteral("环境失效标记损坏，未恢复旧能力结论"));
            for (const auto &id : document.array()) {
                if (!id.isString() || id.toString().size() > 128) return errorResult(QStringLiteral("环境失效标记无效"));
                invalidations.append(id);
            }
        }
        return QJsonObject{{"ok", true}, {"configuration", merged}, {"catalog", catalog}, {"invalidations", invalidations},
            {"failureEntries", readFailureLog(failurePath)}};
    }));
}
QJsonObject AiService::publicConfiguration() const {
    auto result = defaults(); for (auto it = m_configuration.begin(); it != m_configuration.end(); ++it) if (result.contains(it.key())) result.insert(it.key(), it.value());
    const bool hasKey = !result.value("apiKey").toString().isEmpty(); result.remove("apiKey");
    result.insert("hasKey", hasKey); result.insert("encryptedStorage", SecureCredentialStore::platformEncryptionAvailable()); return result;
}
QJsonObject AiService::status() const {
    auto automatic = m_autoStatus;
    automatic.insert("active", activeAutomatic());
    return {{"state", m_state}, {"configured", !m_owner.isEmpty()}, {"ready", m_ready},
        {"controlsBusy", !m_pendingConfiguration.isEmpty() || m_pendingModelTest
            || (m_ioActive && m_operation != "AUTO_ANALYSIS" && m_operation != "AUTO_CHECK") || !m_context.isEmpty() || m_gateway.busy()
            || m_batch.value("state").toString() == "RUNNING"},
        {"busy", m_ioActive || !m_context.isEmpty() || m_gateway.busy() || automaticBusy() || m_batch.value("state").toString() == "RUNNING"}, {"lastError", m_error},
        {"modelConfiguration", publicConfiguration()}, {"worker", m_worker.status()}, {"gateway", m_gateway.status()},
        {"recordCount", m_catalog.value("records").toArray().size()}, {"analysisCount", m_catalog.value("analyses").toArray().size()},
        {"revision", qint64(m_viewRevision)}, {"catalogRevision", m_catalog.value("revision").toInteger()}, {"lastJob", m_lastJob},
        {"automatic", automatic}, {"failureLog", QJsonObject{{"entries", m_failureEntries}, {"writeError", m_failureLogError},
            {"path", m_owner.isEmpty() ? QString() : QDir::toNativeSeparators(ownedPath("logs/ai-failures.jsonl"))}}},
        {"lastEvidence", m_lastEvidence}, {"lastHistory", m_lastHistory}, {"batch", m_batch}, {"changeMonitor", QJsonObject{{"watchedPaths", m_changes.files().size() + m_changes.directories().size()},
            {"invalidatedSoftware", m_invalidated.size()}, {"watchLimit", 256}, {"coverage", "BEST_EFFORT"}}}};
}
bool AiService::hasAutomaticModel() const {
    return m_ready && !m_configuration.value("apiKey").toString().trimmed().isEmpty()
        && !m_configuration.value("baseUrl").toString().isEmpty()
        && !m_configuration.value("model").toString().isEmpty();
}
bool AiService::configureModel(const QJsonObject &configuration, QString *error) {
    auto reject = [&](const QString &message) { if (error) *error = message; return false; };
    if (status().value("controlsBusy").toBool() || !m_ready) return reject(tr("请等待当前设置或手动任务完成"));
    auto merged = m_configuration;
    const QStringList strings{"baseUrl", "model", "pythonExecutable", "apiKey"}, booleans{"storeKey", "shareToolOutput", "clearKey"};
    const QMap<QString, QPair<int, int>> numbers{{"maxSteps", {1,16}}};
    for (auto it = configuration.begin(); it != configuration.end(); ++it) {
        if (it.key() == "maxTokens" || it.key() == "maxOutputTokens" || it.key() == "maxDurationMs") continue; // Retired settings.
        if (strings.contains(it.key())) {
            if (!it.value().isString() || it.value().toString().size() > (it.key() == "model" ? 128 : it.key() == "apiKey" ? 4096 : 2048)
                    || it.value().toString().contains(QChar::Null) || it.value().toString().contains('\r') || it.value().toString().contains('\n')) return reject(tr("模型文本配置无效"));
        } else if (booleans.contains(it.key())) { if (!it.value().isBool()) return reject(tr("模型开关必须是布尔值")); }
        else if (numbers.contains(it.key())) {
            const auto n = it.value().toDouble(-1); const auto bounds = numbers.value(it.key());
            if (!it.value().isDouble() || n < bounds.first || n > bounds.second || n != int(n)) return reject(tr("模型预算超出允许范围"));
        } else return reject(tr("未知的模型配置字段"));
        if (it.key() != "clearKey") merged.insert(it.key(), it.value());
    }
    if (configuration.value("clearKey").toBool()) merged.insert("apiKey", "");
    const QUrl endpoint(merged.value("baseUrl").toString());
    const QUrl previousEndpoint(m_configuration.value("baseUrl").toString());
    if (!configuration.contains("apiKey") && (endpoint.host() != previousEndpoint.host()
        || endpoint.scheme() != previousEndpoint.scheme() || endpoint.port() != previousEndpoint.port())) merged.insert("apiKey", "");
    if (!endpoint.isValid() || endpoint.host().isEmpty() || !QStringList{"http","https"}.contains(endpoint.scheme())
            || !endpoint.userInfo().isEmpty() || endpoint.hasQuery() || endpoint.hasFragment() || merged.value("model").toString().trimmed().isEmpty()) return reject(tr("请提供有效的模型 API 根地址和模型名称，不在 URL 中夹带凭据或查询参数"));
    const auto python = merged.value("pythonExecutable").toString();
    if (!python.isEmpty() && (!QDir::isAbsolutePath(python) || !QFileInfo(python).isFile())) return reject(tr("请选择可信的 Python/内置 Worker 可执行文件绝对路径"));
    if (automaticBusy() || m_ioActive) {
        m_pendingConfiguration = configuration;
        if (configuration.value("clearKey").toBool()) cancel();
        announce();
        return true;
    }
    const auto path = ownedPath("ai-model.bin"); m_ioActive = true; m_runningGeneration = m_generation; m_operation = "CONFIGURE"; m_state = "SAVING_CONFIGURATION";
    m_io.setFuture(QtConcurrent::run([path, merged] {
        auto persisted = merged; if (!persisted.value("storeKey").toBool()) persisted.remove("apiKey");
        QString error; if (!SecureCredentialStore(path).save(persisted, &error)) return errorResult(QStringLiteral("保存模型设置失败，未更新运行配置"));
        return QJsonObject{{"ok", true}, {"configuration", merged}};
    })); announce(); return true;
}
QString AiService::runtimeScript() const {
    const auto app = QCoreApplication::applicationDirPath();
    for (const auto &relative : {"ai-worker/worker.py", "../../ai-worker/worker.py"}) {
        const auto path = QDir(app).absoluteFilePath(relative); if (QFileInfo::exists(path)) return path;
    }
    return QDir(app).filePath("ai-worker/worker.py");
}
QString AiService::runtimePython() const {
    if (!m_configuration.value("pythonExecutable").toString().isEmpty()) return m_configuration.value("pythonExecutable").toString();
    const auto app = QCoreApplication::applicationDirPath();
#ifdef Q_OS_WIN
    const QStringList candidates{"ai-runtime/MyFolderAiWorker.exe", "ai-runtime/python.exe", "../../../.runtime/ai-worker-dev/Scripts/python.exe"};
#else
    const QStringList candidates{"ai-runtime/MyFolderAiWorker", "ai-runtime/bin/python3", "../../../.runtime/ai-worker-dev/bin/python3"};
#endif
    for (const auto &relative : candidates) { const auto path = QDir(app).absoluteFilePath(relative); if (QFileInfo::exists(path)) return path; }
    return {};
}
QJsonObject AiService::software(const QString &id) const {
    return m_softwareIndex.value(id);
}
void AiService::rebuildSoftwareIndex() {
    m_softwareIndex.clear();
    for (const auto &value : m_discovery->records()) { const auto row = value.toObject(); m_softwareIndex.insert(row.value("softwareId").toString(), row); }
    m_sourceRevision = m_discovery->status().value("revision").toInteger();
    // A directory change is not disproved by finding the same executable again.
    // Only a new successful exploration may retire its invalidation marker.
    ++m_viewRevision; rebuildWatches();
}
void AiService::persistInvalidations() {
    if (m_owner.isEmpty()) return;
    // Small atomic marker, not a catalog rewrite; performed in the independent
    // Service event loop so a rescan/restart cannot revive a known-stale result.
    QSet<QString> relevant;
    for (const auto &value : m_catalog.value("records").toArray()) {
        const auto id = value.toObject().value("softwareId").toString(); if (m_invalidated.contains(id)) relevant.insert(id);
    }
    QJsonArray ids; for (const auto &id : relevant) ids.append(id);
    const auto path = ownedPath("environment-invalidations.json");
    QSaveFile output(path); const auto bytes = QJsonDocument(ids).toJson(QJsonDocument::Compact);
    if (ScopedScanner::isLinkedPath(path) || !QDir().mkpath(QFileInfo(path).absolutePath()) || !output.open(QIODevice::WriteOnly)) { m_error = tr("环境已变化，但无法保存失效标记"); return; }
    output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (output.write(bytes) != bytes.size() || !output.commit()) m_error = tr("环境失效标记未提交，请检查存储空间与权限");
}
void AiService::rebuildWatches() {
    const auto old = m_changes.files() + m_changes.directories(); if (!old.isEmpty()) m_changes.removePaths(old);
    m_watchOwners.clear();
    for (const auto &value : m_catalog.value("records").toArray()) {
        const auto row = value.toObject(); const auto id = row.value("softwareId").toString(); const auto source = software(id);
        QStringList paths{source.value("entryPath").toString(), source.value("installLocation").toString()};
        const auto probe = row.value("probeSpec").toObject();
        if (probe.value("tool").toString() == "read_text") {
            const auto relative = probe.value("arguments").toObject().value("relativePath").toString();
            if (!relative.isEmpty() && !QDir::isAbsolutePath(relative) && !relative.split('/').contains(".."))
                paths.append(QDir(row.value("rootPath").toString()).filePath(relative));
        }
        for (const auto &path : paths) {
            if (!QDir::isAbsolutePath(path) || path.startsWith("//") || ScopedScanner::isLinkedPath(path)) continue;
            if (m_watchOwners.size() >= 256 && !m_watchOwners.contains(path)) continue;
            if (QFileInfo::exists(path)) m_watchOwners[path].insert(id);
        }
    }
    if (!m_watchOwners.isEmpty()) m_changes.addPaths(m_watchOwners.keys());
}
QJsonObject AiService::effectiveCapability(QJsonObject row) const {
    const auto reason = row.value("availabilityReason").toString();
    const auto source = software(row.value("softwareId").toString());
    if (QStringList{"ENTRY_VERIFIED", "ENTRY_MISSING", "NO_VERIFIABLE_ENTRY"}.contains(reason)
        || (reason.startsWith("AI_") && row.value("availabilityPolicyVersion").toInt() != CapabilityStore::AvailabilityPolicyVersion)) {
        row.insert("availability", "UNKNOWN");
        row.insert("availabilityReason", "NOT_CHECKED");
        row.remove("checkedAt");
    }
    const auto status = m_discovery->status();
    if (m_invalidated.contains(row.value("softwareId").toString())) {
        row.insert("availability", "STALE"); row.insert("availabilityReason", "ENVIRONMENT_CHANGED");
    } else if (!status.value("observedInSession").toBool() || status.value("revision").toInteger() == 0 || status.value("state").toString() == "LOADING") {
        row.insert("availability", "STALE"); row.insert("availabilityReason", "SOFTWARE_NOT_REOBSERVED");
    } else if (source.isEmpty() || CapabilityStore::softwareFingerprint(source) != row.value("softwareFingerprint").toString()) {
        row.insert("availability", source.value("presence").toString() == "MISSING" ? "UNAVAILABLE" : "STALE"); row.insert("availabilityReason", "SOFTWARE_CHANGED");
    } else if (QStringList{"AVAILABLE", "UNAVAILABLE"}.contains(row.value("availability").toString()) && row.contains("checkedAt")) {
        const auto checked = QDateTime::fromString(row.value("checkedAt").toString(), Qt::ISODateWithMs);
        const auto age = checked.msecsTo(QDateTime::currentDateTimeUtc());
        if (!checked.isValid() || age < -60000 || age > (reason.startsWith("AI_") ? kProgramCheckTtlMs : 300000)) {
            row.insert("availability", "STALE"); row.insert("availabilityReason", "CHECK_EXPIRED");
        }
    }
    if (row.value("availabilityReason").toString() != reason) row.remove("healthAssessment");
    return row;
}
bool AiService::start(const QString &kind, const QString &softwareId, const QJsonObject &options, QString *error) {
    auto reject = [&](const QString &message) { m_error = message; if (error) *error = message; announce(); return false; };
    if (kind == "TEST_MODEL" && m_ready && options.isEmpty() && softwareId.isEmpty()
        && !status().value("controlsBusy").toBool() && (automaticBusy() || m_ioActive)) {
        m_pendingModelTest = true;
        announce();
        return true;
    }
    if (!m_ready || m_ioActive || !m_context.isEmpty() || m_gateway.busy() || automaticBusy()) return reject(tr("AI 或执行层仍有任务，暂不能开始"));
    if (m_batch.value("state").toString() == "RUNNING" && !m_batchDispatch) return reject(tr("批量任务正在运行，请等待完成或取消"));
    if (!QStringList{"TEST_MODEL", "IDENTIFY", "EXPLORE"}.contains(kind)) return reject(tr("未知的 AI 任务类型"));
    if (m_configuration.value("baseUrl").toString().isEmpty() || m_configuration.value("model").toString().isEmpty()) return reject(tr("请先保存模型 API 地址与模型名"));
    for (auto it = options.begin(); it != options.end(); ++it) {
        if (it.key() == "rootPath") { if (!it.value().isString() || it.value().toString().size() > 2048) return reject(tr("探索根目录无效")); }
        else if (it.key() == "allowExecution" || it.key() == "shareToolOutput") { if (!it.value().isBool()) return reject(tr("探索授权必须是布尔值")); }
        else return reject(tr("未知的 AI 任务选项"));
    }
    const auto record = kind == "TEST_MODEL" ? QJsonObject() : software(softwareId);
    if (kind != "TEST_MODEL" && (record.isEmpty() || record.value("presence").toString() == "MISSING")) return reject(tr("软件记录不存在或已缺失，请先重新发现"));
    const bool allowRun = options.value("allowExecution").toBool();
    if (kind == "EXPLORE" && allowRun && (m_runtime->authorityHarnessPolicy() != "FULL_ACCESS" || m_runtime->authorityActivationState() != "ACTIVE")) return reject(tr("程序探测需要实际激活 Full Access；可取消执行选项，仅分析文件"));
    QString runtimeError;
    if (!m_worker.setRuntime(runtimePython(), runtimeScript(), &runtimeError)) return reject(runtimeError);
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto root = options.value("rootPath").toString(record.value("installLocation").toString());
    if (kind == "EXPLORE" && !m_gateway.begin(id, record, root, allowRun, &runtimeError)) return reject(runtimeError);
    const bool share = options.value("shareToolOutput").toBool(m_configuration.value("shareToolOutput").toBool());
    m_context = {{"jobId", id}, {"softwareId", softwareId}, {"kind", kind}, {"rootPath", kind == "EXPLORE" ? root : QString()},
        {"softwareFingerprint", CapabilityStore::softwareFingerprint(record)}, {"model", m_configuration.value("model")},
        {"provider", m_configuration.value("baseUrl")}, {"shareToolOutput", share}, {"catalogRevision", m_discovery->status().value("revision")}};
    m_jobEnvironmentEpoch = m_environmentEpoch;
    m_lastJob = {{"jobId", id}, {"softwareId", softwareId}, {"kind", kind}, {"state", "RUNNING"}};
    m_cancel = std::make_shared<std::atomic_bool>(false); m_error.clear(); m_state = "RUNNING";
    QJsonObject budget{{"maxSteps", m_configuration.value("maxSteps")}};
    if (kind == "TEST_MODEL") {
        budget.insert("maxSteps", 1);
        budget.insert("maxDurationMs", kModelConnectionTestTimeoutMs);
    }
    const QJsonObject payload{{"kind", kind}, {"software", record}, {"shareToolOutput", share}, {"budget", budget},
        {"model", QJsonObject{{"baseUrl", m_configuration.value("baseUrl")}, {"model", m_configuration.value("model")}, {"apiKey", m_configuration.value("apiKey")}}}};
    auto workerPayload = payload;
    workerPayload.insert("plainDescription", true);
    if (!m_worker.startJob(id, workerPayload, &runtimeError)) { m_gateway.end(); finishJob(false, "WORKER_START_REJECTED", runtimeError); return reject(runtimeError); }
    announce(); return true;
}
int AiService::activeAutomatic() const {
    int count = 0;
    for (const auto &lane : m_autoLanes) if (lane && !lane->context.isEmpty()) ++count;
    return count;
}
bool AiService::automaticBusy() const {
    return activeAutomatic() != 0 || !m_autoSaves.isEmpty() || !m_autoSaving.context.isEmpty();
}
bool AiService::startAutomatic(AutoLane &lane, const QJsonObject &row, const QString &kind,
                               const QString &root, QString *error) {
    const bool explore = kind == "EXPLORE";
    const bool health = kind == "CHECK_AVAILABILITY";
    const bool research = explore || kind == "IDENTIFY";
    if (!lane.worker.setRuntime(runtimePython(), runtimeScript(), error)) return false;
    const auto job = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto researchScope = m_discovery->status().value("metadata").toObject().value("configuration").toObject();
    if (explore && !lane.gateway.begin(job, row, root, false, error, true, false, true, researchScope)) return false;
    if (health && !lane.gateway.begin(job, row, root, true, error, false, true)) return false;
    const auto researchScopes = explore ? lane.gateway.researchScopes() : QJsonArray{};
    if (explore && !AutomaticResearchPolicy::hasApprovedLocalAnchor(researchScopes)) {
        lane.gateway.end();
        return false;
    }
    lane.epoch = m_environmentEpoch;
    lane.context = {{"jobId", job}, {"kind", kind}, {"softwareId", row.value("softwareId")},
        {"softwareFingerprint", CapabilityStore::softwareFingerprint(row)}, {"rootPath", explore ? root : QString()},
        {"model", m_configuration.value("model")}, {"provider", m_configuration.value("baseUrl")},
        {"shareToolOutput", explore}, {"catalogRevision", m_discovery->status().value("revision")}, {"automatic", true},
        {"observationVersion", kResearchObservationVersion}};
    if (research) lane.context.insert("researchScopeFingerprint", researchScopeFingerprint(researchScope));
    QJsonObject budget;
    if (!health) {
        const int baseSteps = qBound(1, m_configuration.value("maxSteps").toInt(8), 16);
        budget.insert("maxSteps", baseSteps);
        if (explore) budget.insert("complexMaxSteps", qMin(32, baseSteps * 2));
    }
    auto workerFacts = row;
    if (research || health) workerFacts.insert("softwareRootAvailable", !root.isEmpty());
    if (research) workerFacts.insert("platform", QSysInfo::kernelType());
    QJsonObject payload{{"kind", kind}, {"software", workerFacts}, {"shareToolOutput", explore || health}, {"budget", budget}, {"plainDescription", true}, {"automatic", true},
        {"model", QJsonObject{{"baseUrl", m_configuration.value("baseUrl")}, {"model", m_configuration.value("model")}, {"apiKey", m_configuration.value("apiKey")}}}};
    if (research) {
        payload.insert("researchSoftware", true);
        payload.insert("deepResearch", true);
        payload.insert("researchScopes", researchScopes);
    }
    if (health && !m_invalidated.contains(row.value("softwareId").toString())) {
        const auto previous = CapabilityStore::previousExploration(ownedPath("capabilities.sqlite"), m_catalog, row);
        if (!previous.isEmpty())
            payload.insert("previousExploration", AiWorkerBridge::redactData(previous, m_configuration.value("apiKey").toString()));
    }
    if (lane.worker.startJob(job, payload, error)) return true;
    lane.context = {}; lane.gateway.end();
    return false;
}
void AiService::saveNextAutomatic() {
    if (!m_ready || m_ioActive) return;
    while (!m_autoSaves.isEmpty()) {
        auto item = m_autoSaves.dequeue();
        const auto source = software(item.context.value("softwareId").toString());
        if (source.isEmpty() || CapabilityStore::softwareFingerprint(source) != item.context.value("softwareFingerprint").toString()) {
            recordAutomatic(item.context, false, "SOFTWARE_CHANGED", tr("软件发生变化，旧结果未保存"));
            continue;
        }
        const auto scopeVersion = item.context.value("researchScopeFingerprint").toString();
        if (!scopeVersion.isEmpty() && scopeVersion != researchScopeFingerprint(
                m_discovery->status().value("metadata").toObject().value("configuration").toObject())) continue;
        const auto path = ownedPath("capabilities.sqlite");
        m_autoSaving = item;
        m_cancel = std::make_shared<std::atomic_bool>(false);
        const auto flag = m_cancel;
        const bool health = item.context.value("kind").toString() == "CHECK_AVAILABILITY";
        if (health && m_invalidated.contains(item.context.value("softwareId").toString())) { m_autoSaving = {}; continue; }
        m_ioActive = true; m_runningGeneration = m_generation; m_operation = health ? "AUTO_CHECK" : "AUTO_ANALYSIS";
        m_io.setFuture(QtConcurrent::run([path, item, flag, health] {
            if (health) return CapabilityStore::saveProgramAvailability(path, item.context.value("softwareId").toString(),
                item.context.value("softwareFingerprint").toString(), item.proofs, flag, item.result.value("description").toString());
            return CapabilityStore::saveAnalysis(path, item.context, item.result, item.proofs, flag);
        }));
        return;
    }
    announce();
}
void AiService::recordAutomatic(const QJsonObject &context, bool ok, const QString &code, const QString &message) {
    if ((code == "MODEL_HTTP_ERROR" || code == "WEB_SEARCH_HTTP_ERROR") && (message.contains("HTTP 401") || message.contains("HTTP 402")
        || message.contains("HTTP 403") || message.contains("HTTP 404"))) {
        m_autoPaused = true; m_error = message;
    } else if (!m_autoPaused && code != "JOB_CANCELLED") m_error = ok ? QString() : message;
    m_lastJob = {{"jobId", context.value("jobId")}, {"kind", context.value("kind")}, {"softwareId", context.value("softwareId")},
        {"state", ok ? "SUCCEEDED" : code == "JOB_CANCELLED" ? "CANCELLED" : "FAILED"}, {"code", code}, {"message", message},
        {"finishedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    if (!ok && code != "JOB_CANCELLED") logAutomaticFailure(context, code, message);
    announce();
}
void AiService::logAutomaticFailure(const QJsonObject &context, const QString &code, const QString &message, const QString &phase) {
    if (m_owner.isEmpty()) return;
    const auto id = context.value("softwareId").toString();
    const auto kind = context.value("kind").toString();
    const auto name = context.value("softwareName").toString(software(id).value("name").toString());
    const auto redact = [this](const QString &text, qsizetype limit) {
        return AiWorkerBridge::redactData(QJsonObject{{"text", text}}, m_configuration.value("apiKey").toString())
            .value("text").toString().simplified().left(limit);
    };
    QString step = phase;
    if (step.isEmpty()) {
        if (code.startsWith("WEB_SEARCH_")) step = tr("联网搜索");
        else if (code == "MODEL_CONNECT_TIMEOUT" || code == "MODEL_CONNECTION_FAILED") step = tr("连接模型接口");
        else if (code == "MODEL_READ_TIMEOUT") step = tr("等待模型回复");
        else if (code == "MODEL_TOOL_REQUEST_INVALID" || code.startsWith("TOOL_") || code == "STEP_BUDGET_EXCEEDED") step = tr("处理工具请求");
        else if (code.startsWith("MODEL_")) step = tr("模型请求或响应");
        else if (code.startsWith("WORKER_") || code == "HEALTH_START_REJECTED") step = tr("AI Worker");
        else if (code == "CAPABILITY_SAVE_FAILED" || code == "SOFTWARE_CHANGED") step = tr("保存结果");
        else if (code.startsWith("RESEARCH_")) step = tr("核对资料与生成报告");
        else step = tr("执行任务");
    }
    const QJsonObject entry{{"softwareName", redact(name, 180)}, {"softwareId", redact(id, 128)},
        {"jobId", redact(context.value("jobId").toString(), 64)}, {"kind", kind},
        {"finishedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}, {"phase", step}, {"code", redact(code, 96)},
        {"message", redact(message.isEmpty() ? tr("任务没有返回更详细的错误信息") : message, 600)}};
    m_failureEntries.append(entry);
    if (m_failureEntries.size() > kRecentFailures) m_failureEntries.removeFirst();
    if (!appendFailureLog(ownedPath("logs/ai-failures.jsonl"), entry))
        m_failureLogError = tr("无法写入本机失败日志；当前详情暂存在内存中。");
}
void AiService::advanceAutomatic() {
    if (!m_pendingConfiguration.isEmpty() || m_pendingModelTest) {
        if (m_ioActive || automaticBusy()) return;
        if (!m_pendingConfiguration.isEmpty()) {
            const auto request = m_pendingConfiguration;
            m_pendingConfiguration = {};
            QString error;
            if (!configureModel(request, &error)) { m_error = error; announce(); }
        } else {
            m_pendingModelTest = false;
            start("TEST_MODEL", {}, {});
        }
        return;
    }
    int total = 0, completed = 0, failed = 0;
    auto show = [&](const QString &state, const QString &name = {}, int pending = 0) {
        auto value = m_autoStatus;
        value.insert("state", state); value.insert("softwareName", name); value.insert("pending", pending);
        value.insert("active", activeAutomatic());
        if (total > 0 || state == "CURRENT") {
            value.insert("total", total); value.insert("completed", completed); value.insert("failed", failed);
        }
        if (value != m_autoStatus) { m_autoStatus = value; announce(); }
    };
    if (!hasAutomaticModel()) { show("WAITING_MODEL"); return; }
    if (m_autoPaused) { show("PAUSED"); return; }
    if (m_ioActive || !m_context.isEmpty() || m_gateway.busy() || m_batch.value("state").toString() == "RUNNING") return;
    if (!m_autoSaves.isEmpty()) { saveNextAutomatic(); return; }
    for (const auto &lane : m_autoLanes) {
        if (lane->context.value("kind").toString() == "CHECK_AVAILABILITY") { show("CHECKING_AVAILABILITY"); return; }
    }
    if (runtimePython().isEmpty()) { show("WAITING_RUNTIME"); return; }
    const auto discovery = m_discovery->status();
    if (discovery.value("busy").toBool()) { show("DISCOVERING"); return; }
    if (!discovery.value("observedInSession").toBool()) {
        show(discovery.value("state").toString() == "FAILED" ? "DISCOVERY_FAILED" : "DISCOVERING"); return;
    }
    const auto metadata = discovery.value("metadata").toObject();
    const auto scope = metadata.value("configuration").toObject();
    const auto scopeFingerprint = researchScopeFingerprint(scope);
    const bool configuredScan = !scope.value("roots").toArray().isEmpty();
    if (metadata.value("scanSummary").toObject().value("status").toString() == "NOT_RUN"
        && (configuredScan || scope.value("includePathTools").toBool())) {
        show("DISCOVERING"); return;
    }
    const auto analyses = m_catalog.value("analyses").toArray();
    QHash<QString, QJsonObject> prior;
    for (const auto &value : analyses) {
        const auto row = value.toObject(); prior.insert(row.value("softwareId").toString(), row);
    }
    int pending = 0;
    bool skipped = false, limited = false;
    QString latest;
    for (const auto &value : m_discovery->records()) {
        const auto row = value.toObject();
        if (row.value("presence").toString() != "OBSERVED") continue;
        const auto id = row.value("softwareId").toString();
        if (id.isEmpty()) continue;
        ++total;
        const auto old = prior.value(id);
        const auto current = CapabilityStore::softwareFingerprint(row);
        const auto attempt = current + ':' + scopeFingerprint;
        const auto oldKind = old.value("kind").toString();
        const bool unchanged = old.value("softwareFingerprint").toString() == current && !m_invalidated.contains(id);
        if (unchanged && ((oldKind == "EXPLORE" && !old.value("automatic").toBool())
                || (old.value("observationVersion").toInt() >= kResearchObservationVersion
                    && old.value("researchScopeFingerprint").toString() == scopeFingerprint))) {
            ++completed; continue;
        }
        const auto root = AutomaticResearchPolicy::softwareDirectory(row);
        const bool explore = !root.isEmpty() || configuredScan;
        // Keep a user-created exploration if its custom directory disappeared;
        // automatic records have no such override and can be refreshed from metadata.
        if (oldKind == "EXPLORE" && !old.value("automatic").toBool() && !explore && !old.value("rootPath").toString().isEmpty()) {
            if (!m_missingRootLogged.contains(id)) {
                m_missingRootLogged.insert(id);
                logAutomaticFailure({{"softwareId", id}, {"softwareName", row.value("name")}, {"kind", "EXPLORE"}},
                    "SOFTWARE_ROOT_UNAVAILABLE", tr("上次探索的安装目录目前不可用，未重新生成能力报告。"), tr("核对安装目录"));
                announce();
            }
            skipped = true; ++failed; continue;
        }
        m_missingRootLogged.remove(id);
        bool running = false;
        for (const auto &lane : m_autoLanes) running = running || lane->context.value("softwareId").toString() == id;
        if (running) continue;
        if (m_autoAttempts.value(id) == attempt) { skipped = true; ++failed; continue; }
        if (old.isEmpty() && (analyses.size() >= 500 || m_catalog.value("records").toArray().size() >= 1000)) {
            limited = true; continue;
        }
        ++pending;
        for (auto &lane : m_autoLanes) {
            if (!lane->context.isEmpty() || lane->gateway.busy()) continue;
            m_autoAttempts.insert(id, attempt);
            QString error;
            latest = row.value("name").toString();
            bool started = explore && startAutomatic(*lane, row, "EXPLORE", root, &error);
            if (!started && !root.isEmpty() && configuredScan)
                started = startAutomatic(*lane, row, "EXPLORE", {}, &error);
            if (!started && !startAutomatic(*lane, row, "IDENTIFY", {}, &error)) {
                recordAutomatic({{"softwareId", id}, {"kind", "IDENTIFY"}}, false, "WORKER_START_REJECTED", error);
                show("PARTIAL"); return;
            }
            break;
        }
    }
    if (activeAutomatic()) {
        show("EXPLORING", latest, pending);
        return;
    }
    // Availability runs only after the generation lanes and their durable saves have drained.
    if (pending == 0 && m_runtime->authorityOsExecutor() == "USER" && m_runtime->authorityActivationState() == "ACTIVE") {
        const auto now = QDateTime::currentDateTimeUtc();
        for (const auto &value : m_catalog.value("records").toArray()) {
            const auto record = value.toObject();
            const auto id = record.value("softwareId").toString();
            if (m_healthAttempts.contains(id) || m_invalidated.contains(id)) continue;
            const auto source = software(id);
            if (source.value("presence").toString() != "OBSERVED"
                || CapabilityStore::softwareFingerprint(source) != record.value("softwareFingerprint").toString()) continue;
            const auto reason = record.value("availabilityReason").toString();
            const auto checked = QDateTime::fromString(record.value("checkedAt").toString(), Qt::ISODateWithMs);
            if (reason.startsWith("AI_") && record.value("availabilityPolicyVersion").toInt() == CapabilityStore::AvailabilityPolicyVersion && checked.isValid()
                && checked.msecsTo(now) >= 0 && checked.msecsTo(now) < (reason.startsWith("AI_") ? kProgramCheckTtlMs : 300000)) continue;
            auto root = QDir::fromNativeSeparators(source.value("installLocation").toString());
            if (!QDir::isAbsolutePath(root) || root.startsWith("//") || QDir(root).isRoot()
                || QDir::cleanPath(root).compare(QDir::homePath(), Qt::CaseInsensitive) == 0 || ScopedScanner::isLinkedPath(root)
                || !QFileInfo(root).isDir()) root.clear();
            for (auto &lane : m_autoLanes) {
                if (!lane->context.isEmpty() || lane->gateway.busy()) continue;
                m_healthAttempts.insert(id);
                QString error;
                if (!startAutomatic(*lane, source, "CHECK_AVAILABILITY", root, &error)
                    && (root.isEmpty() || !startAutomatic(*lane, source, "CHECK_AVAILABILITY", {}, &error)))
                    recordAutomatic({{"kind", "CHECK_AVAILABILITY"}, {"softwareId", id}}, false, "HEALTH_START_REJECTED", error);
                break;
            }
            if (activeAutomatic() == int(m_autoLanes.size())) break;
        }
        if (!m_autoSaves.isEmpty()) { saveNextAutomatic(); show("CHECKING_AVAILABILITY"); return; }
        if (activeAutomatic()) { show("CHECKING_AVAILABILITY"); return; }
    }
    show(limited ? "LIMIT_REACHED" : skipped ? "PARTIAL" : "CURRENT");
}
bool AiService::startBatch(const QString &kind, const QJsonArray &ids, const QJsonObject &options, QString *error) {
    auto reject = [&](const QString &message) { if (error) *error = message; return false; };
    if (!m_ready || m_ioActive || !m_context.isEmpty() || m_gateway.busy() || automaticBusy() || m_batch.value("state").toString() == "RUNNING") return reject(tr("请等待当前任务完成"));
    if (!QStringList{"IDENTIFY", "EXPLORE"}.contains(kind) || ids.isEmpty() || ids.size() > 10) return reject(tr("每批选择 1～10 个软件，仅支持识别或探索"));
    QSet<QString> unique; QJsonArray queue;
    for (const auto &value : ids) {
        if (!value.isString() || value.toString().size() > 128 || unique.contains(value.toString())) return reject(tr("批量软件标识无效或重复"));
        const auto row = software(value.toString());
        if (row.isEmpty() || row.value("presence").toString() == "MISSING") return reject(tr("部分软件不存在，请重新选择"));
        unique.insert(value.toString()); queue.append(QJsonObject{{"kind", kind}, {"softwareId", value}, {"options", options}});
    }
    m_queue = queue; m_batch = {{"state", "RUNNING"}, {"total", ids.size()}, {"completed", 0}, {"failed", 0}, {"results", QJsonArray()}};
    QTimer::singleShot(0, this, &AiService::advanceBatch); announce(); return true;
}
void AiService::advanceBatch() {
    if (m_batch.value("state").toString() != "RUNNING" || !m_ready) return;
    if (m_queue.isEmpty()) { m_batch.insert("state", "FINISHED"); announce(); return; }
    const auto next = m_queue.takeAt(0).toObject(); QString error;
    auto options = next.value("options").toObject();
    const auto row = software(next.value("softwareId").toString());
    if (!options.contains("rootPath")) {
        auto root = row.value("installLocation").toString(); if (root.isEmpty()) root = QFileInfo(row.value("entryPath").toString()).absolutePath();
        options.insert("rootPath", root);
    }
    m_batchDispatch = true;
    const int completed = m_batch.value("completed").toInt();
    const bool started = start(next.value("kind").toString(), next.value("softwareId").toString(), options, &error);
    m_batchDispatch = false;
    if (!started && m_context.isEmpty() && m_batch.value("completed").toInt() == completed) {
        // startJob can already have produced a terminal result; only append a
        // validation failure when this item was not recorded by finishJob().
        m_lastJob = {{"softwareId", next.value("softwareId")}, {"kind", next.value("kind")}};
        finishJob(false, "BATCH_ITEM_REJECTED", error);
    }
}
void AiService::cancel() {
    if (hasAutomaticModel()) m_autoPaused = true;
    for (auto &lane : m_autoLanes) if (!lane->context.isEmpty()) { lane->gateway.cancel(); lane->worker.cancel(); }
    m_queue = {}; if (m_batch.value("state").toString() == "RUNNING") m_batch.insert("state", "CANCELLED");
    if (m_cancel && !(m_ioActive && m_operation == "AUTO_ANALYSIS")) m_cancel->store(true);
    const bool check = m_context.value("kind").toString() == "CHECK";
    m_gateway.cancel(); m_worker.cancel();
    if (check && !m_ioActive) { m_gateway.end(); finishJob(false, "JOB_CANCELLED", tr("能力复查已取消，未更新状态")); }
    if (m_ioActive && m_operation == "ANALYSIS") m_state = "CANCELLING"; announce();
}
bool AiService::checkCapability(const QString &id, bool allowExecution, QString *error) {
    auto reject = [&](const QString &message) { if (error) *error = message; return false; };
    if (status().value("busy").toBool() || !m_ready) return reject(tr("请等待当前任务完成"));
    QJsonObject row;
    for (const auto &value : m_catalog.value("records").toArray()) if (value.toObject().value("id").toString() == id) row = value.toObject();
    if (row.isEmpty()) return reject(tr("能力不存在"));
    const auto source = software(row.value("softwareId").toString());
    if (!m_discovery->status().value("observedInSession").toBool() || source.isEmpty() || m_invalidated.contains(row.value("softwareId").toString())
        || CapabilityStore::softwareFingerprint(source) != row.value("softwareFingerprint").toString()) return reject(tr("软件环境已变化，请重新发现并探索后再复查"));
    const auto request = row.value("probeSpec").toObject();
    if (request.isEmpty()) return reject(tr("没有有证据的复查方案，请重新探索并生成探测建议"));
    const bool run = request.value("tool").toString().startsWith("run_");
    if (run && (!allowExecution || m_runtime->authorityHarnessPolicy() != "FULL_ACCESS" || m_runtime->authorityActivationState() != "ACTIVE")) return reject(tr("此复查会运行程序，需要本次显式授权及已激活 Full Access"));
    const auto job = QUuid::createUuid().toString(QUuid::WithoutBraces); QString gatewayError;
    if (!m_gateway.begin(job, source, row.value("rootPath").toString(), run && allowExecution, &gatewayError)) return reject(gatewayError);
    m_context = {{"jobId", job}, {"kind", "CHECK"}, {"capabilityId", id}, {"softwareId", row.value("softwareId")},
        {"softwareFingerprint", row.value("softwareFingerprint")}, {"probeSpec", request}};
    m_lastJob = {{"jobId", job}, {"kind", "CHECK"}, {"state", "RUNNING"}}; m_state = "CHECKING"; m_error.clear();
    m_gateway.dispatch(job, QUuid::createUuid().toString(QUuid::WithoutBraces), request); announce(); return true;
}
void AiService::onProbeFinished(const QJsonObject &result) {
    const auto context = m_context;
    // Defer end() because the gateway is currently emitting its completion signal.
    QTimer::singleShot(0, this, [this, context, result] {
        if (context != m_context) return;
        m_gateway.end();
        const auto source = software(context.value("softwareId").toString());
        if (m_invalidated.contains(context.value("softwareId").toString()) || CapabilityStore::softwareFingerprint(source) != context.value("softwareFingerprint").toString()) {
            finishJob(false, "SOFTWARE_CHANGED", tr("复查期间软件环境发生变化，结果未保存")); return;
        }
        const bool ok = result.value("ok").toBool(), program = result.value("tool").toString().startsWith("run_");
        const bool executedFailure = program && result.value("data").toObject().value("exitCode").isDouble();
        QJsonObject update{{"availability", ok ? program ? "AVAILABLE" : "UNKNOWN" : executedFailure ? "UNAVAILABLE" : "UNKNOWN"},
            {"availabilityReason", ok ? program ? "PROBE_PASSED" : "ARTIFACT_OBSERVED" : executedFailure ? "PROBE_FAILED" : "CHECK_INCONCLUSIVE"},
            {"checkedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}, {"probeApproved", true},
            {"lastProbeEvidence", QJsonObject{{"taskId", result.value("taskId")}, {"tool", result.value("tool")},
                {"code", result.value("code")}, {"ok", ok}, {"actualOsExecutor", result.value("actualOsExecutor")}}}};
        const auto path = ownedPath("capabilities.sqlite"), id = context.value("capabilityId").toString();
        m_ioActive = true; m_runningGeneration = m_generation; m_operation = "PROBE"; m_state = "SAVING_CHECK";
        m_io.setFuture(QtConcurrent::run([path, id, update] { return CapabilityStore::updateAvailability(path, id, update); })); announce();
    });
}
bool AiService::inspectEvidence(const QString &id, QString *error) {
    if (status().value("busy").toBool() || !m_ready) { if (error) *error = tr("请等待当前任务完成"); return false; }
    bool referenced = false;
    for (const auto &value : m_catalog.value("records").toArray()) if (value.toObject().value("evidenceRefs").toArray().contains(id)) referenced = true;
    if (!referenced) { if (error) *error = tr("证据不属于当前能力表"); return false; }
    m_lastEvidence = {}; const auto path = ownedPath("capabilities.sqlite");
    m_ioActive = true; m_runningGeneration = m_generation; m_operation = "EVIDENCE"; m_state = "LOADING_EVIDENCE";
    m_io.setFuture(QtConcurrent::run([path, id] { return CapabilityStore::evidence(path, id); })); announce(); return true;
}
bool AiService::inspectHistory(const QString &softwareId, QString *error) {
    if (status().value("busy").toBool() || !m_ready) { if (error) *error = tr("请等待当前任务完成"); return false; }
    if (software(softwareId).isEmpty()) { if (error) *error = tr("软件记录不存在"); return false; }
    m_lastHistory = {}; const auto path = ownedPath("capabilities.sqlite");
    m_ioActive = true; m_runningGeneration = m_generation; m_operation = "HISTORY"; m_state = "LOADING_HISTORY";
    m_io.setFuture(QtConcurrent::run([path, softwareId] { return CapabilityStore::history(path, softwareId); })); announce(); return true;
}
void AiService::finishJob(bool ok, const QString &code, const QString &message) {
    m_lastJob.insert("state", ok ? "SUCCEEDED" : code == "JOB_CANCELLED" ? "CANCELLED" : "FAILED");
    m_lastJob.insert("code", code); m_lastJob.insert("message", message);
    m_lastJob.insert("finishedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    m_context = {}; m_state = ok ? "IDLE" : code == "JOB_CANCELLED" ? "CANCELLED" : "FAILED";
    if (m_batch.value("state").toString() == "RUNNING") {
        auto results = m_batch.value("results").toArray(); results.append(m_lastJob); m_batch.insert("results", results);
        m_batch.insert("completed", m_batch.value("completed").toInt() + 1);
        if (!ok) m_batch.insert("failed", m_batch.value("failed").toInt() + 1);
        QTimer::singleShot(0, this, &AiService::advanceBatch);
    }
    m_error = ok || code == "JOB_CANCELLED" ? QString() : message; announce();
}
void AiService::onWorkerFinished(const QString &id, bool ok, const QJsonObject &result, const QString &code, const QString &message) {
    if (m_context.value("jobId").toString() != id) return;
    const auto kind = m_context.value("kind").toString();
    const auto proofs = kind == "EXPLORE"
        ? AiWorkerBridge::redactData(m_gateway.evidence(id), m_configuration.value("apiKey").toString()) : QJsonObject{};
    m_gateway.end();
    if (!ok) { finishJob(false, code, message); return; }
    if (kind == "TEST_MODEL") { finishJob(true, "OK", tr("模型接口已连通")); return; }
    const auto current = software(m_context.value("softwareId").toString());
    if (current.isEmpty() || CapabilityStore::softwareFingerprint(current) != m_context.value("softwareFingerprint").toString()) { finishJob(false, "SOFTWARE_CHANGED", tr("探索期间软件事实发生变化，结果未保存，请重新发现/探索")); return; }
    const auto path = ownedPath("capabilities.sqlite"); const auto context = m_context; const auto flag = m_cancel;
    m_ioActive = true; m_runningGeneration = m_generation; m_operation = "ANALYSIS"; m_state = "VALIDATING_AND_SAVING";
    m_io.setFuture(QtConcurrent::run([path, context, result, proofs, flag] { return CapabilityStore::saveAnalysis(path, context, result, proofs, flag); })); announce();
}
QJsonObject AiService::page(int offset, int limit, const QString &softwareId) const {
    QJsonArray rows, analyses; int matched = 0, bytes = 0; bool full = false;
    const auto start = qMax(0, offset), count = qBound(1, limit, 50);
    for (const auto &value : m_catalog.value("records").toArray()) {
        auto row = effectiveCapability(value.toObject()); if (!softwareId.isEmpty() && row.value("softwareId").toString() != softwareId) continue;
        if (matched++ < start || full || rows.size() >= count) continue;
        row.insert("softwareName", software(row.value("softwareId").toString()).value("name"));
        const auto size = QJsonDocument(row).toJson(QJsonDocument::Compact).size(); if (bytes + size > 384 * 1024) { full = true; continue; }
        bytes += size; rows.append(row);
    }
    for (const auto &value : m_catalog.value("analyses").toArray()) {
        if (analyses.size() >= 10) break;
        auto profile = value.toObject();
        if (softwareId.isEmpty() || profile.value("softwareId").toString() == softwareId) {
            profile.remove("researchComponents"); // Internal handoff; the details pane keeps its current summary.
            analyses.append(profile);
        }
    }
    return {{"rows", rows}, {"analyses", analyses}, {"offset", start}, {"softwareId", softwareId}, {"nextOffset", start + rows.size()}, {"total", matched}, {"revision", qint64(m_viewRevision)}};
}
QJsonObject AiService::annotateSoftwarePage(QJsonObject page) const {
    if (!m_ready) return page;
    QHash<QString, QJsonObject> analyses;
    for (const auto &value : m_catalog.value("analyses").toArray()) {
        const auto row = value.toObject(); analyses.insert(row.value("softwareId").toString(), row);
    }
    QJsonArray rows;
    for (const auto &value : page.value("rows").toArray()) {
        auto row = value.toObject();
        const auto id = row.value("softwareId").toString();
        const auto analysis = analyses.value(id);
        if (!m_invalidated.contains(id) && row.value("presence").toString() == "OBSERVED"
            && analysis.value("softwareFingerprint").toString() == CapabilityStore::softwareFingerprint(row)) {
            row.insert("aiIdentity", analysis.value("identifiedAs"));
        }
        rows.append(row);
    }
    page.insert("rows", rows);
    page.insert("analysisRevision", m_catalog.value("revision").toInteger());
    return page;
}
QJsonObject AiService::reportData() const {
    if (m_catalog.value("revision").toInteger() == 0) return {};
    QJsonArray rows; QJsonObject availabilityBySoftware;
    for (const auto &value : m_catalog.value("records").toArray()) {
        const auto source = effectiveCapability(value.toObject()); QJsonObject row;
        const auto id = source.value("softwareId").toString();
        const auto state = source.value("availability").toString();
        const QStringList ordered{"UNKNOWN", "STALE", "UNAVAILABLE", "AVAILABLE"};
        const auto prior = availabilityBySoftware.value(id).toObject();
        if (!id.isEmpty() && (prior.isEmpty() || ordered.indexOf(state) > ordered.indexOf(prior.value("availability").toString())))
            availabilityBySoftware.insert(id, QJsonObject{{"availability", state}, {"checkedAt", source.value("checkedAt")},
                {"availabilityReason", source.value("availabilityReason")}});
        for (const auto &key : {"id", "softwareId", "name", "description", "inferredPurpose", "confidence", "availability", "availabilityReason", "describedAt", "checkedAt"})
            if (source.contains(key)) row.insert(key, source.value(key).isString() ? QJsonValue(cleanReportText(source.value(key).toString())) : source.value(key));
        if (source.contains("researchSources") || source.contains("researchWarning")) {
            auto description = row.value("description").toString();
            description.remove(QRegularExpression(" *\\[[we][0-9]+\\]"));
            row.insert("description", description);
        }
        rows.append(row);
    }
    return {{"observedAt", m_catalog.value("observedAt")}, {"availabilityBySoftware", availabilityBySoftware},
        {"data", QJsonObject{{"records", rows}, {"recordCount", rows.size()}, {"truncated", false}, {"revision", m_catalog.value("revision")}}}};
}
