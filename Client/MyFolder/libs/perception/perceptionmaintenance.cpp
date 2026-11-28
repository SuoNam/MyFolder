#include "perceptionmaintenance.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtConcurrentRun>

namespace {
QJsonObject defaults() { return {{"resourcesEnabled", true}, {"resourceIntervalMs", 5000},
    {"discoveryEnabled", true}, {"discoveryIntervalMs", 900000}}; }
bool valid(const QJsonObject &policy) {
    if (policy.size() != 4 || !policy.value("resourcesEnabled").isBool() || !policy.value("discoveryEnabled").isBool()) return false;
    for (const auto &key : {"resourceIntervalMs", "discoveryIntervalMs"}) {
        const auto number = policy.value(key).toDouble(-1);
        const int minimum = QString(key) == "resourceIntervalMs" ? 1000 : 300000;
        const int maximum = QString(key) == "resourceIntervalMs" ? 60000 : 86400000;
        if (!policy.value(key).isDouble() || number < minimum || number > maximum || number != int(number)) return false;
    }
    return true;
}
QJsonObject fail(const QString &message) { return {{"ok", false}, {"error", message}}; }
QJsonObject read(const QString &path) {
    if (ScopedScanner::isLinkedPath(path)) return fail("维护设置路径包含链接");
    if (!QFileInfo::exists(path)) return {{"ok", true}, {"policy", defaults()}};
    QFile file(path); if (!file.open(QIODevice::ReadOnly) || file.size() > 8192) return fail("无法读取维护设置");
    const auto policy = QJsonDocument::fromJson(file.readAll()).object();
    return valid(policy) ? QJsonObject{{"ok", true}, {"policy", policy}} : fail("维护设置字段无效");
}
QJsonObject write(const QString &path, const QJsonObject &policy) {
    if (ScopedScanner::isLinkedPath(path) || !QDir().mkpath(QFileInfo(path).absolutePath())) return fail("维护设置目录不可用");
    QSaveFile file(path); if (!file.open(QIODevice::WriteOnly)) return fail("无法写入维护设置");
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const auto bytes = QJsonDocument(policy).toJson(QJsonDocument::Compact);
    if (file.write(bytes) != bytes.size() || !file.commit()) return fail("维护设置未保存，运行配置保持不变");
    return {{"ok", true}, {"policy", policy}};
}
}
PerceptionMaintenance::PerceptionMaintenance(SoftwareDiscovery *discovery, ResourceMonitor *resources, const QString &storageRoot, QObject *parent)
    : QObject(parent), m_storageRoot(storageRoot.isEmpty() ? QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("MyFolder/AgentService/perception") : storageRoot),
      m_discovery(discovery), m_resources(resources) {
    m_timer.setInterval(2000);
    connect(&m_timer, &QTimer::timeout, this, &PerceptionMaintenance::tick);
    connect(&m_io, &QFutureWatcher<QJsonObject>::finished, this, [this] {
        m_active = false;
        if (m_runningGeneration != m_generation) { if (!m_owner.isEmpty()) load(); return; }
        QJsonObject result; try { result = m_io.result(); } catch (...) { result = fail("维护设置操作异常"); }
        if (!result.value("ok").toBool()) m_error = result.value("error").toString();
        else { m_policy = result.value("policy").toObject(); m_ready = true; m_error.clear(); apply(); }
        emit statusChanged(status());
    });
}
PerceptionMaintenance::~PerceptionMaintenance() { m_timer.stop(); m_io.waitForFinished(); }
void PerceptionMaintenance::clearIdentity() {
    ++m_generation; m_owner.clear(); m_ready = false; m_policy = {}; m_error.clear(); m_timer.stop(); m_resources->stop();
    m_scopedAllowed = false; m_refreshPending = false; m_startAttempted = false;
    emit statusChanged(status());
}
void PerceptionMaintenance::configureIdentity(const QString &server, const QString &deviceId) {
    if (deviceId.isEmpty()) { clearIdentity(); return; }
    const auto owner = QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(QJsonArray{server.trimmed(), deviceId}).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    if (owner == m_owner) return;
    clearIdentity(); m_owner = owner; if (!m_active) load(); emit statusChanged(status());
}
void PerceptionMaintenance::load() {
    m_active = true; m_runningGeneration = m_generation; m_operation = "LOAD";
    const auto path = QDir(m_storageRoot).filePath(m_owner + "/maintenance.json");
    m_io.setFuture(QtConcurrent::run([path] { return read(path); }));
}
bool PerceptionMaintenance::configure(const QJsonObject &policy, QString *error) {
    auto reject = [&](const QString &message) { if (error) *error = message; return false; };
    if (!m_ready || m_active) return reject(tr("维护设置尚未就绪"));
    auto merged = m_policy;
    for (auto it = policy.begin(); it != policy.end(); ++it) { if (!merged.contains(it.key())) return reject(tr("未知维护配置")); merged.insert(it.key(), it.value()); }
    if (!valid(merged)) return reject(tr("资源间隔须为 1～60 秒，重扫间隔须为 5 分钟～24 小时"));
    m_active = true; m_runningGeneration = m_generation; m_operation = "SAVE";
    const auto path = QDir(m_storageRoot).filePath(m_owner + "/maintenance.json");
    m_io.setFuture(QtConcurrent::run([path, merged] { return write(path, merged); })); emit statusChanged(status()); return true;
}
void PerceptionMaintenance::apply() {
    if (m_policy.value("resourcesEnabled").toBool()) m_resources->start(m_policy.value("resourceIntervalMs").toInt()); else m_resources->stop();
    m_elapsed.start(); m_timer.start();
}
void PerceptionMaintenance::setScopedDiscoveryAllowed(bool allowed) {
    if (m_scopedAllowed == allowed) return;
    m_scopedAllowed = allowed;
    m_refreshPending = true;
    // Do not finish an obsolete scoped scan after the key has been removed.
    if (!allowed) m_discovery->cancel();
}
void PerceptionMaintenance::tick() {
    const auto discovery = m_discovery->status();
    if (!m_ready || discovery.value("busy").toBool() || discovery.value("state").toString() == "UNCONFIGURED") return;
    const auto metadata = discovery.value("metadata").toObject();
    const auto configuration = metadata.value("configuration").toObject();
    const bool hasScope = !configuration.value("roots").toArray().isEmpty() || configuration.value("includePathTools").toBool();
    const bool modeChanged = hasScope
        && ((metadata.value("scanSummary").toObject().value("status").toString() == "NOT_RUN") == m_scopedAllowed);
    const bool initial = !discovery.value("observedInSession").toBool()
        && (!m_startAttempted || m_elapsed.elapsed() >= 60000);
    const bool periodic = m_policy.value("discoveryEnabled").toBool() && m_elapsed.elapsed() >= m_policy.value("discoveryIntervalMs").toInt();
    if (!initial && !periodic && !(m_refreshPending && modeChanged)) return;
    QString error;
    m_startAttempted = true;
    m_elapsed.restart();
    m_refreshPending = false;
    if (m_discovery->refresh(configuration, &error, !m_scopedAllowed)) m_error.clear();
    else m_error = error;
    emit statusChanged(status());
}
QJsonObject PerceptionMaintenance::status() const {
    return {{"ready", m_ready}, {"busy", m_active}, {"policy", m_policy}, {"lastError", m_error}};
}
