#include "softwarecatalog.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>
#include <stdexcept>

namespace {
QByteArray encode(const QJsonObject &object) { return QJsonDocument(object).toJson(QJsonDocument::Compact); }
QJsonObject failure(const QString &message) { return {{"ok", false}, {"error", message}}; }
class Connection {
public:
    QString name = "perception-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QSqlDatabase db;
    explicit Connection(const QString &path) {
      try {
        if (QFileInfo(path).isSymLink()) throw std::runtime_error("拒绝链接型软件数据库");
        if (!QDir().mkpath(QFileInfo(path).absolutePath())) throw std::runtime_error("无法创建软件数据库目录");
        db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(path);
        db.setConnectOptions("QSQLITE_BUSY_TIMEOUT=1500");
        if (!db.open()) throw std::runtime_error("无法打开本地软件数据库");
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QSqlQuery query(db);
        if (!query.exec("PRAGMA user_version") || !query.next() || (query.value(0).toInt() != 0 && query.value(0).toInt() != 1))
            throw std::runtime_error("本地软件数据库版本不兼容");
        for (const auto &sql : {"PRAGMA max_page_count=8192",
                "CREATE TABLE IF NOT EXISTS catalog_meta (key TEXT PRIMARY KEY, data TEXT NOT NULL)",
                "CREATE TABLE IF NOT EXISTS software (id TEXT PRIMARY KEY, data TEXT NOT NULL)", "PRAGMA user_version=1"})
            if (!query.exec(sql)) throw std::runtime_error("无法初始化本地软件数据库");
      } catch (...) {
        db.close(); db = QSqlDatabase(); QSqlDatabase::removeDatabase(name); throw;
      }
    }
    ~Connection() { db.close(); db = QSqlDatabase(); QSqlDatabase::removeDatabase(name); }
};
QJsonObject read(Connection &connection) {
    QJsonObject metadata;
    QJsonArray rows;
    QSqlQuery query(connection.db);
    if (!query.exec("SELECT data FROM catalog_meta WHERE key='metadata'")) throw std::runtime_error("读取软件表元信息失败");
    if (query.next()) {
        const auto bytes = query.value(0).toByteArray();
        if (bytes.size() > 256 * 1024) throw std::runtime_error("软件表元信息超出上限");
        metadata = QJsonDocument::fromJson(bytes).object();
        if (metadata.value("schemaVersion").toString() != "1.0") throw std::runtime_error("软件表版本不兼容");
    }
    if (!query.exec("SELECT data FROM software LIMIT 5001")) throw std::runtime_error("读取软件记录失败");
    int bytesTotal = 0;
    while (query.next()) {
        const auto bytes = query.value(0).toByteArray();
        bytesTotal += bytes.size();
        if (rows.size() >= 5000 || bytes.size() > 16384 || bytesTotal > 8 * 1024 * 1024)
            throw std::runtime_error("本地软件表超过读取预算");
        const auto object = QJsonDocument::fromJson(bytes).object();
        if (object.isEmpty() || object.value("softwareId").toString().isEmpty()) throw std::runtime_error("本地软件记录损坏");
        rows.append(object);
    }
    return {{"ok", true}, {"metadata", metadata}, {"rows", rows}};
}
QString normalize(QString text) {
    text = QDir::cleanPath(QDir::fromNativeSeparators(text.trimmed()));
#ifdef Q_OS_WIN
    text = text.toCaseFolded();
#endif
    return text;
}
}

QString SoftwareCatalog::instanceId(const QJsonObject &record)
{
    QString path = record.value("installLocation").toString();
    QString sourceIdentity;
    if (record.value("discoveryState").toString() == "CANDIDATE") {
        path = record.value("entryPath").toString();
        sourceIdentity = "candidate";
    } else if (path.isEmpty()) {
        sourceIdentity = record.value("source").toString().section(':', 0, 0) + "|" + record.value("sourceKey").toString();
    }
    const QJsonArray key{normalize(path), record.value("name").toString().trimmed().toCaseFolded(),
        record.value("version").toString(), record.value("publisher").toString().trimmed().toCaseFolded(),
        record.value("architecture").toString(), sourceIdentity};
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(key).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
}
QJsonObject SoftwareCatalog::load(const QString &databasePath)
{
    try { Connection connection(databasePath); return read(connection); }
    catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
QJsonObject SoftwareCatalog::update(const QString &databasePath, const QJsonObject &inventory,
                                   const QJsonObject &scan, const std::shared_ptr<std::atomic_bool> &cancelled)
{
    try {
        Connection connection(databasePath);
        const auto previous = read(connection);
        const auto oldMetadata = previous.value("metadata").toObject();
        QMap<QString, QJsonObject> old, merged;
        for (const auto &entry : previous.value("rows").toArray()) old.insert(entry.toObject().value("softwareId").toString(), entry.toObject());
        auto add = [&](const QJsonObject &raw, const QString &at) {
            const auto id = instanceId(raw);
            auto row = merged.value(id, raw);
            row.insert("softwareId", id);
            row.insert("firstSeenAt", old.value(id).value("firstSeenAt").toString(at));
            row.insert("lastSeenAt", at);
            row.insert("presence", "OBSERVED");
            QJsonArray evidence = row.value("sourceEvidence").toArray();
            const QJsonObject item{{"source", raw.value("source")}, {"sourceKey", raw.value("sourceKey")}};
            if (!evidence.contains(item) && evidence.size() < 16) evidence.append(item);
            row.insert("sourceEvidence", evidence);
            row.insert("availability", "UNKNOWN");
            merged.insert(id, row);
        };
        for (const auto &entry : inventory.value("software").toArray()) add(entry.toObject(), inventory.value("collectedAt").toString());
        for (const auto &entry : scan.value("candidates").toArray()) add(entry.toObject(), scan.value("collectedAt").toString());
        const bool fullInventory = inventory.value("collection").toObject().value("status").toString() == "READY";
        const bool fullScan = scan.value("status").toString() == "READY";
        const auto scannedRoots = scan.value("roots").toArray();
        QList<QJsonObject> history;
        for (auto it = old.begin(); it != old.end(); ++it) if (!merged.contains(it.key())) history.append(it.value());
        std::sort(history.begin(), history.end(), [](const auto &a, const auto &b) {
            const auto left = a.value("lastSeenAt").toString(), right = b.value("lastSeenAt").toString();
            return left == right ? a.value("softwareId").toString() < b.value("softwareId").toString() : left > right;
        });
        int historical = 0;
        for (auto row : history) {
            if (historical >= 2000 || merged.size() >= 5000) break;
            ++historical;
            const bool missing = row.value("discoveryState").toString() == "REGISTERED" ? fullInventory :
                fullScan && row.value("source").toString() == "SCOPED_SCAN" && scannedRoots.contains(row.value("scanRoot"));
            row.insert("presence", missing ? "MISSING" : "STALE");
            row.insert("availability", missing ? "UNAVAILABLE" : "UNKNOWN");
            merged.insert(row.value("softwareId").toString(), row);
        }
        QJsonObject summary = scan;
        summary.remove("candidates");
        QJsonObject metadata{{"schemaVersion", "1.0"}, {"revision", oldMetadata.value("revision").toInteger() + 1},
            {"collectedAt", inventory.value("collectedAt")}, {"configuration", scan.value("configuration")},
            {"system", inventory.value("system")}, {"inventorySummary", inventory.value("collection")},
            {"scanSummary", summary}, {"retention", QJsonObject{{"historicalRetained", historical}, {"historicalPruned", history.size() - historical},
                {"historicalLimit", 2000}, {"totalLimit", 5000}, {"policy", "RECENT_LAST_SEEN_FIRST"}}}};
        if (cancelled->load()) return failure(QStringLiteral("采集已取消，没有保存新结果"));
        if (!connection.db.transaction()) throw std::runtime_error("无法开始软件表事务");
        QSqlQuery query(connection.db);
        if (!query.exec("DELETE FROM software")) throw std::runtime_error("写入软件表失败");
        query.prepare("INSERT INTO software(id,data) VALUES(?,?)");
        for (auto it = merged.begin(); it != merged.end(); ++it) {
            if (cancelled->load()) { connection.db.rollback(); return failure(QStringLiteral("采集已取消，没有保存新结果")); }
            const auto bytes = encode(it.value());
            if (bytes.size() > 16384) throw std::runtime_error("单条软件证据超出上限");
            query.bindValue(0, it.key()); query.bindValue(1, bytes);
            if (!query.exec()) throw std::runtime_error("保存软件记录失败");
        }
        query.prepare("INSERT OR REPLACE INTO catalog_meta(key,data) VALUES('metadata',?)");
        query.addBindValue(encode(metadata));
        if (!query.exec() || cancelled->load() || !connection.db.commit()) {
            connection.db.rollback(); throw std::runtime_error("保存软件表事务失败或任务已取消");
        }
        return read(connection);
    } catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
