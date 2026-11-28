#include "reportpublisher.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <QtConcurrentRun>

namespace {
constexpr qsizetype SingleFrameBytes = 192 * 1024;
constexpr qsizetype ReportBytes = 24 * 1024 * 1024;
constexpr qsizetype ChunkBytes = 96 * 1024;
constexpr qsizetype CacheBytes = 3 * ReportBytes + 1024 * 1024;
QJsonObject defaults() {
    return {{"schemaVersion", "1.0"}, {"streamId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"revision", 0}, {"ackRevision", 0}, {"policy", QJsonObject{{"enabled", true},
            {"includeSoftwareNames", true}, {"includeNetworkAddresses", false}}}};
}
QJsonObject readState(const QString &path) {
    if (!QFileInfo::exists(path)) return {{"ok", true}, {"document", defaults()}};
    if (QFileInfo(path).isSymLink()) return {{"ok", false}, {"error", "拒绝链接型报告缓存"}};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > CacheBytes) return {{"ok", false}, {"error", "无法读取报告缓存或缓存超限"}};
    const auto document = QJsonDocument::fromJson(file.readAll()).object();
    if (document.value("schemaVersion").toString() != "1.0" || QUuid(document.value("streamId").toString()).isNull()
            || document.value("revision").toInteger(-1) < 0 || document.value("revision").toDouble() > 9007199254740000.0)
        return {{"ok", false}, {"error", "报告缓存版本或序号无效"}};
    return {{"ok", true}, {"document", document}};
}
QJsonObject writeState(const QString &path, const QJsonObject &document) {
    const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
    if (bytes.size() > CacheBytes || QFileInfo(path).isSymLink() || !QDir().mkpath(QFileInfo(path).absolutePath()))
        return {{"ok", false}, {"error", "报告缓存路径无效或超过大小上限"}};
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) return {{"ok", false}, {"error", "无法写入报告缓存"}};
    output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (output.write(bytes) != bytes.size() || !output.commit()) return {{"ok", false}, {"error", "报告缓存未提交，停止发送"}};
    return {{"ok", true}, {"savedPending", document.value("pending").toObject().value("frame").toObject().value("reportId")}};
}
}
ReportPublisher::ReportPublisher(const QString &storageRoot, QObject *parent)
    : QObject(parent), m_storageRoot(storageRoot.isEmpty() ?
        QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("MyFolder/AgentService/perception") : storageRoot) {
    m_interval.setInterval(15000); m_interval.start();
    connect(&m_interval, &QTimer::timeout, this, &ReportPublisher::flush);
    m_retry.setSingleShot(true); m_retry.setInterval(30000);
    connect(&m_retry, &QTimer::timeout, this, [this] { m_inFlight = false; sendPending(); });
    connect(&m_io, &QFutureWatcher<QJsonObject>::finished, this, [this] {
        m_active = false;
        if (m_runningGeneration != m_generation) { if (!m_owner.isEmpty()) load(); return; }
        QJsonObject result;
        try { result = m_io.result(); } catch (...) { result = {{"ok", false}, {"error", "报告缓存操作异常"}}; }
        if (!result.value("ok").toBool()) { m_error = result.value("error").toString(); m_loading = false; emit statusChanged(status()); return; }
        m_error.clear();
        if (m_loading) {
            m_document = result.value("document").toObject(); m_loading = false;
            m_savedPending = m_document.value("pending").toObject().value("frame").toObject().value("reportId").toString();
        } else m_savedPending = result.value("savedPending").toString();
        emit statusChanged(status());
        if (m_saveAgain) { m_saveAgain = false; save(); }
        else sendPending();
    });
}
ReportPublisher::~ReportPublisher() { m_interval.stop(); m_retry.stop(); m_io.waitForFinished(); }
QString ReportPublisher::statePath() const { return QDir(m_storageRoot).filePath(m_owner + "/report-state.json"); }
void ReportPublisher::configureIdentity(const QString &server, const QString &deviceId) {
    if (deviceId.isEmpty()) { clearIdentity(); return; }
    const auto key = QJsonDocument(QJsonArray{server.trimmed(), deviceId}).toJson(QJsonDocument::Compact);
    const auto owner = QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex());
    if (owner == m_owner) return;
    clearIdentity(); m_owner = owner; m_loading = true;
    if (!m_active) load();
    emit statusChanged(status());
}
void ReportPublisher::clearIdentity() {
    ++m_generation; m_owner.clear(); m_document = {}; m_latest = {}; m_savedPending.clear(); m_error.clear();
    m_dirty = false; m_saveAgain = false; m_loading = false; m_forceFull = true; m_inFlight = false; m_retry.stop();
    m_connected = false; m_supported = false; m_chunked = false;
    emit statusChanged(status());
}
void ReportPublisher::load() {
    m_loading = true; m_active = true; m_runningGeneration = m_generation;
    const auto path = statePath(); m_io.setFuture(QtConcurrent::run([path] { return readState(path); }));
}
void ReportPublisher::save() {
    if (m_owner.isEmpty() || m_loading || m_document.isEmpty()) return;
    if (m_active) { m_saveAgain = true; return; }
    m_active = true; m_runningGeneration = m_generation;
    const auto path = statePath(); const auto document = m_document;
    m_io.setFuture(QtConcurrent::run([path, document] { return writeState(path, document); }));
}
QJsonObject ReportPublisher::policy() const {
    return m_document.value("policy").toObject(defaults().value("policy").toObject());
}
bool ReportPublisher::configurePolicy(const QJsonObject &policy, QString *error) {
    if (m_loading || m_owner.isEmpty() || m_document.isEmpty()) { if (error) *error = tr("请等待设备报告缓存就绪"); return false; }
    auto merged = this->policy();
    for (auto it = policy.begin(); it != policy.end(); ++it) {
        if (!QStringList{"enabled", "includeSoftwareNames", "includeNetworkAddresses"}.contains(it.key()) || !it.value().isBool()) {
            if (error) *error = tr("无效的报告共享选项"); return false;
        }
        merged.insert(it.key(), it.value());
    }
    m_document.insert("policy", merged); m_dirty = true; m_forceFull = true; m_inFlight = false; m_retry.stop();
    m_document.remove("pending"); m_savedPending.clear(); save(); emit statusChanged(status()); return true;
}
void ReportPublisher::updateData(const QJsonObject &data) { m_latest = data; m_dirty = true; }
void ReportPublisher::setConnected(bool connected) {
    if (connected == m_connected) return;
    m_connected = connected; m_supported = false; m_chunked = false; m_forceFull = true; m_inFlight = false; m_retry.stop();
    emit statusChanged(status());
}
void ReportPublisher::negotiate(bool supported, bool chunked) { m_supported = supported; m_chunked = chunked; emit statusChanged(status()); if (supported) flush(); }
void ReportPublisher::flush() {
    if (m_owner.isEmpty() || m_loading || m_active || !m_connected || !m_supported || !policy().value("enabled").toBool() || m_latest.isEmpty()) return;
    if (m_forceFull && !m_document.value("pending").toObject().isEmpty()) {
        m_document.remove("pending"); m_savedPending.clear(); m_inFlight = false; m_retry.stop(); m_dirty = true;
    }
    if (!m_document.value("pending").toObject().isEmpty()) { sendPending(); return; }
    if (!m_dirty && !m_forceFull) return;
    const auto baseline = m_document.value("baseline").toObject();
    const bool full = m_forceFull || baseline.isEmpty();
    auto data = m_latest;
    if (!full) {
        auto changed = data.value("modules").toObject();
        const auto previous = baseline.value("modules").toObject();
        for (auto it = previous.begin(); it != previous.end(); ++it) {
            auto left = changed.value(it.key()).toObject(), right = it.value().toObject();
            left.remove("ageMs"); right.remove("ageMs");
            if (left == right) changed.remove(it.key());
        }
        data.insert("modules", changed);
    }
    const auto revision = m_document.value("revision").toInteger() + 1;
    const QJsonObject frame{{"schemaVersion", "1.0"}, {"reportId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"streamId", m_document.value("streamId")}, {"revision", revision}, {"baseRevision", full ? 0 : m_document.value("ackRevision").toInteger()},
        {"mode", full ? "FULL" : "DELTA"}, {"data", data}};
    const auto bytes = QJsonDocument(frame).toJson(QJsonDocument::Compact).size();
    if (bytes > ReportBytes || (!m_chunked && bytes > SingleFrameBytes)) {
        m_error = bytes > ReportBytes ? tr("完整报告超过传输容量") : tr("本报告需要服务端支持分包传输，请更新后端");
        emit statusChanged(status()); return;
    }
    m_document.insert("revision", revision); m_document.insert("pending", QJsonObject{{"frame", frame}, {"fullData", m_latest}});
    m_dirty = false; m_forceFull = false; save();
}
void ReportPublisher::sendPending() {
    const auto frame = m_document.value("pending").toObject().value("frame").toObject();
    if (m_active || m_inFlight || m_forceFull || !m_connected || !m_supported || !policy().value("enabled").toBool()
            || frame.isEmpty() || m_savedPending != frame.value("reportId").toString()) return;
    const auto bytes = QJsonDocument(frame).toJson(QJsonDocument::Compact);
    if (bytes.size() > SingleFrameBytes && !m_chunked) return;
    m_inFlight = true; m_retry.start(bytes.size() > SingleFrameBytes ? 120000 : 30000);
    if (bytes.size() <= SingleFrameBytes) {
        emit sendRequested(frame);
    } else {
        const auto count = (bytes.size() + ChunkBytes - 1) / ChunkBytes;
        for (qsizetype i = 0; i < count && m_connected; ++i) {
            emit chunkRequested(QJsonObject{{"reportId", frame.value("reportId")}, {"index", i}, {"count", count},
                {"data", QString::fromLatin1(bytes.mid(i * ChunkBytes, ChunkBytes).toBase64())}});
        }
    }
    emit statusChanged(status());
}
void ReportPublisher::acknowledge(const QJsonObject &ack) {
    const auto pending = m_document.value("pending").toObject(), frame = pending.value("frame").toObject();
    if (frame.isEmpty() || ack.value("reportId") != frame.value("reportId") || ack.value("streamId") != frame.value("streamId")
            || ack.value("revision") != frame.value("revision")) return;
    m_inFlight = false; m_retry.stop();
    if (ack.value("needFull").toBool()) {
        const auto serverRevision = ack.value("serverRevision").toInteger();
        if (serverRevision >= 0 && serverRevision <= 9007199254740000LL)
            m_document.insert("revision", qMax(m_document.value("revision").toInteger(), serverRevision));
        m_forceFull = true; m_dirty = true;
    }
    else {
        m_document.insert("ackRevision", frame.value("revision")); m_document.insert("baseline", pending.value("fullData"));
    }
    m_document.remove("pending"); m_savedPending.clear(); save(); emit statusChanged(status());
}
QJsonObject ReportPublisher::status() const {
    auto preview = m_latest;
    auto modules = preview.value("modules").toObject();
    // The desktop IPC preview is not the upload.
    for (const auto &key : {"software", "capabilities"}) {
        auto module = modules.value(key).toObject();
        auto data = module.value("data").toObject();
        const auto records = data.value("records").toArray();
        if (records.size() <= 20) continue;
        QJsonArray sample;
        for (int i = 0; i < 20; ++i) sample.append(records.at(i));
        data.insert("records", sample); data.insert("previewOnly", true);
        module.insert("data", data); modules.insert(key, module);
    }
    if (!modules.isEmpty()) preview.insert("modules", modules);
    return {{"configured", !m_owner.isEmpty()}, {"busy", m_active || m_loading}, {"policy", policy()}, {"connected", m_connected},
        {"serverSupported", m_supported}, {"lastError", m_error}, {"revision", m_document.value("revision").toInteger()},
        {"ackRevision", m_document.value("ackRevision").toInteger()}, {"pending", !m_document.value("pending").toObject().isEmpty()},
        {"preview", preview}};
}
