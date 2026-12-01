#include "capabilitystore.h"
#include "../perception/scopedscanner.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QUuid>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace {
constexpr int kAutomaticResearchProofs = 32;
constexpr int kOrdinaryAnalysisProofs = 16;
constexpr int kMaximumAnalysisProfileBytes = 32 * 1024;
constexpr int kMaximumRecordBytes = 16 * 1024;
// The Python worker accepts up to 16 KiB compact UTF-8 for previousExploration.
// Leave headroom for any escaping introduced by the IPC redaction/serialization passes.
constexpr int kMaximumPriorContextBytes = 15 * 1024;
constexpr int kMaximumResearchSources = 12;
constexpr qsizetype kMaximumResearchComponents = 16;
QByteArray encode(const QJsonObject &value) { return QJsonDocument(value).toJson(QJsonDocument::Compact); }
void addOptionalArray(QJsonObject &target, const QString &key, const QJsonArray &items, int limit)
{
    QJsonArray kept;
    auto candidate = target;
    for (const auto &item : items) {
        kept.append(item);
        candidate.insert(key, kept);
        if (encode(candidate).size() > limit) {
            kept.removeLast();
            continue;
        }
        target = candidate;
    }
}
QString hash(const QByteArray &bytes) { return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()); }
QJsonObject failure(const QString &error) { return {{"ok", false}, {"error", error}}; }
class Connection {
public:
    const QString name = "capability-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QSqlDatabase db;
    explicit Connection(const QString &path) {
        try {
            if (ScopedScanner::isLinkedPath(path) || !QDir().mkpath(QFileInfo(path).absolutePath())) throw std::runtime_error("能力数据库路径无效");
            db = QSqlDatabase::addDatabase("QSQLITE", name); db.setDatabaseName(path); db.setConnectOptions("QSQLITE_BUSY_TIMEOUT=1500");
            if (!db.open()) throw std::runtime_error("无法打开能力数据库");
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            QSqlQuery query(db);
            if (!query.exec("PRAGMA user_version") || !query.next() || (query.value(0).toInt() != 0 && query.value(0).toInt() != 1)) throw std::runtime_error("能力数据库版本不兼容");
            for (const auto &sql : {"PRAGMA max_page_count=16384", "CREATE TABLE IF NOT EXISTS cap_meta(key TEXT PRIMARY KEY,data TEXT NOT NULL)",
                    "CREATE TABLE IF NOT EXISTS cap_analysis(software_id TEXT PRIMARY KEY,data TEXT NOT NULL,updated_at TEXT NOT NULL)",
                    "CREATE TABLE IF NOT EXISTS cap_record(id TEXT PRIMARY KEY,software_id TEXT NOT NULL,data TEXT NOT NULL)",
                    "CREATE TABLE IF NOT EXISTS cap_history(id TEXT PRIMARY KEY,capability_id TEXT NOT NULL,software_id TEXT NOT NULL,revision INTEGER NOT NULL,data TEXT NOT NULL,reason TEXT NOT NULL,updated_at TEXT NOT NULL)",
                    "CREATE TABLE IF NOT EXISTS cap_evidence(id TEXT PRIMARY KEY,job_id TEXT NOT NULL,data TEXT NOT NULL,raw_data TEXT,updated_at TEXT NOT NULL)", "PRAGMA user_version=1"})
                if (!query.exec(sql)) throw std::runtime_error("初始化能力数据库失败");
        } catch (...) { db.close(); db = {}; QSqlDatabase::removeDatabase(name); throw; }
    }
    ~Connection() { db.close(); db = {}; QSqlDatabase::removeDatabase(name); }
};
qint64 revision(Connection &connection) {
    QSqlQuery query(connection.db); if (!query.exec("SELECT data FROM cap_meta WHERE key='revision'")) throw std::runtime_error("读取能力表修订失败");
    return query.next() ? query.value(0).toLongLong() : 0;
}
void bump(Connection &connection) {
    const auto next = revision(connection) + 1;
    QSqlQuery query(connection.db); query.prepare("INSERT OR REPLACE INTO cap_meta(key,data) VALUES('revision',?)"); query.addBindValue(next);
    if (!query.exec()) throw std::runtime_error("保存能力表修订失败");
    query.prepare("INSERT OR REPLACE INTO cap_meta(key,data) VALUES('observedAt',?)"); query.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    if (!query.exec()) throw std::runtime_error("保存能力表时间失败");
}
void archive(Connection &connection, const QString &selector, const QString &value, const QString &reason) {
    QSqlQuery query(connection.db); const auto next = revision(connection) + 1;
    query.prepare("INSERT INTO cap_history(id,capability_id,software_id,revision,data,reason,updated_at) SELECT id||':'||?,id,software_id,?,data,?,? FROM cap_record WHERE " + selector + "=?");
    query.addBindValue(next); query.addBindValue(next); query.addBindValue(reason); query.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)); query.addBindValue(value);
    if (!query.exec()) throw std::runtime_error("保存能力历史版本失败");
    if (!query.exec("DELETE FROM cap_history WHERE id NOT IN (SELECT id FROM cap_history ORDER BY revision DESC,id DESC LIMIT 256)")) throw std::runtime_error("维护能力历史预算失败");
}
QJsonObject read(Connection &connection) {
    QJsonArray records, analyses; QSqlQuery query(connection.db);
    if (!query.exec("SELECT data FROM cap_record LIMIT 1001")) throw std::runtime_error("读取能力记录失败");
    while (query.next()) {
        const auto bytes = query.value(0).toByteArray();
        if (records.size() >= 1000 || bytes.size() > kMaximumRecordBytes) throw std::runtime_error("能力记录超过读取预算");
        const auto row = QJsonDocument::fromJson(bytes).object();
        if (row.isEmpty()) throw std::runtime_error("能力记录损坏"); records.append(row);
    }
    if (!query.exec("SELECT data FROM cap_analysis ORDER BY updated_at DESC LIMIT 501")) throw std::runtime_error("读取软件分析失败");
    while (query.next()) {
        const auto bytes = query.value(0).toByteArray();
        if (analyses.size() >= 500 || bytes.size() > kMaximumAnalysisProfileBytes) throw std::runtime_error("软件分析超过读取预算");
        const auto row = QJsonDocument::fromJson(bytes).object(); if (row.isEmpty()) throw std::runtime_error("软件分析损坏"); analyses.append(row);
    }
    if (!query.exec("SELECT data FROM cap_meta WHERE key='observedAt'")) throw std::runtime_error("读取能力表时间失败");
    const auto observedAt = query.next() ? query.value(0).toString() : QString();
    return {{"ok", true}, {"revision", revision(connection)}, {"observedAt", observedAt}, {"records", records}, {"analyses", analyses}};
}
void fields(const QJsonObject &object, const QStringList &allowed) {
    for (auto it = object.begin(); it != object.end(); ++it) if (!allowed.contains(it.key())) throw std::runtime_error("AI 结果含未知字段");
}
QString text(const QJsonObject &object, const QString &key, int maximum, bool required = true) {
    if (!object.contains(key) && !required) return {};
    if (!object.value(key).isString() || object.value(key).toString().size() > maximum || (required && object.value(key).toString().isEmpty())) throw std::runtime_error("AI 文本字段无效或超限");
    return object.value(key).toString();
}
QString modelContextText(QString value, int limit) {
    // Unlike relative structure entries, free-form text can contain literal local paths.
    static const QRegularExpression absolutePath(
        R"((?:\b[A-Za-z]:[\\/]|\\\\|(?<!:)//|(?<![\w./:])/(?!/))[^\r\n"<>，。；、]+)");
    value.replace(absolutePath, QStringLiteral("[本地路径已隐藏]"));
    return value.trimmed().left(limit);
}
bool knownResearchScope(const QString &scope) {
    static const QRegularExpression configuredScope(R"(\Ascan_(?:[1-9]|1[0-6])\z)");
    return QStringList{"software", "program_files", "program_files_x86", "opt", "usr_bin", "usr_local_bin", "usr_share", "usr_lib"}.contains(scope)
        || configuredScope.match(scope).hasMatch();
}
bool usefulRelativePath(const QString &path) {
    return !path.isEmpty() && path != "." && path.size() <= 512 && !QDir::isAbsolutePath(path)
        && !path.contains(':') && !path.contains('\\') && !path.contains(QChar::Null)
        && !path.split('/').contains("..");
}

QJsonObject componentEvidence(const QJsonObject &proof, const QString &id, const QString &componentName, const QString &componentKind) {
    if (!proof.value("ok").toBool()) return {};
    const auto data = proof.value("data").toObject();
    const auto request = proof.value("request").toObject().value("arguments").toObject();
    const auto scope = data.value("scope").toString(request.value("scope").toString("software"));
    if (!knownResearchScope(scope)) return {};
    const auto anchor = [&](const QString &kind, const QString &path = {}) {
        QJsonObject result{{"id", id}, {"kind", kind}, {"scope", scope}};
        if (usefulRelativePath(path)) result.insert("relativePath", path);
        return result;
    };
    const auto target = componentName.toCaseFolded();
    const auto matchesName = [&](const QString &path) {
        if (!usefulRelativePath(path)) return false;
        const auto folded = path.toCaseFolded();
        if (folded == target) return true;
        for (const auto &segment : folded.split('/'))
            if (segment == target || segment.startsWith(target + '.') || segment.startsWith(target + '-')
                || segment.startsWith(target + '_')) return true;
        return false;
    };
    const auto tool = proof.value("tool").toString();
    const auto entryPoint = componentKind == "ENTRY_POINT";
    if (tool == "list_files") {
        const auto parent = data.value("relativeDirectory").toString(request.value("relativePath").toString("."));
        for (const auto &item : data.value("entries").toArray()) {
            const auto entry = item.toObject();
            const auto name = entry.value("name").toString();
            const auto type = entry.value("type").toString();
            if (!usefulRelativePath(name) || name.contains('/') || name.startsWith('.')
                || entry.value("hidden").toBool() || entry.value("symbolicLink").toBool()
                || (type != "FILE" && (type != "DIRECTORY" || entryPoint))) continue;
            const auto relative = parent == "." || parent.isEmpty() ? name : parent + '/' + name;
            if (matchesName(entryPoint ? name : relative)) return anchor("OBSERVED_DIRECTORY_ENTRY", relative);
        }
    } else if (tool == "find_files" && proof.value("code").toString() == "RESEARCH_FILES_FOUND") {
        for (const auto &item : data.value("matches").toArray()) {
            const auto match = item.toObject();
            const auto type = match.value("type").toString();
            const auto relative = match.value("relativePath").toString();
            if ((type != "FILE" && (type != "DIRECTORY" || entryPoint)) || !usefulRelativePath(relative)) continue;
            if (matchesName(entryPoint ? QFileInfo(relative).fileName() : relative)) return anchor("OBSERVED_PATH", relative);
        }
    } else if (tool == "check_files" && proof.value("code").toString() == "RESEARCH_FILES_CHECKED") {
        for (const auto &item : data.value("files").toArray()) {
            const auto file = item.toObject();
            const auto relative = file.value("relativePath").toString();
            if (file.value("state").toString() != "PRESENT" || !usefulRelativePath(relative)) continue;
            if (matchesName(entryPoint ? QFileInfo(relative).fileName() : relative)) return anchor("OBSERVED_FILE", relative);
        }
    } else if (!entryPoint && tool == "read_metadata" && proof.value("code").toString() == "RESEARCH_METADATA_READ"
               && usefulRelativePath(data.value("relativePath").toString())) {
        const auto matchesMetadata = [&](const QJsonObject &metadata) {
            return metadata.value("name").toString().toCaseFolded() == target
                || metadata.value("id").toString().toCaseFolded() == target;
        };
        const auto path = data.value("relativePath").toString();
        if (matchesMetadata(data)) return anchor("MANIFEST_DECLARATION", path);
        for (const auto &key : {"metadata", "package", "plugin", "extension", "model", "environment"})
            if (matchesMetadata(data.value(key).toObject())) return anchor("MANIFEST_DECLARATION", path);
        // A declaration in a component list is a useful lead, unlike the dependency requirements.
        for (const auto &key : {"components", "plugins", "extensions", "models", "environments"})
            for (const auto &item : data.value(key).toArray())
                if (matchesMetadata(item.toObject()) || item.toString().toCaseFolded() == target)
                    return anchor("MANIFEST_DECLARATION", path);
    }
    return {};
}

QJsonArray researchComponents(const QJsonObject &context, const QJsonObject &analysis, const QJsonObject &proofs) {
    static const QRegularExpression evidenceId(R"(\Ae[1-9][0-9]{0,9}\z)");
    static const QRegularExpression url(R"(\b[a-z][a-z0-9+.-]*://)", QRegularExpression::CaseInsensitiveOption);
    const auto safe = [](const QString &value, int limit) {
        return !value.isEmpty() && value.size() <= limit && !value.contains(QChar::Null)
            && modelContextText(value, limit) == value.trimmed() && !url.match(value).hasMatch();
    };
    QJsonArray accepted;
    if (context.value("kind").toString() != "EXPLORE" || !context.value("shareToolOutput").toBool()) return accepted;
    QSet<QString> seen;
    const auto supplied = analysis.value("researchComponents").toArray();
    for (const auto &value : supplied) {
        if (accepted.size() >= kMaximumResearchComponents) break;
        const auto component = value.toObject();
        const auto name = component.value("name").toString().simplified();
        const auto kind = component.value("kind").toString();
        const auto identity = kind + ':' + name.toCaseFolded();
        const auto refs = component.value("evidenceIds").toArray();
        if (!safe(name, 120) || !QStringList{"ENVIRONMENT", "EXTENSION", "MODEL", "COMPONENT", "ENTRY_POINT"}.contains(kind)
            || seen.contains(identity) || refs.isEmpty() || refs.size() > 4) continue;
        QJsonArray localEvidence;
        QSet<QString> seenIds;
        for (const auto &ref : refs) {
            const auto id = ref.toString();
            if (!evidenceId.match(id).hasMatch() || seenIds.contains(id)) continue;
            const auto observation = componentEvidence(proofs.value(id).toObject(), id, name, kind);
            if (observation.isEmpty()) continue;
            localEvidence.append(observation);
            seenIds.insert(id);
        }
        if (localEvidence.isEmpty()) continue;
        QJsonObject fact{{"name", name}, {"kind", kind}, {"evidence", localEvidence}};
        const auto description = component.value("description").toString().trimmed();
        if (safe(description, 240)) fact.insert("description", description);
        accepted.append(fact);
        seen.insert(identity);
    }
    return accepted;
}

QJsonArray structureFromProofs(const QJsonObject &proofs) {
    struct Directory {
        QJsonObject summary;
        QJsonArray entries;
        QSet<QString> names;
        QString cursor;
        bool truncated = false;
    };
    QList<Directory> observations;
    QHash<QString, qsizetype> byPath;
    auto ids = proofs.keys();
    // e10 sorts before e2 as text. Replay pagination in operation order.
    const auto number = [](const QString &key) { return (key.startsWith('e') ? key.mid(1) : key).toInt(); };
    std::stable_sort(ids.begin(), ids.end(), [&](const QString &a, const QString &b) { return number(a) < number(b); });
    for (const auto &id : ids) {
        const auto proof = proofs.value(id).toObject();
        if (!proof.value("ok").toBool() || proof.value("tool").toString() != "list_files") continue;
        const auto args = proof.value("request").toObject().value("arguments").toObject();
        const auto data = proof.value("data").toObject();
        const auto scope = data.value("scope").toString(args.value("scope").toString("software"));
        if (!knownResearchScope(scope)) continue;
        auto relative = QDir::fromNativeSeparators(data.value("relativeDirectory").toString(args.value("relativePath").toString()));
        relative = QDir::cleanPath(relative.isEmpty() ? "." : relative);
        const auto identity = scope + ':' + relative;
        if (relative.size() > 256 || QDir::isAbsolutePath(relative) || relative.contains(':') ||
            relative.split('/').contains("..") || relative.contains('\\')) continue;
        const auto suppliedCursor = args.value("cursor").toString();
        const auto found = byPath.constFind(identity);
        if (found != byPath.cend()) {
            const auto &previous = observations.at(found.value());
            if (suppliedCursor.isEmpty() || previous.cursor != suppliedCursor) continue;
        } else {
            if (observations.size() >= 6 || !suppliedCursor.isEmpty()) continue;
            QJsonObject summary{{"relativeDirectory", relative}};
            if (scope != "software") summary.insert("scope", scope);
            byPath.insert(identity, observations.size());
            observations.append(Directory{summary, {}, {}, {}, false});
        }
        auto &directory = observations[byPath.value(identity)];
        directory.cursor = data.value("nextCursor").toString();
        directory.truncated = directory.truncated || data.value("truncated").toBool();
        for (const auto &item : data.value("entries").toArray()) {
            const auto row = item.toObject();
            const auto name = row.value("name").toString();
            const auto kind = row.value("type").toString();
            if (!usefulRelativePath(name) || name.startsWith('.') || name.contains('/')
                || row.value("hidden").toBool() || row.value("symbolicLink").toBool() || !QStringList{"DIRECTORY", "FILE"}.contains(kind)) continue;
            if (directory.names.contains(name)) continue;
            if (directory.entries.size() >= 16) { directory.truncated = true; break; }
            directory.entries.append(QJsonObject{{"name", name.left(96)}, {"type", kind}});
            directory.names.insert(name);
        }
        if (data.value("hasMore").toBool() && directory.cursor.isEmpty()) directory.truncated = true;
    }
    QJsonArray directories;
    for (const auto &directory : observations) {
        auto dir = directory.summary;
        dir.insert("entries", directory.entries);
        dir.insert("truncated", directory.truncated || !directory.cursor.isEmpty());
        QJsonArray next = directories; next.append(dir);
        if (encode(QJsonObject{{"directories", next}}).size() > 4500) break;
        directories = next;
    }
    return directories;
}
void validate(const QJsonObject &context, const QJsonObject &analysis, const QJsonObject &proofs) {
    fields(context, {"jobId", "softwareId", "kind", "rootPath", "softwareFingerprint", "model", "provider", "shareToolOutput",
                     "catalogRevision", "automatic", "observationVersion", "researchScopeFingerprint"});
    text(context, "researchScopeFingerprint", 64, false);
    if (context.contains("automatic") && !context.value("automatic").isBool()) throw std::runtime_error("自动探索标记无效");
    if (!QStringList{"IDENTIFY", "EXPLORE"}.contains(context.value("kind").toString()) || !context.value("shareToolOutput").isBool()) throw std::runtime_error("分析上下文无效");
    text(context, "model", 128, false); text(context, "provider", 2048, false); text(context, "rootPath", 2048, false);
    fields(analysis, {"description", "identifiedAs", "capabilities", "softwareId", "evidence", "steps", "usage", "researchSources", "researchWarning", "researchComponents"});
    if (analysis.contains("researchWarning") &&
        !QStringList{"WEB_SEARCH_QUERY_INVALID", "WEB_SEARCH_HTTP_ERROR", "WEB_SEARCH_TIMEOUT", "WEB_SEARCH_CONNECTION_FAILED",
                     "WEB_SEARCH_RESPONSE_INVALID", "WEB_SEARCH_NO_EVIDENCE"}.contains(analysis.value("researchWarning").toString()))
        throw std::runtime_error("联网研究状态无效");
    if (analysis.value("softwareId").toString() != context.value("softwareId").toString() || context.value("softwareId").toString().isEmpty()) throw std::runtime_error("AI 结果与软件身份不匹配");
    text(analysis, "description", 8192, false);
    if (!analysis.value("description").isString()) throw std::runtime_error("软件描述缺失");
    if (!analysis.value("identifiedAs").isObject() || !analysis.value("capabilities").isArray() || analysis.value("capabilities").toArray().size() > 32) throw std::runtime_error("AI 能力结果结构无效");
    const auto identity = analysis.value("identifiedAs").toObject();
    fields(identity, {"name", "category", "purpose", "confidence"});
    text(identity, "name", 256, false); text(identity, "purpose", 2048, false);
    if (!QStringList{"SOFTWARE", "PROJECT", "UNKNOWN"}.contains(identity.value("category").toString())
            || !QStringList{"EVIDENCED", "INFERRED", "UNKNOWN"}.contains(identity.value("confidence").toString())) throw std::runtime_error("AI 软件识别状态无效");
    QSet<QString> names;
    for (const auto &value : analysis.value("capabilities").toArray()) {
        if (!value.isObject()) throw std::runtime_error("AI 能力项必须是对象"); const auto row = value.toObject();
        fields(row, {"name", "description", "contains", "inferredPurpose", "evidenceIds", "confidence", "availability", "probeEvidenceId"});
        const auto probeId = text(row, "probeEvidenceId", 16, false);
        if (!probeId.isEmpty() && (!context.value("shareToolOutput").toBool() || !proofs.value(probeId).toObject().value("ok").toBool()
            || !proofs.value(probeId).toObject().value("request").isObject())) throw std::runtime_error("复查方案没有对应的成功工具证据");
        const auto name = text(row, "name", 256); text(row, "description", 4096, false); text(row, "inferredPurpose", 2048, false);
        if (names.contains(name.toCaseFolded())) throw std::runtime_error("AI 返回重复能力名称"); names.insert(name.toCaseFolded());
        if (row.value("availability").toString() != "UNKNOWN" || !QStringList{"EVIDENCED", "INFERRED"}.contains(row.value("confidence").toString())) throw std::runtime_error("AI 不得自行声明能力已验证可用");
        if (!row.value("evidenceIds").isArray() || row.value("evidenceIds").toArray().size() > 16 || !row.value("contains").isArray() || row.value("contains").toArray().size() > 64) throw std::runtime_error("能力证据或内部结构数量超限");
        bool successfulProof = false;
        for (const auto &id : row.value("evidenceIds").toArray()) {
            if (!id.isString() || !proofs.contains(id.toString())) throw std::runtime_error("能力引用了本地执行层不存在的证据");
            successfulProof = successfulProof || proofs.value(id.toString()).toObject().value("ok").toBool();
        }
        for (const auto &item : row.value("contains").toArray()) if (!item.isString() || item.toString().size() > 512) throw std::runtime_error("能力内部结构字段无效");
        if (row.value("confidence").toString() == "EVIDENCED" && (!successfulProof || !context.value("shareToolOutput").toBool())) throw std::runtime_error("能力缺少获共享授权的成功执行证据");
    }
}
QJsonArray checkedResearchPaths(const QJsonObject &proofs) {
    QJsonArray files; QSet<QString> seen;
    for (int i = 1; i <= kAutomaticResearchProofs; ++i) {
        const auto proof = proofs.value(QString("e%1").arg(i)).toObject();
        if (!proof.value("ok").toBool() || proof.value("tool").toString() != "check_files"
            || proof.value("code").toString() != "RESEARCH_FILES_CHECKED") continue;
        for (const auto &value : proof.value("localVerifiedPaths").toArray()) {
            const auto path = QDir::fromNativeSeparators(value.toString());
            if (path.size() > 1024 || path.startsWith("//") || !QDir::isAbsolutePath(path) || path.contains(QChar::Null)) continue;
            const auto key = QDir::cleanPath(path);
#ifdef Q_OS_WIN
            const auto identity = key.toCaseFolded();
#else
            const auto identity = key;
#endif
            if (seen.contains(identity)) continue;
            const QFileInfo file(key);
            if (!file.isFile() || ScopedScanner::isLinkedPath(key)) continue;
            QJsonArray next = files; next.append(key);
            if (files.size() >= 8 || encode(QJsonObject{{"paths", next}}).size() > 3500) return files;
            files = next; seen.insert(identity);
        }
    }
    return files;
}
QJsonArray relativeResearchObservations(const QJsonObject &proofs) {
    QJsonArray files; QSet<QString> seen;
    for (int i = 1; i <= kAutomaticResearchProofs; ++i) {
        const auto proof = proofs.value(QString("e%1").arg(i)).toObject();
        if (!proof.value("ok").toBool() || proof.value("tool").toString() != "check_files"
            || proof.value("code").toString() != "RESEARCH_FILES_CHECKED") continue;
        const auto data = proof.value("data").toObject();
        const auto scope = data.value("scope").toString();
        if (!knownResearchScope(scope)) continue;
        for (const auto &value : data.value("files").toArray()) {
            const auto fact = value.toObject();
            const auto rel = fact.value("relativePath").toString();
            if (fact.value("state").toString() != "PRESENT" || rel.isEmpty() || rel.size() > 256
                || QDir::isAbsolutePath(rel) || rel.contains(':') || rel.contains('\\') || rel.split('/').contains("..")) continue;
            const auto key = scope + ':' + rel;
            if (seen.contains(key)) continue;
            QJsonObject summary{{"scope", scope}, {"relativePath", rel}};
            const auto size = fact.value("size");
            if (size.isDouble() && size.toDouble() >= 0) summary.insert("size", size);
            for (const auto &key : {"headerState", "architecture", "fileVersion", "binaryFormat", "binaryKind"}) {
                const auto field = fact.value(key).toString();
                if (!field.isEmpty()) summary.insert(key, modelContextText(field, 96));
            }
            QJsonArray next = files;
            next.append(summary);
            if (files.size() >= 8 || encode(QJsonObject{{"files", next}}).size() > 1800) return files;
            files = next; seen.insert(key);
        }
    }
    return files;
}
QJsonArray foundResearchObservations(const QJsonObject &proofs) {
    QJsonArray matches; QSet<QString> seen;
    for (int i = 1; i <= kAutomaticResearchProofs; ++i) {
        const auto proof = proofs.value(QString("e%1").arg(i)).toObject();
        if (!proof.value("ok").toBool() || proof.value("tool").toString() != "find_files"
            || proof.value("code").toString() != "RESEARCH_FILES_FOUND") continue;
        const auto data = proof.value("data").toObject();
        const auto scope = data.value("scope").toString();
        if (!knownResearchScope(scope)) continue;
        for (const auto &value : data.value("matches").toArray()) {
            const auto item = value.toObject();
            const auto path = item.value("relativePath").toString();
            const auto type = item.value("type").toString();
            if (path.isEmpty() || path.size() > 256 || QDir::isAbsolutePath(path) || path.contains(':')
                || path.contains('\\') || path.contains(QChar::Null) || path.split('/').contains("..")
                || (type != "FILE" && type != "DIRECTORY")) continue;
            const auto key = scope + ':' + path;
            if (seen.contains(key)) continue;
            QJsonArray next = matches;
            next.append(QJsonObject{{"scope", scope}, {"relativePath", path}, {"type", type}});
            if (matches.size() >= 12 || encode(QJsonObject{{"matches", next}}).size() > 2500) return matches;
            matches = next; seen.insert(key);
        }
    }
    return matches;
}
QJsonArray manifestObservations(const QJsonObject &proofs) {
    QJsonArray observed;
    for (int i = 1; i <= kAutomaticResearchProofs; ++i) {
        const auto proof = proofs.value(QString("e%1").arg(i)).toObject();
        if (!proof.value("ok").toBool() || proof.value("tool").toString() != "read_metadata"
            || proof.value("code").toString() != "RESEARCH_METADATA_READ") continue;
        // Only the Qt-projected fields are present here. Never use the request
        // or a local absolute path as historical model context.
        auto data = proof.value("data").toObject();
        data.remove("relativePath");
        const auto scope = data.value("scope").toString();
        if (!knownResearchScope(scope)) continue;
        QJsonArray next = observed; next.append(data);
        if (encode(QJsonObject{{"manifests", next}}).size() > 4096 || observed.size() >= 8) break;
        observed = std::move(next);
    }
    return observed;
}
QJsonArray researchSources(const QJsonObject &analysis) {
    const auto sources = analysis.value("researchSources");
    if (!sources.isArray()) return {};
    static const QRegularExpression sourceId(R"(\Aw(?:[1-9]|1[0-2])\z)");
    static const QRegularExpression embeddedCredentials(R"(\Ahttps://[^/?#]*@)", QRegularExpression::CaseInsensitiveOption);
    QSet<QString> ids; QJsonArray verified;
    for (const auto &value : sources.toArray()) {
        if (verified.size() >= kMaximumResearchSources) break;
        if (!value.isObject()) continue;
        const auto item = value.toObject();
        if (item.size() != 3) continue;
        const auto id = item.value("id").toString(), title = item.value("title").toString().trimmed(),
                   address = item.value("url").toString();
        if (!sourceId.match(id).hasMatch() || ids.contains(id) || title.isEmpty() || title.size() > 160
            || address.size() > 640 || embeddedCredentials.match(address).hasMatch()
            || std::any_of(title.cbegin(), title.cend(), [](QChar ch) {
                   return ch.category() == QChar::Other_Control || ch.category() == QChar::Other_Format;
               })) continue;
        const QUrl url(address, QUrl::StrictMode);
        if (!url.isValid() || url.scheme() != "https" || url.host().isEmpty() || !url.userInfo().isEmpty()
            || url.port() == 0) continue;
        const auto encoded = url.toEncoded();
        if (encoded.size() > 640) continue;
        ids.insert(id);
        verified.append(QJsonObject{{"id", id}, {"title", title}, {"url", QString::fromLatin1(encoded)}});
    }
    return verified;
}
}
QString CapabilityStore::softwareFingerprint(const QJsonObject &software) {
    QJsonObject data;
    for (const auto &key : {"softwareId", "name", "version", "installLocation", "entryPath", "architecture", "sizeBytes", "modifiedAt", "presence"})
        if (software.contains(key)) data.insert(key, software.value(key));
    return hash(encode(data));
}
QJsonObject CapabilityStore::previousExploration(const QString &path, const QJsonObject &catalog, const QJsonObject &software) {
    const auto id = software.value("softwareId").toString();
    if (id.isEmpty() || software.value("presence").toString() == "MISSING") return {};
    const auto fingerprint = softwareFingerprint(software);
    QJsonObject profile;
    for (const auto &value : catalog.value("analyses").toArray()) {
        const auto candidate = value.toObject();
        if (candidate.value("softwareId").toString() == id && candidate.value("softwareFingerprint").toString() == fingerprint) {
            profile = candidate;
            break;
        }
    }
    if (profile.isEmpty()) return {};
    const auto job = profile.value("jobId").toString();
    if (QUuid(job).isNull()) return {};
    const bool explored = profile.value("kind").toString() == "EXPLORE";
    QJsonObject context{{"kind", profile.value("kind")},
        {"observedAt", profile.value("completedAt")}, {"description", modelContextText(profile.value("description").toString(), 1200)},
        {"observedStructure", QJsonArray{}}, {"capabilities", QJsonArray{}}};
    // Old releases could copy a previous lane's local evidence into an IDENTIFY result.
    // Never feed that local evidence back to the verification agent.
    if (explored) {
        addOptionalArray(context, "verifiedFiles", profile.value("verifiedFileObservations").toArray(), kMaximumPriorContextBytes);
        addOptionalArray(context, "components", profile.value("researchComponents").toArray(), kMaximumPriorContextBytes);
        addOptionalArray(context, "observedMetadata", profile.value("manifestObservations").toArray(), kMaximumPriorContextBytes);
        addOptionalArray(context, "foundFiles", profile.value("foundFileObservations").toArray(), kMaximumPriorContextBytes);
    }
    QJsonArray capabilities;
    for (const auto &value : catalog.value("records").toArray()) {
        const auto row = value.toObject();
        if (row.value("softwareId").toString() != id || row.value("softwareFingerprint").toString() != fingerprint ||
            row.value("jobId").toString() != job) continue;
        QJsonArray components;
        for (const auto &piece : row.value("contains").toArray()) {
            const auto part = modelContextText(piece.toString(), 96);
            if (!part.isEmpty()) components.append(part);
            if (components.size() >= 8) break;
        }
        const auto description = modelContextText(row.value("description").toString(), 680);
        QJsonObject compact{{"name", modelContextText(row.value("name").toString(), 120)},
            {"contains", components}, {"confidence", row.value("confidence")}};
        if (description != context.value("description").toString()) compact.insert("description", description);
        const auto purpose = modelContextText(row.value("inferredPurpose").toString(), 240);
        if (!purpose.isEmpty()) compact.insert("inferredPurpose", purpose);
        QJsonArray next = capabilities; next.append(compact);
        if (encode(QJsonObject{{"items", next}}).size() > 4500) break;
        capabilities = next;
        if (capabilities.size() >= 8) break;
    }
    addOptionalArray(context, "capabilities", capabilities, kMaximumPriorContextBytes);
    if (!explored) return context;
    auto directories = profile.value("directoryObservations").toArray();
    // Upgrade existing catalogs without re-running the original exploration.
    if (!profile.contains("directoryObservations") && profile.value("shareToolOutput").toBool() &&
        profile.value("kind").toString() == "EXPLORE") {
        try {
            Connection connection(path);
            QSqlQuery query(connection.db);
            query.prepare("SELECT raw_data FROM cap_evidence WHERE job_id=? AND raw_data IS NOT NULL ORDER BY id LIMIT 16");
            query.addBindValue(job);
            QJsonObject proofs;
            if (query.exec()) while (query.next())
                proofs.insert(QString::number(proofs.size()), QJsonDocument::fromJson(query.value(0).toByteArray()).object());
            directories = structureFromProofs(proofs);
        } catch (const std::exception &) {
            // The capability prose is still useful when the older raw evidence has aged out.
        }
    }
    addOptionalArray(context, "observedStructure", directories, kMaximumPriorContextBytes);
    return context;
}
QJsonObject CapabilityStore::load(const QString &path) {
    try { Connection connection(path); return read(connection); }
    catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
QJsonObject CapabilityStore::resetWithBackup(const QString &path, const QString &resetId) {
    try {
        if (QUuid(resetId).isNull() || QUuid(resetId).toString(QUuid::WithoutBraces) != resetId)
            throw std::runtime_error("能力表重建标识无效");
        Connection connection(path);
        QSqlQuery query(connection.db);
        if (!query.exec("SELECT data FROM cap_meta WHERE key='resetId'")) throw std::runtime_error("读取重建标识失败");
        const bool done = query.next() && query.value(0).toString() == resetId;
        query.finish();
        if (done) return read(connection);
        const auto backup = QFileInfo(path).dir().filePath("capabilities-before-" + resetId + ".sqlite");
        if (QFileInfo::exists(backup) || ScopedScanner::isLinkedPath(backup))
            throw std::runtime_error("重建备份已存在，未覆盖或清空现有能力表");
        if (!query.prepare("VACUUM INTO ?")) throw std::runtime_error("无法创建能力表备份");
        query.addBindValue(backup);
        if (!query.exec() || QFileInfo(backup).size() <= 0) throw std::runtime_error("能力表备份失败，没有清空现有数据");
        query.finish();
        QFile::setPermissions(backup, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (!connection.db.transaction()) throw std::runtime_error("无法开始重建事务");
        for (const auto &sql : {"DELETE FROM cap_record", "DELETE FROM cap_analysis", "DELETE FROM cap_history", "DELETE FROM cap_evidence"}) {
            if (!query.exec(sql)) { connection.db.rollback(); throw std::runtime_error("清空能力表失败"); }
        }
        query.prepare("INSERT OR REPLACE INTO cap_meta(key,data) VALUES('resetId',?)");
        query.addBindValue(resetId);
        if (!query.exec()) { connection.db.rollback(); throw std::runtime_error("无法记录重建"); }
        bump(connection);
        if (!connection.db.commit()) throw std::runtime_error("重建事务提交失败");
        return read(connection);
    } catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
QJsonObject CapabilityStore::saveAnalysis(const QString &path, const QJsonObject &context, const QJsonObject &analysis,
                                         const QJsonObject &receivedProofs, const std::shared_ptr<std::atomic_bool> &cancelled) {
    try {
        const bool explored = context.value("kind").toString() == "EXPLORE";
        const QJsonObject proofs = explored ? receivedProofs : QJsonObject{};
        validate(context, analysis, proofs);
        const auto jobId = context.value("jobId").toString(), softwareId = context.value("softwareId").toString();
        const bool automaticResearch = context.value("automatic").toBool() && context.value("kind").toString() == "EXPLORE";
        if (QUuid(jobId).isNull() || proofs.size() > (automaticResearch ? kAutomaticResearchProofs : kOrdinaryAnalysisProofs))
            throw std::runtime_error("分析任务或证据数量无效");
        const auto at = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        // A malformed optional public reference must not discard the local report and its proof.
        const auto sources = researchSources(analysis);
        const auto keyPaths = checkedResearchPaths(proofs);
        if (!sources.isEmpty() && keyPaths.isEmpty() && analysis.value("description").toString().trimmed().isEmpty())
            throw std::runtime_error("没有可保存的软件报告证据");
        QJsonObject profile = context; profile.insert("description", analysis.value("description")); profile.insert("identifiedAs", analysis.value("identifiedAs"));
        profile.insert("completedAt", at); profile.insert("status", "DESCRIBED");
        profile.insert("usage", analysis.value("usage")); profile.insert("steps", analysis.value("steps"));
        profile.insert("directoryObservations", context.value("shareToolOutput").toBool() ? structureFromProofs(proofs) : QJsonArray{});
        if (context.value("shareToolOutput").toBool()) {
            const auto manifests = manifestObservations(proofs);
            if (!manifests.isEmpty()) profile.insert("manifestObservations", manifests);
        }
        if (analysis.contains("researchWarning")) profile.insert("researchWarning", analysis.value("researchWarning"));
        if (!keyPaths.isEmpty()) {
            profile.insert("keyFilePaths", keyPaths);
            profile.insert("verifiedFileObservations", relativeResearchObservations(proofs));
        }
        QJsonArray components;
        for (const auto &component : researchComponents(context, analysis, proofs)) {
            auto next = components;
            next.append(component);
            auto expanded = profile;
            expanded.insert("researchComponents", next);
            if (encode(expanded).size() > kMaximumAnalysisProfileBytes) break;
            components = std::move(next);
            profile = std::move(expanded);
        }
        if (context.value("shareToolOutput").toBool()) {
            const auto files = foundResearchObservations(proofs);
            if (!files.isEmpty()) {
                auto expanded = profile;
                expanded.insert("foundFileObservations", files);
                if (encode(expanded).size() <= kMaximumAnalysisProfileBytes) profile = std::move(expanded);
            }
        }
        addOptionalArray(profile, "researchSources", sources, kMaximumAnalysisProfileBytes);
        if (encode(profile).size() > kMaximumAnalysisProfileBytes) throw std::runtime_error("软件分析摘要超过保存上限");
        Connection connection(path); if (!connection.db.transaction()) throw std::runtime_error("无法开始能力表事务");
        QSqlQuery query(connection.db);
        query.prepare("INSERT OR REPLACE INTO cap_analysis(software_id,data,updated_at) VALUES(?,?,?)");
        query.addBindValue(softwareId); query.addBindValue(encode(profile)); query.addBindValue(at);
        if (!query.exec()) throw std::runtime_error("保存软件分析失败");
        for (auto it = proofs.begin(); it != proofs.end(); ++it) {
            const auto proof = it.value().toObject(); const auto bytes = encode(proof);
            if (bytes.size() > 160 * 1024) throw std::runtime_error("执行证据超过大小上限");
            const QJsonObject descriptor{{"id", jobId + ":" + it.key()}, {"jobId", jobId}, {"evidenceId", it.key()},
                {"taskId", proof.value("taskId")}, {"tool", proof.value("tool")}, {"ok", proof.value("ok")},
                {"code", proof.value("code")}, {"sha256", hash(bytes)}, {"completedAt", at}};
            query.prepare("INSERT OR REPLACE INTO cap_evidence(id,job_id,data,raw_data,updated_at) VALUES(?,?,?,?,?)");
            query.addBindValue(jobId + ":" + it.key()); query.addBindValue(jobId); query.addBindValue(encode(descriptor)); query.addBindValue(bytes); query.addBindValue(at);
            if (!query.exec()) throw std::runtime_error("保存执行证据失败");
        }
        if (explored || context.value("automatic").toBool()) {
            archive(connection, "software_id", softwareId, "REEXPLORED");
            query.prepare("DELETE FROM cap_record WHERE software_id=?"); query.addBindValue(softwareId); if (!query.exec()) throw std::runtime_error("更新能力表失败");
            auto capabilities = analysis.value("capabilities").toArray();
            if (!explored && capabilities.isEmpty() && !analysis.value("description").toString().trimmed().isEmpty()) {
                const auto identity = analysis.value("identifiedAs").toObject();
                const auto name = identity.value("name").toString().trimmed();
                capabilities.append(QJsonObject{{"name", name.isEmpty() ? QStringLiteral("软件用途") : name},
                    {"description", analysis.value("description").toString().left(4096)},
                    {"inferredPurpose", identity.value("purpose").toString()}, {"contains", QJsonArray()},
                    {"confidence", "INFERRED"}, {"evidenceIds", QJsonArray()}});
            }
            for (const auto &value : capabilities) {
                auto row = value.toObject(); const auto id = hash(softwareId.toUtf8() + '\0' + row.value("name").toString().toCaseFolded().toUtf8());
                QJsonArray refs; for (const auto &proofId : row.value("evidenceIds").toArray()) refs.append(jobId + ":" + proofId.toString());
                row.remove("evidenceIds"); row.insert("evidenceRefs", refs); row.insert("id", id); row.insert("softwareId", softwareId);
                const auto probeId = row.take("probeEvidenceId").toString();
                if (!probeId.isEmpty()) {
                    row.insert("probeSpec", proofs.value(probeId).toObject().value("request"));
                    row.insert("probeApproved", false);
                }
                row.insert("jobId", jobId); row.insert("describedAt", at); row.insert("availability", "UNKNOWN"); row.insert("availabilityReason", "NOT_CHECKED");
                row.insert("softwareFingerprint", context.value("softwareFingerprint")); row.insert("rootPath", context.value("rootPath"));
                if (analysis.contains("researchWarning")) row.insert("researchWarning", analysis.value("researchWarning"));
                addOptionalArray(row, "keyFilePaths", keyPaths, kMaximumRecordBytes);
                addOptionalArray(row, "researchSources", sources, kMaximumRecordBytes);
                if (encode(row).size() > kMaximumRecordBytes) throw std::runtime_error("单条能力描述超过保存上限");
                query.prepare("INSERT INTO cap_record(id,software_id,data) VALUES(?,?,?)"); query.addBindValue(id); query.addBindValue(softwareId); query.addBindValue(encode(row));
                if (!query.exec()) throw std::runtime_error("保存能力描述失败");
            }
        }
        for (const auto &sql : {"UPDATE cap_evidence SET raw_data=NULL WHERE id NOT IN (SELECT id FROM cap_evidence ORDER BY updated_at DESC,id DESC LIMIT 128)",
                "DELETE FROM cap_evidence WHERE id NOT IN (SELECT id FROM cap_evidence ORDER BY updated_at DESC,id DESC LIMIT 2048)"})
            if (!query.exec(sql)) throw std::runtime_error("维护证据缓存失败");
        read(connection); // Enforces record-count/size limits before commit.
        if (cancelled->load()) { connection.db.rollback(); return failure(QStringLiteral("分析已取消，没有保存新结果")); }
        bump(connection);
        if (!connection.db.commit()) throw std::runtime_error("提交能力表失败");
        return read(connection);
    } catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
QJsonObject CapabilityStore::evidence(const QString &path, const QString &id) {
    try {
        if (id.size() > 128 || id.isEmpty()) throw std::runtime_error("证据标识无效");
        Connection connection(path); QSqlQuery query(connection.db);
        query.prepare("SELECT data,raw_data FROM cap_evidence WHERE id=?"); query.addBindValue(id);
        if (!query.exec() || !query.next()) return {{"ok", true}, {"state", "EXPIRED"}, {"id", id}};
        const auto descriptor = QJsonDocument::fromJson(query.value(0).toByteArray()).object();
        const auto raw = query.value(1).toByteArray();
        return {{"ok", true}, {"state", raw.isEmpty() ? "ARCHIVED" : "RETAINED"}, {"descriptor", descriptor},
            {"proof", raw.isEmpty() ? QJsonObject() : QJsonDocument::fromJson(raw).object()}};
    } catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
QJsonObject CapabilityStore::updateAvailability(const QString &path, const QString &id, const QJsonObject &update) {
    try {
        if (!QStringList{"AVAILABLE", "UNAVAILABLE", "UNKNOWN", "STALE"}.contains(update.value("availability").toString())) throw std::runtime_error("能力可用性状态无效");
        Connection connection(path); if (!connection.db.transaction()) throw std::runtime_error("无法开始能力状态事务");
        QSqlQuery query(connection.db); query.prepare("SELECT data FROM cap_record WHERE id=?"); query.addBindValue(id);
        if (!query.exec() || !query.next()) throw std::runtime_error("能力记录不存在");
        auto row = QJsonDocument::fromJson(query.value(0).toByteArray()).object();
        query.finish(); archive(connection, "id", id, "RECHECKED");
        for (const auto &key : {"availability", "availabilityReason", "checkedAt", "probeSpec", "probeApproved", "lastProbeEvidence"})
            if (update.contains(key)) row.insert(key, update.value(key));
        if (encode(row).size() > 16 * 1024) throw std::runtime_error("能力探测方案过大");
        query.prepare("UPDATE cap_record SET data=? WHERE id=?"); query.addBindValue(encode(row)); query.addBindValue(id);
        if (!query.exec()) throw std::runtime_error("保存能力状态失败");
        bump(connection); if (!connection.db.commit()) throw std::runtime_error("提交能力状态失败"); return read(connection);
    } catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
QJsonObject CapabilityStore::saveProgramAvailability(const QString &path, const QString &softwareId, const QString &fingerprint,
                                                     const QJsonObject &proofs, const std::shared_ptr<std::atomic_bool> &cancelled,
                                                     const QString &assessment) {
    try {
        QString state = "UNKNOWN", reason = "AI_NO_RUN_REQUESTED";
        int priority = 0;
        int toolAttempts = 0, toolResults = 0;
        bool invalidRequest = false;
        bool fileMode = false, fileIssue = false, filePresent = false, fileCandidateUnconfirmed = false;
        bool fileBlocked = false, directoryUnavailable = false, noRecordedPath = false;
        for (auto it = proofs.begin(); it != proofs.end(); ++it) {
            const auto event = it.value().toObject();
            const auto tool = event.value("tool").toString();
            const auto data = event.value("data").toObject();
            const auto code = event.value("code").toString();
            invalidRequest |= tool == "worker_protocol" && code == "MODEL_TOOL_REQUEST_INVALID";
            if (it.key().startsWith('e') && QStringList{"list_files", "check_files", "run_program"}.contains(tool)) {
                ++toolAttempts;
                if (event.value("ok").toBool()) ++toolResults;
            }
            if (tool == "check_files" || code == "HEALTH_FILES_ONLY" || code == "HEALTH_GUI_EXECUTABLE") {
                fileMode = true;
                fileBlocked |= code == "HEALTH_FILE_BLOCKED";
                directoryUnavailable |= code == "HEALTH_DIRECTORY_UNAVAILABLE";
                noRecordedPath |= code == "HEALTH_NO_RECORDED_PATH";
                for (const auto &file : data.value("files").toArray()) {
                    const auto fact = file.toObject();
                    const auto fileState = fact.value("state").toString();
                    if (fileState == "PRESENT") filePresent = true;
                    else if (!fileState.isEmpty()) {
                        if (fact.value("registered").toBool() || fact.value("previouslyObserved").toBool()) fileIssue = true;
                        else fileCandidateUnconfirmed = true;
                    }
                }
                continue;
            }
            if (tool != "run_program") continue;
            if (!event.value("taskId").toString().isEmpty() && event.value("ok").toBool() && data.value("exitCode").isDouble() && data.value("exitCode").toInt() == 0
                && data.value("producedOutput").toBool()) {
                state = "AVAILABLE"; reason = "AI_RUN_PASSED"; priority = 10; continue;
            }
            const auto score = code == "PROCESS_CRASHED" ? 7 : code == "PROCESS_TIMEOUT" ? 6 :
                code == "PROCESS_EXIT_NONZERO" ? 5 : code == "PROCESS_START_FAILED" ? 4 :
                event.value("ok").toBool() ? 3 : code == "HEALTH_PROGRAM_UNRESOLVED" ? 2 : 1;
            if (score > priority) {
                priority = score;
                state = score == 7 ? "UNAVAILABLE" : "UNKNOWN";
                reason = score == 7 ? "AI_RUN_CRASHED" : score == 6 ? "AI_RUN_TIMEOUT" : score == 5 ? "AI_RUN_NONZERO" :
                    score == 4 ? "AI_RUN_START_FAILED" : score == 3 ? "AI_RUN_NO_OUTPUT" :
                    score == 2 ? "AI_PROGRAM_NOT_FOUND" : "AI_RUN_REJECTED";
            }
        }
        if (fileMode && priority < 3) {
            state = "UNKNOWN"; // File checks never establish runtime availability.
            reason = fileIssue ? "AI_FILES_ISSUES" : filePresent ? "AI_FILES_PRESENT" :
                fileCandidateUnconfirmed ? "AI_FILE_CANDIDATES_UNCONFIRMED" :
                fileBlocked ? "AI_FILES_PATH_BLOCKED" : directoryUnavailable ? "AI_FILES_DIRECTORY_UNAVAILABLE" :
                noRecordedPath ? "AI_FILES_NO_RECORDED_PATH" : "AI_FILES_NO_KEY_FILES";
        }
        if (invalidRequest) { state = "UNKNOWN"; reason = "AI_TOOL_REQUEST_INVALID"; }
        if (cancelled && cancelled->load()) throw std::runtime_error("可用性检测已取消");
        Connection connection(path);
        if (!connection.db.transaction()) throw std::runtime_error("无法开始可用性事务");
        QSqlQuery query(connection.db);
        query.prepare("SELECT id,data FROM cap_record WHERE software_id=?");
        query.addBindValue(softwareId);
        if (!query.exec()) throw std::runtime_error("无法读取能力记录");
        QList<QPair<QString, QByteArray>> updates;
        const auto checkedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        while (query.next()) {
            auto row = QJsonDocument::fromJson(query.value(1).toByteArray()).object();
            if (row.value("softwareFingerprint").toString() != fingerprint) continue;
            row.insert("availability", state); row.insert("availabilityReason", reason); row.insert("checkedAt", checkedAt);
            row.remove("healthAssessment");
            row.insert("healthToolAttempts", toolAttempts);
            row.insert("healthToolResults", toolResults);
            if (!assessment.trimmed().isEmpty())
                row.insert("healthAssessment", modelContextText(assessment, 560));
            row.insert("availabilityPolicyVersion", AvailabilityPolicyVersion);
            if (encode(row).size() > 16 * 1024) row.remove("healthAssessment");
            updates.append({query.value(0).toString(), encode(row)});
        }
        query.finish();
        if (!query.prepare("UPDATE cap_record SET data=? WHERE id=?")) throw std::runtime_error("无法准备可用性更新");
        for (const auto &update : updates) {
            if (cancelled && cancelled->load()) throw std::runtime_error("可用性检测已取消");
            query.bindValue(0, update.second); query.bindValue(1, update.first);
            if (!query.exec()) throw std::runtime_error("无法保存软件可用性");
        }
        if (!updates.isEmpty()) bump(connection);
        if (!connection.db.commit()) throw std::runtime_error("无法提交软件可用性");
        return read(connection);
    } catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
QJsonObject CapabilityStore::history(const QString &path, const QString &softwareId) {
    try {
        if (softwareId.isEmpty() || softwareId.size() > 128) throw std::runtime_error("软件标识无效");
        Connection connection(path); QSqlQuery query(connection.db);
        query.prepare("SELECT capability_id,revision,data,reason,updated_at FROM cap_history WHERE software_id=? ORDER BY revision DESC,id DESC LIMIT 10"); query.addBindValue(softwareId);
        if (!query.exec()) throw std::runtime_error("读取能力历史失败");
        QJsonArray rows;
        while (query.next()) rows.append(QJsonObject{{"capabilityId", query.value(0).toString()}, {"revision", query.value(1).toLongLong()},
            {"record", QJsonDocument::fromJson(query.value(2).toByteArray()).object()}, {"reason", query.value(3).toString()}, {"archivedAt", query.value(4).toString()}});
        return {{"ok", true}, {"softwareId", softwareId}, {"rows", rows}, {"retentionLimit", 256}, {"pageLimit", 10}};
    } catch (const std::exception &error) { return failure(QString::fromUtf8(error.what())); }
}
