#include "softwarediscovery.h"
#include "deviceinventory.h"
#include "softwarecatalog.h"
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>

SoftwareDiscovery::SoftwareDiscovery(const QString &storageRoot, QObject *parent)
    : QObject(parent), m_storageRoot(storageRoot.isEmpty() ?
        QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("MyFolder/AgentService/perception") : storageRoot)
{
    connect(&m_watcher, &QFutureWatcher<QJsonObject>::finished, this, [this] {
        m_active = false;
        if (m_generation != m_runningGeneration) {
            if (!m_owner.isEmpty()) restore();
            else { m_state = "UNCONFIGURED"; emit statusChanged(status()); }
            return;
        }
        QJsonObject result;
        try { result = m_watcher.result(); }
        catch (...) { result = {{"ok", false}, {"error", tr("发现任务异常终止")}}; }
        if (m_cancel && m_cancel->load() && !m_loading) m_state = "CANCELLED";
        else if (!result.value("ok").toBool()) {
            m_state = "FAILED"; m_error = result.value("error").toString(tr("软件表操作失败"));
        } else {
            if (!m_loading) m_observedInSession = true;
            m_metadata = result.value("metadata").toObject();
            QList<QJsonObject> ordered;
            const bool registeredOnly = m_metadata.value("scanSummary").toObject().value("status").toString() == "NOT_RUN";
            for (const auto &value : result.value("rows").toArray()) {
                const auto row = value.toObject();
                if (!registeredOnly || row.value("discoveryState").toString() == "REGISTERED") ordered.append(row);
            }
            std::sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) {
                return QString::compare(a.value("name").toString(), b.value("name").toString(), Qt::CaseInsensitive) < 0;
            });
            m_records = {};
            for (const auto &row : ordered) m_records.append(row);
            m_state = m_metadata.isEmpty() ? "IDLE" :
                m_metadata.value("scanSummary").toObject().value("status").toString() == "PARTIAL"
                    || m_metadata.value("inventorySummary").toObject().value("status").toString() == "PARTIAL" ? "PARTIAL" : "READY";
            if (!m_loading) emit inventoryObserved(result.value("inventorySnapshot").toObject());
        }
        m_progress = {}; m_loading = false;
        emit statusChanged(status());
    });
}
SoftwareDiscovery::~SoftwareDiscovery()
{
    if (m_cancel) m_cancel->store(true);
    m_watcher.waitForFinished();
}
QString SoftwareDiscovery::databasePath() const { return QDir(m_storageRoot).filePath(m_owner + "/catalog.sqlite"); }
void SoftwareDiscovery::configureIdentity(const QString &server, const QString &deviceId)
{
    if (deviceId.isEmpty()) { clearIdentity(); return; }
    const auto key = QJsonDocument(QJsonArray{server.trimmed(), deviceId}).toJson(QJsonDocument::Compact);
    const auto owner = QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex());
    if (owner == m_owner) return;
    if (m_cancel) m_cancel->store(true);
    ++m_generation; m_owner = owner; m_observedInSession = false;
    m_records = {}; m_metadata = {}; m_progress = {}; m_error.clear(); m_jobId.clear();
    m_state = "LOADING";
    if (!m_active) restore();
    emit statusChanged(status());
}
void SoftwareDiscovery::clearIdentity()
{
    ++m_generation;
    if (m_cancel) m_cancel->store(true);
    m_owner.clear(); m_records = {}; m_metadata = {}; m_progress = {}; m_observedInSession = false;
    m_error.clear(); m_jobId.clear(); m_state = "UNCONFIGURED";
    emit statusChanged(status());
}
void SoftwareDiscovery::restore()
{
    if (m_owner.isEmpty()) return;
    m_loading = true; m_active = true; m_state = "LOADING"; m_runningGeneration = m_generation;
    m_cancel = std::make_shared<std::atomic_bool>(false);
    const auto path = databasePath();
    m_watcher.setFuture(QtConcurrent::run([path] { return SoftwareCatalog::load(path); }));
}
bool SoftwareDiscovery::refresh(const QJsonObject &configuration, QString *error, bool registeredOnly)
{
    auto reject = [&](const QString &message) { if (error) *error = message; return false; };
    if (m_owner.isEmpty()) return reject(tr("请先配置设备身份"));
    if (m_active) return reject(tr("软件发现任务尚未结束"));
    ScanOptions options;
    if (!ScanOptions::parse(configuration, &options, error)) return false;
    m_cancel = std::make_shared<std::atomic_bool>(false);
    const auto flag = m_cancel;
    m_loading = false; m_error.clear(); m_state = "COLLECTING";
    m_active = true;
    m_progress = {{"stage", "INSTALLED"}};
    m_jobId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_runningGeneration = m_generation;
    const auto generation = m_generation;
    const auto path = databasePath();
    m_watcher.setFuture(QtConcurrent::run([this, generation, flag, path, options, registeredOnly] {
        auto progress = [this, generation](QJsonObject update) {
            update.insert("stage", "SCANNING");
            QMetaObject::invokeMethod(this, [this, generation, update] {
                if (m_generation != generation || m_state != "COLLECTING") return;
                m_progress = update; emit statusChanged(status());
            }, Qt::QueuedConnection);
        };
        const auto inventory = DeviceInventory::collect(flag);
        const auto scan = registeredOnly
            ? QJsonObject{{"status", "NOT_RUN"}, {"configuration", options.toJson()}}
            : ScopedScanner::scan(options, flag, progress);
        if (flag->load()) return QJsonObject{{"ok", false}, {"error", "发现已取消"}};
        auto result = SoftwareCatalog::update(path, inventory, scan, flag);
        if (result.value("ok").toBool()) result.insert("inventorySnapshot", inventory);
        return result;
    }));
    emit statusChanged(status());
    return true;
}
void SoftwareDiscovery::cancel()
{
    if (m_state != "COLLECTING") return;
    m_cancel->store(true); m_state = "CANCELLING"; emit statusChanged(status());
}
QJsonObject SoftwareDiscovery::status() const
{
    return {{"state", m_state}, {"busy", m_state == "LOADING" || m_state == "COLLECTING" || m_state == "CANCELLING"},
        {"jobId", m_jobId}, {"lastError", m_error}, {"progress", m_progress}, {"metadata", m_metadata},
        {"recordCount", m_records.size()}, {"observedInSession", m_observedInSession}, {"revision", m_metadata.value("revision").toInteger()}};
}
QJsonObject SoftwareDiscovery::page(int offset, int limit, const QString &filter) const
{
    QJsonArray rows;
    int matched = 0, bytes = 0;
    bool pageFull = false;
    const auto needle = filter.trimmed().toCaseFolded().left(256);
    const int start = qMax(0, offset), count = qBound(1, limit, 50);
    for (const auto &value : m_records) {
        const auto row = value.toObject();
        if (!needle.isEmpty() && !(row.value("name").toString() + " " + row.value("version").toString() + " "
                + row.value("publisher").toString() + " " + row.value("installLocation").toString()).toCaseFolded().contains(needle)) continue;
        if (matched++ < start) continue;
        if (pageFull || rows.size() >= count) continue;
        const auto size = QJsonDocument(row).toJson(QJsonDocument::Compact).size();
        if (bytes + size > 384 * 1024) { pageFull = true; continue; }
        bytes += size; rows.append(row);
    }
    return {{"rows", rows}, {"offset", start}, {"nextOffset", start + rows.size()}, {"total", matched},
        {"revision", m_metadata.value("revision").toInteger()}};
}
