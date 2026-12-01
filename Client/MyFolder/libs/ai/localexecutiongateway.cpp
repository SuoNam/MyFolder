#include "localexecutiongateway.h"
#include "../perception/scopedscanner.h"
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQueue>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>
#include <QXmlStreamReader>
#include <QtConcurrentRun>
#include <QtEndian>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#include <winver.h>
#endif

namespace {
bool within(QString path, QString root) {
    path = QDir::cleanPath(QDir::fromNativeSeparators(path)); root = QDir::cleanPath(QDir::fromNativeSeparators(root));
#ifdef Q_OS_WIN
    path = path.toCaseFolded(); root = root.toCaseFolded();
#endif
    return path == root || path.startsWith(root.endsWith('/') ? root : root + '/');
}
bool samePath(const QString &a, const QString &b) {
    return !a.isEmpty() && !b.isEmpty() && within(a, b) && within(b, a);
}
bool sensitive(const QString &path) {
    const auto info = QFileInfo(path); const auto name = info.fileName().toLower();
    if (name.startsWith('.') || name == "credentials" || name.contains("password") || name.contains("access_token") || name == "ipc-session.secret") return true;
    if (QStringList{"pem", "key", "p12", "pfx", "kdbx", "sqlite", "db", "secret", "bin"}.contains(info.suffix().toLower())) return true;
    const auto segments = QDir::fromNativeSeparators(path).toLower().split('/');
    for (const auto &segment : segments) if (QStringList{".ssh", ".aws", ".azure", ".gnupg", ".codex", "credentials", "user data"}.contains(segment)) return true;
    return false;
}
bool researchPrivate(const QString &path) {
    if (sensitive(path)) return true;
    // Explicitly configured roots can include app-specific directories, but
    // neither shared roots nor custom roots authorize credential containers.
    static const QRegularExpression secretName(
        R"((?:^|[._ -])(?:credentials?|secrets?|passwords?|tokens?|api[_-]?keys?)(?:$|[._ -]))");
    const auto components = QDir::fromNativeSeparators(path).toLower().split('/');
    for (const auto &name : components)
        if (secretName.match(name).hasMatch()
            || name == ".git" || name == "keyrings" || name == "login data"
            || name == "auth.json" || name == "configstore") return true;
    return false;
}
bool localPath(const QString &path) {
    const auto p = QDir::fromNativeSeparators(path);
    if (!QDir::isAbsolutePath(p) || p.startsWith("//") || p.startsWith(":/") || p.size() > 2048) return false;
#ifdef Q_OS_WIN
    if (p.size() < 3 || p[1] != ':' || p[2] != '/' || p.mid(2).contains(':')) return false;
    const auto drive = QDir::toNativeSeparators(p.left(3));
    return GetDriveTypeW(reinterpret_cast<LPCWSTR>(drive.utf16())) == DRIVE_FIXED;
#else
    return true;
#endif
}
struct ResearchDirectoryQuery {
    QString root, start, scope, name, suffix, kind;
    QStringList exclusions;
    int depth;
    bool listing;
};

QJsonObject readResearchDirectory(const ResearchDirectoryQuery &query, const std::shared_ptr<std::atomic_bool> &cancelled) {
    struct Directory { QString path; int depth; };
    constexpr int maxInspected = 5000;
    constexpr int maxMillis = 1500;
    constexpr qsizetype maxSnapshotBytes = 512 * 1024;
    QElapsedTimer timer;
    timer.start();
    QQueue<Directory> pending;
    pending.enqueue({query.start, 0});
    QJsonArray rows;
    qsizetype snapshotBytes = 0;
    int inspected = 0;
    bool abort = false;
    QString incompleteReason;
    const QDir scopeRoot(query.root);
    const auto stopped = [&] {
        if (cancelled->load(std::memory_order_relaxed)) incompleteReason = "CANCELLED";
        else if (inspected >= maxInspected) incompleteReason = "ENTRY_LIMIT";
        else if (timer.elapsed() >= maxMillis) incompleteReason = "TIME_LIMIT";
        else return false;
        return true;
    };
    while (!pending.isEmpty() && !abort) {
        if (stopped()) break;
        const auto dir = pending.dequeue();
        // Check again as the directory may have changed since it was queued.
        const QFileInfo directory(dir.path);
        if (ScopedScanner::isLinkedPath(dir.path) || !samePath(dir.path, directory.canonicalFilePath())) {
            incompleteReason = "DIRECTORY_CHANGED";
            continue;
        }
        if (!directory.isDir() || !directory.isReadable()) {
            incompleteReason = "DIRECTORY_UNREADABLE";
            continue;
        }
        QDirIterator it(dir.path, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::NoIteratorFlags);
        while (it.hasNext()) {
            if (stopped()) { abort = true; break; }
            it.next();
            ++inspected;
            const auto entry = it.fileInfo();
            if (!entry.isFile() && !entry.isDir()) continue;
            const auto path = QDir::fromNativeSeparators(entry.absoluteFilePath());
            if (!within(path, query.root) || researchPrivate(path) || entry.isHidden() || entry.isSymLink()) continue;
            bool excluded = false;
            for (const auto &prefix : query.exclusions)
                if (within(path, prefix)) { excluded = true; break; }
            if (excluded || ScopedScanner::isLinkedPath(path)) continue;
            const auto relative = scopeRoot.relativeFilePath(path);
            if (relative.isEmpty() || relative.contains(':') || relative.contains('\\')) continue;
            if (relative.size() > (query.listing ? 1024 : 512)) {
                incompleteReason = "PATH_LIMIT";
                continue;
            }
            if (entry.isDir() && dir.depth < query.depth) pending.enqueue({path, dir.depth + 1});
            if ((query.kind == "FILE" && !entry.isFile()) || (query.kind == "DIRECTORY" && !entry.isDir())
                || (!query.name.isEmpty() && !entry.fileName().contains(query.name, Qt::CaseInsensitive))
                || (!query.suffix.isEmpty() && (!entry.isFile() || entry.suffix().compare(query.suffix, Qt::CaseInsensitive) != 0))) continue;
            QJsonObject item{{"relativePath", relative}, {"type", entry.isDir() ? "DIRECTORY" : "FILE"}};
            if (query.listing) item.insert("name", entry.fileName());
            if (entry.isFile()) item.insert("size", entry.size());
            const auto itemBytes = QJsonDocument(item).toJson(QJsonDocument::Compact).size() + 1;
            if (snapshotBytes + itemBytes > maxSnapshotBytes) {
                incompleteReason = "SNAPSHOT_LIMIT";
                abort = true;
                break;
            }
            rows.append(item);
            snapshotBytes += itemBytes;
        }
    }
    QJsonObject snapshot{{"scope", query.scope}, {"relativeDirectory", scopeRoot.relativeFilePath(query.start)},
                        {"truncated", !incompleteReason.isEmpty()}, {"rows", rows}};
    if (incompleteReason.isEmpty()) snapshot.insert("total", rows.size());
    else snapshot.insert("truncationReason", incompleteReason);
    if (!query.listing) {
        snapshot.insert("depthLimit", query.depth);
        snapshot.insert("inspectedEntries", inspected);
    }
    return snapshot;
}
const QStringList &manifestFields() {
    static const QStringList keys{"name", "id", "version", "build", "buildNumber", "architecture",
                                  "processorArchitecture", "platform", "type"};
    return keys;
}
QJsonObject manifestFieldsFrom(const QJsonObject &object) {
    static const QRegularExpression token(R"(\A[a-zA-Z0-9][a-zA-Z0-9._+!-]{0,95}\z)");
    static const QRegularExpression identity(R"(\A(?:@[a-zA-Z0-9._-]{1,48}/)?[a-zA-Z0-9][a-zA-Z0-9._+-]{0,95}\z)");
    static const QRegularExpression displayName(R"(\A[\p{L}\p{N}][\p{L}\p{N} ._+()-]{0,95}\z)");
    QJsonObject result;
    for (const auto &key : manifestFields()) {
        const auto value = object.value(key);
        if ((key == "buildNumber" || key == "version") && value.isDouble() && value.toDouble() >= 0
            && value.toDouble() <= 10000000 && value.toDouble() == value.toInt()) {
            result.insert(key, value);
            continue;
        }
        const auto string = value.toString();
        const bool id = key == "name" || key == "id";
        if ((id ? identity : token).match(string).hasMatch()
            || (key == "name" && displayName.match(string).hasMatch()))
            result.insert(key, string);
        else if (id && value.isString() && !string.isEmpty())
            return {}; // Do not interpret malformed or path-like identifiers as metadata.
    }
    return result;
}
QJsonObject projectJsonManifest(const QJsonObject &object) {
    auto result = manifestFieldsFrom(object);
    if ((object.contains("name") || object.contains("id")) && result.isEmpty()) return {};
    // Keep the worker's bounded preview valid JSON even on large inventories.
    const auto record = [&result](const QString &key, const QJsonValue &value) {
        auto next = result;
        next.insert(key, value);
        if (QJsonDocument(next).toJson(QJsonDocument::Compact).size() > 2200) {
            result.insert("metadataTruncated", true); return false;
        }
        result = std::move(next); return true;
    };
    for (const auto &key : {"metadata", "package", "plugin", "extension", "model", "environment"}) {
        const auto fields = manifestFieldsFrom(object.value(key).toObject());
        if (!fields.isEmpty()) record(QString::fromLatin1(key), fields);
    }
    // Declared dependencies are useful exploration leads. Keep only names and
    // ordinary version requirements, never URLs, paths or arbitrary config.
    static const QRegularExpression packageId(R"(\A(?:@[A-Za-z0-9._-]{1,48}/)?[A-Za-z0-9][A-Za-z0-9._+-]{0,95}\z)");
    static const QRegularExpression requirementPattern(R"(\A[A-Za-z0-9 .,_+!~^*<>=|&-]{1,72}\z)");
    QJsonArray dependencies;
    QSet<QString> dependencyNames;
    const auto addDependency = [&](const QString &name, const QString &requirement, bool optional) {
        if (!packageId.match(name).hasMatch() || dependencyNames.contains(name)
            || (!requirement.isEmpty() && !requirementPattern.match(requirement).hasMatch())) return;
        if (dependencies.size() >= 12) { result.insert("metadataTruncated", true); return; }
        QJsonObject row{{"name", name}};
        if (!requirement.isEmpty()) row.insert("requirement", requirement);
        if (optional) row.insert("optional", true);
        auto next = dependencies; next.append(row);
        if (record("declaredDependencies", next)) {
            dependencies = std::move(next); dependencyNames.insert(name);
        }
    };
    for (const auto &key : {"dependencies", "depends", "optionalDependencies"}) {
        const auto value = object.value(key);
        const auto optional = QString::fromLatin1(key) == "optionalDependencies";
        if (value.isObject()) {
            const auto entries = value.toObject();
            int examined = 0;
            for (auto it = entries.begin(); it != entries.end(); ++it) {
                if (examined++ >= 64) { result.insert("metadataTruncated", true); break; }
                if (it.value().isString()) addDependency(it.key(), it.value().toString(), optional);
            }
        } else if (value.isArray()) {
            const auto entries = value.toArray();
            if (entries.size() > 64) result.insert("metadataTruncated", true);
            for (qsizetype i = 0; i < qMin<qsizetype>(entries.size(), 64); ++i) {
                const auto entry = entries.at(i).toString();
                const auto space = entry.indexOf(' ');
                addDependency(space < 0 ? entry : entry.left(space), space < 0 ? QString() : entry.mid(space + 1).trimmed(), optional);
            }
        }
    }
    for (const auto &key : {"components", "plugins", "extensions", "models", "environments"}) {
        const auto entries = object.value(key).toArray();
        QJsonArray rows;
        for (qsizetype i = 0; i < qMin<qsizetype>(entries.size(), 32) && rows.size() < 6; ++i) {
            const auto fields = manifestFieldsFrom(entries.at(i).toObject());
            if (fields.isEmpty() || (!fields.contains("name") && !fields.contains("id"))) continue;
            auto expanded = rows; expanded.append(fields);
            if (!record(QString::fromLatin1(key), expanded)) break;
            rows = std::move(expanded);
        }
        if (entries.size() > 32 || (rows.size() == 6 && entries.size() > rows.size()))
            result.insert("metadataTruncated", true);
    }
    return result.size() == 1 && result.contains("metadataTruncated") ? QJsonObject{} : result;
}
QJsonObject projectXmlManifest(const QByteArray &bytes) {
    QXmlStreamReader xml(bytes);
    QJsonObject fields;
    int depth = 0;
    while (!xml.atEnd()) {
        const auto part = xml.readNext();
        if (part == QXmlStreamReader::DTD || part == QXmlStreamReader::EntityReference) return {};
        if (part == QXmlStreamReader::StartElement) {
            ++depth;
            // Some manifests put these fields in the root's attributes,
            // others use direct children or a single assemblyIdentity tag.
            if (depth == 1 || (depth == 2 && xml.name() == QStringLiteral("assemblyIdentity"))) {
                for (const auto &attribute : xml.attributes()) {
                    const auto key = attribute.name().toString();
                    if (manifestFields().contains(key)) fields.insert(key, attribute.value().toString());
                }
            } else if (depth == 2 && manifestFields().contains(xml.name().toString())) {
                const auto key = xml.name().toString();
                fields.insert(key, xml.readElementText(QXmlStreamReader::ErrorOnUnexpectedElement).trimmed());
                --depth;
            }
        } else if (part == QXmlStreamReader::EndElement) {
            --depth;
        }
    }
    return xml.hasError() ? QJsonObject{} : manifestFieldsFrom(fields);
}
#ifdef Q_OS_WIN
enum class PeKind { Invalid, Console, Other };
PeKind peKind(QFile &file) {
    if (!file.seek(0)) return PeKind::Invalid;
    const auto dos = file.read(64);
    if (dos.size() != 64 || !dos.startsWith("MZ")) return PeKind::Invalid;
    const auto offset = qFromLittleEndian<quint32>(dos.constData() + 0x3c);
    if (offset < 64 || !file.seek(offset)) return PeKind::Invalid;
    const auto header = file.read(94);
    if (header.size() != 94 || header.first(4) != QByteArray("PE\0\0", 4)
        || qFromLittleEndian<quint16>(header.constData() + 20) < 70) return PeKind::Invalid;
    const auto flags = qFromLittleEndian<quint16>(header.constData() + 22);
    const auto magic = qFromLittleEndian<quint16>(header.constData() + 24);
    if (!(flags & 0x0002) || (magic != 0x10b && magic != 0x20b)) return PeKind::Invalid;
    return !(flags & 0x2000) && qFromLittleEndian<quint16>(header.constData() + 92) == 3 ? PeKind::Console : PeKind::Other;
}
#endif
}
LocalExecutionGateway::LocalExecutionGateway(AgentRuntime *runtime, QObject *parent) : QObject(parent), m_runtime(runtime) {
    connect(runtime, &AgentRuntime::localToolEvent, this, [this](const QString &id, const QJsonObject &event) {
        if (!m_tasks.contains(id)) return;
        const auto task = m_tasks.value(id); const auto state = event.value("state").toString();
        if (state == "WAITING_APPROVAL") {
            m_approval.insert("taskId", id); m_approval.insert("tool", task.tool); emit statusChanged(status()); return;
        }
        if (!QStringList{"SUCCEEDED", "FAILED", "CANCELLED", "TIMED_OUT", "REJECTED"}.contains(state)) return;
        m_tasks.remove(id); if (m_approval.value("taskId").toString() == id) m_approval = {};
        if (task.jobId == m_jobId && !m_cancelling) complete(task, event);
        emit statusChanged(status());
    });
}
bool LocalExecutionGateway::begin(const QString &jobId, const QJsonObject &software, const QString &root,
                                  bool allowExecution, QString *error, bool metadataOnly, bool healthProbe,
                                  bool softwareResearch, const QJsonObject &researchConfiguration) {
    auto reject = [&](const QString &message) { if (error) *error = message; return false; };
    if (busy()) return reject(tr("上一任务的执行工具尚未停止"));
    if (jobId.isEmpty() || software.value("presence").toString() == "MISSING") return reject(tr("软件记录缺失或任务无效，请重新发现"));
    if (healthProbe && (m_runtime->authorityOsExecutor() != "USER" || m_runtime->authorityActivationState() != "ACTIVE"))
        return reject(tr("自动运行检测仅在普通用户会话可执行"));
    if (softwareResearch && (!metadataOnly || healthProbe || allowExecution)) return reject(tr("联网软件探索只允许本机只读检查"));
    ScanOptions configured;
    if (softwareResearch && !ScanOptions::parse(researchConfiguration, &configured, error)) return false;
    const bool rootOptional = healthProbe || softwareResearch;
    if ((!rootOptional || !root.isEmpty()) && (!QDir::isAbsolutePath(root) || root.size() > 2048 || ScopedScanner::isLinkedPath(root))) return reject(tr("探索目录必须是非链接的绝对目录"));
    const QFileInfo info(root); const auto canonical = info.canonicalFilePath();
    if ((!rootOptional || !root.isEmpty()) && (canonical.isEmpty() || !info.isDir() || sensitive(canonical))) return reject(tr("探索目录不可用或属于敏感区域"));
#ifdef Q_OS_WIN
    if (QDir::fromNativeSeparators(canonical).startsWith("//")) return reject(tr("不允许把网络共享作为本机探索目录"));
#endif
    m_root = root.isEmpty() ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(canonical)); m_jobId = jobId;
    m_entry = software.value("entryPath").toString();
    if (!m_entry.isEmpty() && (!within(m_entry, m_root) || ScopedScanner::isLinkedPath(m_entry))) m_entry.clear();
    m_healthFile = healthProbe ? QDir::fromNativeSeparators(software.value("entryPath").toString()) : QString();
    m_hadInstallLocation = !software.value("installLocation").toString().trimmed().isEmpty();
    m_metadataOnly = metadataOnly; m_allowExecution = allowExecution && !metadataOnly;
    m_healthProbe = healthProbe; m_softwareResearch = softwareResearch; m_softwareName = software.value("name").toString();
    m_researchRoots.clear();
    m_researchExclusions = configured.exclusions;
    for (const auto &excluded : configured.exclusions) {
        const auto physical = QFileInfo(excluded).canonicalFilePath();
        if (!physical.isEmpty() && !m_researchExclusions.contains(physical)) m_researchExclusions.append(physical);
    }
    for (qsizetype i = 0; i < configured.roots.size(); ++i) {
        const auto &candidate = configured.roots.at(i);
        if (!localPath(candidate) || researchPrivate(candidate) || researchPathExcluded(candidate)
            || QDir(candidate).isRoot() || ScopedScanner::isLinkedPath(candidate)) continue;
        const QFileInfo custom(candidate);
        const auto physical = custom.canonicalFilePath();
        if (!custom.isDir() || physical.isEmpty() || samePath(physical, QDir::homePath())
            || researchPrivate(physical) || researchPathExcluded(physical)) continue;
        m_researchRoots.insert(QStringLiteral("scan_%1").arg(i + 1), physical);
    }
    m_launchBlocked = false;
    if (healthProbe) {
        const auto sourceKind = software.value("candidateKind").toString().toUpper();
        if (QStringList{"PLUGIN", "EXTENSION", "GUI", "DESKTOP_APP", "PWA"}.contains(sourceKind)) m_launchBlocked = true;
#ifdef Q_OS_WIN
        if (localPath(m_healthFile) && !sensitive(m_healthFile) && !ScopedScanner::isLinkedPath(m_healthFile)
            && QFileInfo(m_healthFile).suffix().compare("exe", Qt::CaseInsensitive) == 0) {
            QFile entry(m_healthFile);
            if (entry.open(QIODevice::ReadOnly) && peKind(entry) == PeKind::Other) m_launchBlocked = true;
        }
#endif
    }
    m_cancelling = false; m_seenCorrelations.clear(); m_evidence = {}; m_toolCount = 0; m_approval = {};
    m_researchPages.clear(); m_researchPageOrder.clear();
    emit statusChanged(status()); return true;
}
QString LocalExecutionGateway::resolve(const QString &relative, bool directory, QString *error, const QString &rootOverride) const {
    if (relative.size() > 1024 || QDir::isAbsolutePath(relative) || relative.contains(QChar::Null) || relative.contains(':')) {
        *error = tr("工具只接受探索目录内的相对路径"); return {};
    }
    const auto &root = rootOverride.isEmpty() ? m_root : rootOverride;
    const auto path = QDir::cleanPath(QDir(root).filePath(relative.isEmpty() ? "." : relative));
    const QFileInfo info(path); const auto canonical = info.canonicalFilePath();
    if (root.isEmpty() || canonical.isEmpty() || !within(canonical, root) || ScopedScanner::isLinkedPath(path) || sensitive(path)
            || (m_softwareResearch && (researchPrivate(canonical) || researchPathExcluded(path) || researchPathExcluded(canonical)))
            || (directory ? !info.isDir() : !info.isFile())) { *error = tr("路径不存在、越界、链接或属于敏感文件"); return {}; }
    return canonical;
}
QString LocalExecutionGateway::evidenceRoot(const QString &scope) const {
    if (scope.isEmpty() || scope == "software") return m_root;
#ifdef Q_OS_WIN
    const auto windows = qEnvironmentVariable("SystemRoot");
    auto programFiles = qEnvironmentVariable("ProgramW6432", qEnvironmentVariable("ProgramFiles"));
    QString root;
    if (scope == "program_files") root = programFiles;
    if (scope == "program_files_x86") root = qEnvironmentVariable("ProgramFiles(x86)", programFiles);
    if (scope == "system_native" && localPath(windows)) root = QDir(windows).filePath("System32");
    if (scope == "system_x86" && localPath(windows)) {
        SYSTEM_INFO sys{};
        GetNativeSystemInfo(&sys);
        root = QDir(windows).filePath(sys.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ? "System32" : "SysWOW64");
    }
    if (localPath(root) && !ScopedScanner::isLinkedPath(root) && QFileInfo(root).isDir())
        return QFileInfo(root).canonicalFilePath();
#endif
    return {};
}
QString LocalExecutionGateway::researchRoot(const QString &scope) const {
    if (scope == "software") return m_root;
    if (m_researchRoots.contains(scope)) return m_researchRoots.value(scope);
#ifdef Q_OS_WIN
    if (scope == "program_files" || scope == "program_files_x86") return evidenceRoot(scope);
#elif defined(Q_OS_LINUX)
    const QHash<QString, QString> roots{{"opt", "/opt"}, {"usr_bin", "/usr/bin"}, {"usr_local_bin", "/usr/local/bin"},
        {"usr_share", "/usr/share"}, {"usr_lib", "/usr/lib"}};
    const auto home = roots.value(scope);
    if (!home.isEmpty() && !ScopedScanner::isLinkedPath(home) && QFileInfo(home).isDir())
        return QFileInfo(home).canonicalFilePath();
#endif
    return {};
}
bool LocalExecutionGateway::researchPathExcluded(const QString &path) const {
    for (const auto &excluded : m_researchExclusions)
        if (within(path, excluded)) return true;
    return false;
}
QJsonArray LocalExecutionGateway::researchScopes() const {
    QJsonArray scopes;
    for (const auto &scope : {"software", "program_files", "program_files_x86", "opt", "usr_bin", "usr_local_bin", "usr_share", "usr_lib"})
        if (!researchRoot(scope).isEmpty()) scopes.append(QString::fromLatin1(scope));
    for (int i = 1; i <= 16; ++i) {
        const auto scope = QStringLiteral("scan_%1").arg(i);
        if (m_researchRoots.contains(scope)) scopes.append(scope);
    }
    return scopes;
}
QJsonObject LocalExecutionGateway::inspectHealthFile(const QString &path, bool registered) const {
    if (!localPath(path) || sensitive(path) || ScopedScanner::isLinkedPath(path)) return {};
    const QFileInfo info(path);
    QString state = "MISSING";
    if (info.exists()) {
        QFile file(path);
        state = "UNREADABLE";
        if (info.isFile() && file.open(QIODevice::ReadOnly)) {
            state = file.read(1).size() == 1 ? "PRESENT" : "EMPTY";
#ifdef Q_OS_WIN
            if (state == "PRESENT" && QStringList{"exe", "dll"}.contains(info.suffix().toLower()) && peKind(file) == PeKind::Invalid)
                state = "INVALID_HEADER";
#endif
        }
    }
    QJsonObject fact{{"name", info.fileName()}, {"state", state}, {"registered", registered}};
#ifdef Q_OS_WIN
    if (state == "PRESENT" && QStringList{"exe", "dll"}.contains(info.suffix().toLower())) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            const auto kind = peKind(file);
            if (kind != PeKind::Invalid) {
                fact.insert("binaryFormat", "PE");
                fact.insert("binaryKind", kind == PeKind::Console ? "CONSOLE" : "GUI_OR_LIBRARY");
            }
            file.seek(0);
            const auto header = file.read(64);
            if (header.size() == 64 && file.seek(qFromLittleEndian<quint32>(header.constData() + 0x3c) + quint64(4))) {
                const auto machine = file.read(2);
                if (machine.size() == 2) {
                    const auto value = qFromLittleEndian<quint16>(machine.constData());
                    if (value == IMAGE_FILE_MACHINE_I386) fact.insert("architecture", "x86");
                    if (value == IMAGE_FILE_MACHINE_AMD64) fact.insert("architecture", "x64");
                    if (value == IMAGE_FILE_MACHINE_ARM64) fact.insert("architecture", "arm64");
                }
            }
        }
        const auto native = QDir::toNativeSeparators(path).toStdWString();
        DWORD unused = 0;
        const auto bytes = GetFileVersionInfoSizeW(native.c_str(), &unused);
        if (bytes && bytes <= 1024 * 1024) {
            QByteArray buffer(bytes, '\0'); void *raw = nullptr; UINT count = 0;
            if (GetFileVersionInfoW(native.c_str(), 0, bytes, buffer.data()) &&
                VerQueryValueW(buffer.data(), L"\\", &raw, &count) && raw && count >= sizeof(VS_FIXEDFILEINFO)) {
                const auto &value = *static_cast<const VS_FIXEDFILEINFO *>(raw);
                if (value.dwSignature == 0xFEEF04BD)
                    fact.insert("fileVersion", QString("%1.%2.%3.%4").arg(HIWORD(value.dwFileVersionMS)).arg(LOWORD(value.dwFileVersionMS))
                        .arg(HIWORD(value.dwFileVersionLS)).arg(LOWORD(value.dwFileVersionLS)));
            }
        }
    }
#elif defined(Q_OS_LINUX)
    if (state == "PRESENT" && (info.isExecutable() || info.suffix() == "so" || info.fileName().contains(".so."))) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            const auto head = file.read(20);
            if (head.size() == 20 && head.startsWith("\x7f""ELF") && (head[4] == 1 || head[4] == 2)
                && (head[5] == 1 || head[5] == 2)) {
                const auto read16 = [&head](int offset) {
                    return head[5] == 1 ? qFromLittleEndian<quint16>(head.constData() + offset)
                                        : qFromBigEndian<quint16>(head.constData() + offset);
                };
                fact.insert("binaryFormat", "ELF");
                const auto type = read16(16);
                if (type == 2) fact.insert("binaryKind", "EXECUTABLE");
                if (type == 3) fact.insert("binaryKind", "SHARED_OR_POSITION_INDEPENDENT");
                const auto machine = read16(18);
                if (machine == 3) fact.insert("architecture", "x86");
                if (machine == 62) fact.insert("architecture", "x64");
                if (machine == 40) fact.insert("architecture", "arm");
                if (machine == 183) fact.insert("architecture", "arm64");
                if (machine == 243) fact.insert("architecture", head[4] == 2 ? "riscv64" : "riscv32");
            }
        }
    }
#endif
    return fact;
}
QJsonObject LocalExecutionGateway::evidence(const QString &jobId) const {
    if (m_jobId.isEmpty() || jobId != m_jobId) return {};
    auto facts = m_evidence;
    if (!m_healthProbe || m_cancelling) return facts;
    // These are local, deterministic facts. The AI cannot nominate an arbitrary full path.
    const auto file = inspectHealthFile(m_healthFile, true);
    const auto reason = !file.isEmpty() ? "HEALTH_FILES_CHECKED"
        : !m_healthFile.isEmpty() ? "HEALTH_FILE_BLOCKED"
        : !m_root.isEmpty() ? "HEALTH_NO_KEY_FILES"
        : m_hadInstallLocation ? "HEALTH_DIRECTORY_UNAVAILABLE" : "HEALTH_NO_RECORDED_PATH";
    facts.insert("registered-file-facts", QJsonObject{{"tool", "check_files"}, {"code", reason},
        {"data", QJsonObject{{"files", file.isEmpty() ? QJsonArray{} : QJsonArray{file}}}}});
    return facts;
}
void LocalExecutionGateway::dispatch(const QString &jobId, const QString &correlationId, const QJsonObject &request) {
    if (jobId != m_jobId || m_jobId.isEmpty() || m_cancelling) return;
    if (correlationId.isEmpty() || correlationId.size() > 128 || m_seenCorrelations.contains(correlationId) || !m_tasks.isEmpty()) {
        emit toolResult(jobId, correlationId, {{"ok", false}, {"code", "TOOL_PROTOCOL_REJECTED"}, {"message", tr("重复或并发的工具请求被拒绝")}}); return;
    }
    m_seenCorrelations.insert(correlationId);
    Task task{jobId, correlationId, QString("e%1").arg(++m_toolCount), request.value("tool").toString()};
    task.request = request;
    auto reject = [&](const QString &code, const QString &message) { complete(task, {{"state", "FAILED"}, {"code", code}, {"message", message}}); };
    if ((!m_healthProbe && m_toolCount > (m_softwareResearch ? 32 : 16)) || request.size() > 3 || !request.value("arguments").isObject() || !request.value("reason").isString()
            || request.value("reason").toString().size() > 1024) { reject("TOOL_REQUEST_INVALID", tr("工具参数或预算无效")); return; }
    for (auto it = request.begin(); it != request.end(); ++it) if (!QStringList{"tool", "arguments", "reason"}.contains(it.key())) { reject("TOOL_REQUEST_INVALID", tr("工具请求包含未知字段")); return; }
    const auto arguments = request.value("arguments").toObject();
    if (m_metadataOnly && task.tool != "list_files"
        && !(m_softwareResearch && (task.tool == "find_files" || task.tool == "check_files" || task.tool == "read_metadata"))) {
        reject("AUTOMATIC_METADATA_ONLY", tr("自动探索只查看和搜索目录、核对文件及读取清单元数据，不读取正文或执行程序")); return;
    }
    if (m_softwareResearch && (task.tool == "find_files" || task.tool == "list_files")) {
        const bool listing = task.tool == "list_files";
        const auto allowed = listing ? QStringList{"relativePath", "scope", "cursor"}
            : QStringList{"relativePath", "scope", "name", "suffix", "kind", "depth", "cursor"};
        for (auto it = arguments.begin(); it != arguments.end(); ++it) {
            if (!allowed.contains(it.key()) || (it.key() != "depth" && !it.value().isString())) {
                reject("TOOL_REQUEST_INVALID", tr("目录搜索包含未知字段或错误类型")); return;
            }
        }
        auto relative = QDir::fromNativeSeparators(arguments.value("relativePath").toString());
        if (listing && relative.isEmpty()) relative = ".";
        const auto scope = arguments.value("scope").toString("software");
        const auto name = arguments.value("name").toString();
        const auto suffix = arguments.value("suffix").toString();
        const auto kind = arguments.value("kind").toString("ANY");
        const auto rawDepth = listing ? 0 : arguments.value("depth").toDouble(arguments.contains("depth") ? -1 : 5);
        static const QRegularExpression validSuffix(R"(\A[A-Za-z0-9]{1,16}\z)");
        static const QRegularExpression invalidName(R"([\\/:[:cntrl:]])");
        if (!listing && (relative.isEmpty() || (name.isEmpty() && suffix.isEmpty())
            || (arguments.contains("name") && (name.trimmed().isEmpty() || name.size() > 128 || invalidName.match(name).hasMatch()))
            || (arguments.contains("suffix") && !validSuffix.match(suffix).hasMatch())
            || !QStringList{"ANY", "FILE", "DIRECTORY"}.contains(kind)
            || rawDepth < 0.0 || rawDepth > 12.0 || rawDepth != int(rawDepth))) {
            reject("TOOL_REQUEST_INVALID", tr("请指定相对路径及文件名片段或后缀，搜索深度为 0 到 12")); return;
        }
        const auto root = researchRoot(scope);
        if (root.isEmpty()) { reject("RESEARCH_SCOPE_UNAVAILABLE", tr("这个目录范围在本机不可用")); return; }
        if (relative.split('/').contains("..") || (scope != "software" && !m_researchRoots.contains(scope) && QDir::cleanPath(relative) == ".")) {
            reject("TOOL_PATH_DENIED", tr("请选择范围内与当前软件相关的子目录")); return;
        }
        QString error;
        const auto start = resolve(relative, true, &error, root);
        if (start.isEmpty() || !localPath(start)) {
            reject("TOOL_PATH_DENIED", tr("目录不存在、越界或不是允许搜索的本机目录")); return;
        }
        if (listing && !m_runtime->configured()) {
            reject("LOCAL_TOOL_REJECTED", tr("本地执行层未配置，无法查看目录")); return;
        }
        const QJsonObject identity{{"tool", task.tool}, {"scope", scope}, {"root", root}, {"start", start},
            {"name", name}, {"suffix", suffix}, {"kind", kind}, {"depth", int(rawDepth)}};
        if (arguments.contains("cursor")) {
            const auto token = arguments.value("cursor").toString();
            const auto it = m_researchPages.constFind(token);
            if (token.size() != 36 || it == m_researchPages.constEnd() || it->query != identity) {
                reject("RESEARCH_CURSOR_INVALID", tr("续查游标失效或不属于本次查询；请沿用相同范围和条件，或不带游标重新查询")); return;
            }
            auto next = m_researchPages.take(token);
            m_researchPageOrder.removeOne(token);
            task.taskId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            completeResearchPage(task, std::move(next));
            emit statusChanged(status());
            return;
        }
        const ResearchDirectoryQuery query{root, start, scope, name, suffix, kind, m_researchExclusions, int(rawDepth), listing};
        const auto cancelled = std::make_shared<std::atomic_bool>(false);
        m_researchCancel = cancelled;
        task.taskId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_tasks.insert(task.taskId, task);
        auto *watcher = new QFutureWatcher<QJsonObject>(this);
        connect(watcher, &QFutureWatcher<QJsonObject>::finished, this, [this, watcher, task, identity, cancelled] {
            watcher->deleteLater();
            if (m_researchCancel != cancelled) return;
            m_researchCancel.reset();
            m_tasks.remove(task.taskId);
            if (!m_cancelling && m_jobId == task.jobId) {
                completeResearchPage(task, {identity, watcher->result()});
            }
            emit statusChanged(status());
        });
        watcher->setFuture(QtConcurrent::run([query, cancelled] { return readResearchDirectory(query, cancelled); }));
        emit statusChanged(status());
        return;
    }
    if (m_healthProbe && task.tool == "check_files") {
        if (!arguments.value("paths").isArray() || arguments.size() != (arguments.contains("scope") ? 2 : 1)
            || (arguments.contains("scope") && !arguments.value("scope").isString())) {
            reject("TOOL_REQUEST_INVALID", tr("文件检查需要相对路径数组")); return;
        }
        auto paths = arguments.value("paths").toArray();
        if (paths.size() > 12) { reject("TOOL_REQUEST_INVALID", tr("每次最多检查 12 个关键文件")); return; }
        auto scope = arguments.value("scope").toString("software");
        QString listedDirectory;
        if (!arguments.contains("scope") && m_root.isEmpty() && !paths.isEmpty()) {
            // Shorthand CHECK follows the latest successful shared listing only when
            // there is no private software root. Explicit scopes are never changed.
            for (int i = m_toolCount - 1; i > 0; --i) {
                const auto prior = m_evidence.value(QString("e%1").arg(i)).toObject();
                if (prior.value("tool").toString() != "list_files" || !prior.value("ok").toBool()) continue;
                const auto args = prior.value("request").toObject().value("arguments").toObject();
                const auto priorScope = args.value("scope").toString("software");
                if (priorScope == "software" || evidenceRoot(priorScope).isEmpty()) continue;
                scope = priorScope;
                listedDirectory = QDir::cleanPath(QDir::fromNativeSeparators(args.value("relativePath").toString()));
                break;
            }
        }
        const auto root = evidenceRoot(scope);
        if (root.isEmpty()) {
            if (scope != "software") { reject("HEALTH_SCOPE_UNAVAILABLE", tr("当前系统没有这个只读证据范围")); return; }
            const auto registered = inspectHealthFile(m_healthFile, true);
            if (registered.isEmpty()) {
                reject(!m_healthFile.isEmpty() ? "HEALTH_FILE_BLOCKED" : m_hadInstallLocation ? "HEALTH_DIRECTORY_UNAVAILABLE" : "HEALTH_NO_RECORDED_PATH",
                    tr("没有可安全检查的软件目录或已登记文件")); return;
            }
            complete(task, {{"state", "SUCCEEDED"}, {"code", "HEALTH_FILES_CHECKED"},
                {"data", QJsonObject{{"files", QJsonArray{registered}}}}});
            return;
        }
        if (paths.isEmpty() && scope == "software" && !m_entry.isEmpty()) paths.append(QDir(root).relativeFilePath(m_entry));
        QSet<QString> observedFiles;
        const auto evidencePathKey = [](const QString &path) {
            const auto key = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
            return key.toCaseFolded();
#else
            return key;
#endif
        };
        for (const auto &prior : std::as_const(m_evidence)) {
            const auto event = prior.toObject();
            if (event.value("tool").toString() != "list_files" || !event.value("ok").toBool()) continue;
            const auto args = event.value("request").toObject().value("arguments").toObject();
            if (args.value("scope").toString("software") != scope) continue;
            const auto dir = QDir(root).filePath(args.value("relativePath").toString());
            for (const auto &value : event.value("data").toObject().value("entries").toArray()) {
                const auto entry = value.toObject();
                const auto name = entry.value("name").toString();
                if (entry.value("type").toString() == "FILE" && !name.isEmpty())
                    observedFiles.insert(evidencePathKey(QDir(dir).filePath(name)));
            }
        }
        QJsonArray resolvedPaths;
        QJsonArray results;
        for (const auto &item : paths) {
            auto relative = QDir::fromNativeSeparators(item.toString());
            if (relative.isEmpty() || relative.size() > 1024 || QDir::isAbsolutePath(relative)
                || relative.contains(QChar::Null) || relative.contains(':')) continue;
            if (!listedDirectory.isEmpty()) {
                const auto listedRoot = QDir(root).filePath(listedDirectory);
                if (!within(QDir(root).filePath(relative), listedRoot)) relative = QDir(listedDirectory).filePath(relative);
                if (!within(QDir(root).filePath(relative), listedRoot)) continue;
            }
            const auto candidate = QDir::cleanPath(QDir(root).filePath(relative));
            if (!within(candidate, root)) continue;
            auto observation = inspectHealthFile(candidate, samePath(candidate, m_healthFile));
            if (observation.isEmpty()) continue;
            observation.insert("relativePath", QDir::cleanPath(relative));
            observation.insert("previouslyObserved", observedFiles.contains(evidencePathKey(candidate)));
            results.append(observation); resolvedPaths.append(QDir::cleanPath(relative));
        }
        if (!listedDirectory.isEmpty())
            task.request.insert("arguments", QJsonObject{{"scope", scope}, {"paths", resolvedPaths}});
        complete(task, {{"state", "SUCCEEDED"}, {"code", "HEALTH_FILES_CHECKED"}, {"data", QJsonObject{{"files", results}}}});
        return;
    }
    if (m_softwareResearch && task.tool == "check_files") {
        const auto paths = arguments.value("paths").toArray();
        if (!arguments.value("paths").isArray() || paths.isEmpty() || paths.size() > 12
            || arguments.size() != (arguments.contains("scope") ? 2 : 1)
            || (arguments.contains("scope") && !arguments.value("scope").isString())) {
            reject("TOOL_REQUEST_INVALID", tr("请提供最多 12 个相对文件路径")); return;
        }
        const auto scope = arguments.value("scope").toString("software");
        const auto root = researchRoot(scope);
        if (root.isEmpty()) { reject("RESEARCH_SCOPE_UNAVAILABLE", tr("这个目录范围在本机不可用")); return; }
        QJsonArray files, verified;
        for (const auto &value : paths) {
            if (!value.isString()) continue;
            const auto relative = QDir::fromNativeSeparators(value.toString());
            if (relative.isEmpty() || relative.split('/').contains("..")) continue;
            QString error;
            const auto resolved = resolve(relative, false, &error, root);
            const auto name = QDir::cleanPath(relative);
            const auto present = !resolved.isEmpty() && localPath(resolved);
            if (name.size() <= 1024 && !QDir::isAbsolutePath(name) && !name.contains(':')) {
                QJsonObject fact{{"relativePath", name}, {"state", present ? "PRESENT" : "NOT_VERIFIED"}};
                if (present) {
                    fact.insert("size", QFileInfo(resolved).size());
                    const auto detail = inspectHealthFile(resolved, false);
                    if (detail.contains("state")) fact.insert("headerState", detail.value("state"));
                    for (const auto &key : {"architecture", "fileVersion", "binaryFormat", "binaryKind"})
                        if (detail.contains(key)) fact.insert(QString::fromLatin1(key), detail.value(key));
                }
                files.append(fact);
            }
            if (present) verified.append(resolved);
        }
        complete(task, {{"state", "SUCCEEDED"}, {"code", "RESEARCH_FILES_CHECKED"},
            {"data", QJsonObject{{"scope", scope}, {"files", files}}}, {"localVerifiedPaths", verified}});
        return;
    }
    if (m_softwareResearch && task.tool == "read_metadata") {
        if (arguments.size() != (arguments.contains("scope") ? 2 : 1)
            || !arguments.value("relativePath").isString()
            || (arguments.contains("scope") && !arguments.value("scope").isString())) {
            reject("TOOL_REQUEST_INVALID", tr("请提供相对清单路径和可选目录范围")); return;
        }
        const auto scope = arguments.value("scope").toString("software");
        const auto root = researchRoot(scope);
        if (root.isEmpty()) { reject("RESEARCH_SCOPE_UNAVAILABLE", tr("这个目录范围在本机不可用")); return; }
        const auto relative = QDir::fromNativeSeparators(arguments.value("relativePath").toString());
        if (relative.isEmpty() || relative.split('/').contains("..")) {
            reject("TOOL_PATH_DENIED", tr("元数据只允许从当前范围内读取")); return;
        }
        const auto candidate = QDir::cleanPath(QDir(root).filePath(relative));
        if (researchPrivate(candidate)) {
            reject("RESEARCH_METADATA_DENIED", tr("不读取凭据、隐私目录或秘密配置")); return;
        }
        QString error;
        const auto path = resolve(relative, false, &error, root);
        if (path.isEmpty() || !localPath(path)) {
            reject("TOOL_PATH_DENIED", tr("清单不存在、越界或不是受支持的本机文件")); return;
        }
        const QFileInfo info(path);
        const auto extension = info.suffix().toLower();
        const auto json = extension == "json";
        if (!json && extension != "xml" && extension != "manifest") {
            reject("RESEARCH_METADATA_DENIED", tr("只提取 JSON、XML 或 .manifest 清单中的元数据字段")); return;
        }
        constexpr qint64 maxBytes = 128 * 1024;
        QFile file(path);
        if (info.size() > maxBytes || !file.open(QIODevice::ReadOnly)) {
            reject("RESEARCH_METADATA_INVALID", tr("清单无法读取或超出大小上限")); return;
        }
        const auto bytes = file.read(maxBytes + 1);
        if (bytes.size() > maxBytes) {
            reject("RESEARCH_METADATA_INVALID", tr("清单超出大小上限")); return;
        }
        auto data = json ? projectJsonManifest(QJsonDocument::fromJson(bytes).object()) : projectXmlManifest(bytes);
        if (data.isEmpty()) {
            reject("RESEARCH_METADATA_INVALID", tr("该文件没有可安全提取的结构化软件元数据")); return;
        }
        data.insert("manifestKind", json ? "JSON" : "XML");
        data.insert("scope", scope);
        data.insert("relativePath", QDir::cleanPath(relative));
        complete(task, {{"state", "SUCCEEDED"}, {"code", "RESEARCH_METADATA_READ"}, {"data", data}});
        return;
    }
    const bool fileTool = task.tool == "list_files" || task.tool == "read_text";
    const bool programTool = task.tool == "run_entry" || task.tool == "run_program";
    if (m_healthProbe && task.tool != "list_files" && task.tool != "run_program") {
        reject("HEALTH_TOOL_DENIED", tr("运行检测仅支持列软件目录和指定诊断程序")); return;
    }
    if (!fileTool && !programTool) { reject("TOOL_UNSUPPORTED", tr("此探索任务不支持该工具")); return; }
    const QStringList allowed = fileTool ? m_healthProbe ? QStringList{"relativePath", "scope"} : QStringList{"relativePath"}
        : task.tool == "run_entry" ? QStringList{"arguments"} : QStringList{"relativeExecutable", "arguments"};
    for (auto it = arguments.begin(); it != arguments.end(); ++it) if (!allowed.contains(it.key())) { reject("TOOL_REQUEST_INVALID", tr("工具参数包含未知字段")); return; }
    QString capability, error; QJsonObject payload;
    auto executionRoot = m_root;
    if (fileTool) {
        const auto scope = arguments.value("scope").toString("software");
        if (m_healthProbe) executionRoot = evidenceRoot(scope);
        if (executionRoot.isEmpty()) { reject(scope == "software" ? "NO_SOFTWARE_ROOT" : "HEALTH_SCOPE_UNAVAILABLE", tr("没有可列出的对应目录")); return; }
        if (arguments.contains("relativePath") && !arguments.value("relativePath").isString()) { reject("TOOL_REQUEST_INVALID", tr("相对路径必须是文本")); return; }
        const auto relative = arguments.value("relativePath").toString();
        if (task.tool == "read_text" && relative.isEmpty()) { reject("TOOL_REQUEST_INVALID", tr("读取文本需要指定文件")); return; }
        if (scope != "software" && !m_researchRoots.contains(scope)
            && (relative.isEmpty() || QDir::cleanPath(relative) == ".")) {
            reject("TOOL_PATH_DENIED", tr("请指定与该软件相关的共享子目录")); return;
        }
        const auto path = resolve(relative, task.tool == "list_files", &error, executionRoot);
        if (path.isEmpty()) { reject("TOOL_PATH_DENIED", error); return; }
        capability = task.tool == "list_files" ? "file.list" : "file.read";
        payload = task.tool == "list_files" ? QJsonObject{{"path", path}, {"maxEntries", 128}} : QJsonObject{{"path", path}, {"maxBytes", 64 * 1024}, {"encoding", "AUTO"}};
    } else {
        if (!m_allowExecution) { reject("EXECUTION_NOT_GRANTED", tr("本次探索未获运行程序授权")); return; }
        if (m_healthProbe && m_launchBlocked) {
            reject("HEALTH_FILES_ONLY", tr("自动检测不启动桌面软件或插件")); return;
        }
        if (!arguments.value("arguments").isArray() || arguments.value("arguments").toArray().size() > 64) { reject("TOOL_REQUEST_INVALID", tr("程序参数必须是最多 64 项的字符串数组")); return; }
        for (const auto &value : arguments.value("arguments").toArray()) if (!value.isString() || value.toString().size() > 2048 || value.toString().contains(QChar::Null)) { reject("TOOL_REQUEST_INVALID", tr("程序参数无效")); return; }
        QString path;
        if (task.tool == "run_entry") {
            if (!m_entry.isEmpty() && within(m_entry, m_root)) path = resolve(QDir(m_root).relativeFilePath(m_entry), false, &error);
        } else if (arguments.value("relativeExecutable").isString()) {
            const auto executable = arguments.value("relativeExecutable").toString();
            if (!m_root.isEmpty()) path = resolve(executable, false, &error);
            if (m_healthProbe && path.isEmpty() && QRegularExpression("^[a-zA-Z0-9][a-zA-Z0-9._+-]{0,79}$").match(executable).hasMatch()) {
                const auto leaf = QFileInfo(executable).completeBaseName().toLower();
                const auto product = m_softwareName.simplified().toLower();
                if (product == leaf || product.startsWith(leaf + ' ') || product.startsWith(leaf + '-') || product.startsWith(leaf + '.')) {
                    const auto found = QDir::fromNativeSeparators(QStandardPaths::findExecutable(executable));
                    if (QDir::isAbsolutePath(found) && !found.startsWith("//") && !ScopedScanner::isLinkedPath(found) && !sensitive(found))
                        path = found;
                }
            }
        }
        if (path.isEmpty()) { reject(m_healthProbe ? "HEALTH_PROGRAM_UNRESOLVED" : "PROGRAM_ENTRY_REQUIRED",
            tr("无法在当前软件目录或可确认归属的 PATH 命令中找到所选程序")); return; }
#ifdef Q_OS_WIN
        if (QStringList{"cmd", "bat", "ps1"}.contains(QFileInfo(path).suffix().toLower())) { reject("PROGRAM_ENTRY_UNSUPPORTED", tr("请使用原生可执行文件或明确的解释器入口，不隐式拼接批处理/Shell 命令")); return; }
#endif
        if (m_healthProbe) {
            const auto leaf = QFileInfo(path).completeBaseName().toLower();
            // Keep system command dispatchers and installers outside of software health jobs.
            // Outside these exclusions, the AI picks the executable and argv.
            static const QRegularExpression excluded(
                "^(cmd|command|powershell|pwsh|wscript|cscript|rundll32|regsvr32|mshta|msiexec|"
                "sh|bash|dash|zsh|fish|ksh|busybox|sudo|doas|su|pkexec|runas|env|xargs|"
                "setup|install|installer|uninstall|uninstaller|unins[0-9]+|update|updater)([._-].*)?$");
            if (excluded.match(leaf).hasMatch()) {
                reject("HEALTH_EXECUTABLE_DENIED", tr("软件验证不调用系统命令分发器、提权工具或安装卸载程序")); return;
            }
#ifdef Q_OS_WIN
            if (!QStringList{"exe", "com"}.contains(QFileInfo(path).suffix().toLower())) {
#else
            if (!QFileInfo(path).isExecutable()) {
#endif
                reject("HEALTH_EXECUTABLE_FORMAT", tr("选中的文件不属于本机可直接执行的程序")); return;
            }
#ifdef Q_OS_WIN
            QFile executable(path);
            if (!executable.open(QIODevice::ReadOnly) || peKind(executable) != PeKind::Console) {
                reject("HEALTH_GUI_EXECUTABLE", tr("无法确认为 Windows 控制台程序，只允许文件检查")); return;
            }
#endif
        }
        capability = m_healthProbe ? "process.probe" : "process.start"; payload = {{"program", path}, {"arguments", arguments.value("arguments")},
            {"workingDirectory", m_root}, {"waitForExit", true}, {"timeoutMs", 30000}, {"maxOutputBytes", 64 * 1024}};
        if (m_healthProbe) {
            payload.insert("workingDirectory", QFileInfo(path).absolutePath());
            payload.insert("timeoutMs", 10000);
            payload.insert("maxOutputBytes", 8192);
        }
    }
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    task.taskId = id;
    m_tasks.insert(id, task);
    const auto roots = executionRoot.isEmpty() ? QStringList{} : QStringList{executionRoot};
    if (!m_runtime->submitLocalTool(id, capability, payload, roots, jobId, 30000, false)) {
        m_tasks.remove(id); reject("LOCAL_TOOL_REJECTED", tr("本地执行层拒绝了工具请求"));
    }
    emit statusChanged(status());
}
void LocalExecutionGateway::completeResearchPage(const Task &task, ResearchPage state) {
    constexpr qsizetype maxPageRows = 32;
    constexpr qsizetype maxPageBytes = 2200;
    constexpr qsizetype maxCursors = 8;
    const bool listing = task.tool == "list_files";
    const auto rows = state.snapshot.value("rows").toArray();
    auto payload = state.snapshot;
    payload.remove("rows");
    QJsonArray page;
    qsizetype bytes = 0;
    for (; state.offset < rows.size() && page.size() < maxPageRows; ++state.offset) {
        auto item = rows.at(state.offset).toObject();
        auto itemBytes = QJsonDocument(item).toJson(QJsonDocument::Compact).size() + 1;
        if (listing && itemBytes > maxPageBytes) {
            // For very deep paths the name plus the returned directory still
            // identifies the entry. Keep the row rather than cutting its text.
            item.remove("relativePath");
            itemBytes = QJsonDocument(item).toJson(QJsonDocument::Compact).size() + 1;
        }
        if (!page.isEmpty() && bytes + itemBytes > maxPageBytes) break;
        page.append(item);
        bytes += itemBytes;
    }
    payload.insert("page", state.page);
    payload.insert("returned", page.size());
    payload.insert(listing ? "count" : "matchCount", page.size());
    payload.insert(listing ? "entries" : "matches", page);
    const bool hasMore = state.offset < rows.size();
    QString nextCursor;
    if (hasMore) {
        while (m_researchPageOrder.size() >= maxCursors)
            m_researchPages.remove(m_researchPageOrder.takeFirst());
        nextCursor = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ++state.page;
        m_researchPages.insert(nextCursor, std::move(state));
        m_researchPageOrder.append(nextCursor);
    }
    payload.insert("hasMore", hasMore);
    payload.insert("nextCursor", nextCursor);
    complete(task, {{"state", "SUCCEEDED"}, {"code", listing ? "OK" : "RESEARCH_FILES_FOUND"}, {"data", payload}});
}
void LocalExecutionGateway::complete(const Task &task, const QJsonObject &event) {
    auto data = event.value("data").toObject();
    if (task.tool == "list_files" && !m_softwareResearch) {
        QJsonArray entries;
        const auto scope = task.request.value("arguments").toObject().value("scope").toString("software");
        const auto root = m_healthProbe ? evidenceRoot(scope) : m_root;
        for (const auto &value : data.value("entries").toArray()) {
            auto entry = value.toObject(); const auto path = entry.value("path").toString();
            if (root.isEmpty() || entry.value("hidden").toBool() || entry.value("symbolicLink").toBool() || sensitive(path) || !within(path, root)) continue;
            entry.remove("path"); entries.append(entry);
        }
        data.insert("entries", entries); data.insert("count", entries.size()); data.remove("path");
    }
    if (task.tool == "read_text") data.remove("path");
    if (m_healthProbe && task.tool == "run_program") {
        // Runtime stdout/stderr is untrusted and can contain machine paths or secrets;
        // only status facts are sent to the model during availability detection.
        data = QJsonObject{{"exitCode", data.value("exitCode")}, {"exitStatus", data.value("exitStatus")},
            {"producedOutput", !data.value("stdout").toString().trimmed().isEmpty() || !data.value("stderr").toString().trimmed().isEmpty()}};
    }
    const bool binary = task.tool == "read_text" && (data.value("encoding").toString() == "BASE64" || data.value("content").toString().contains(QChar::ReplacementCharacter));
    if (binary) data = {{"reason", "BINARY_OR_UNKNOWN_ENCODING"}};
    const bool ok = event.value("state").toString() == "SUCCEEDED" && !binary;
    QJsonObject result{{"ok", ok}, {"state", event.value("state")}, {"code", event.value("code")},
        {"message", event.value("message")}, {"data", data}, {"evidenceId", task.evidenceId},
        {"taskId", task.taskId}, {"tool", task.tool},
        {"request", task.request},
        {"actualOsExecutor", m_runtime->authorityOsExecutor()}, {"completedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    if (m_healthProbe && task.tool == "run_program")
        result.insert("message", ok ? tr("诊断程序正常退出") : tr("诊断程序未正常完成"));
    if (QJsonDocument(result).toJson(QJsonDocument::Compact).size() > 160 * 1024)
        result.insert("data", QJsonObject{{"truncated", true}, {"reason", "TOOL_RESULT_LIMIT"}});
    if (binary) { result.insert("state", "FAILED"); result.insert("code", "TEXT_ENCODING_UNSUPPORTED"); result.insert("message", tr("该文件不是可确认的 UTF-8 文本，不发送二进制内容")); }
    auto localProof = result;
    if (m_softwareResearch && ok && task.tool == "check_files")
        localProof.insert("localVerifiedPaths", event.value("localVerifiedPaths"));
    m_evidence.insert(task.evidenceId, localProof); emit toolResult(task.jobId, task.correlationId, result);
}
void LocalExecutionGateway::cancel() {
    m_cancelling = true; m_approval = {};
    if (m_researchCancel) {
        m_researchCancel->store(true, std::memory_order_relaxed);
        m_researchCancel.reset();
    }
    m_researchPages.clear(); m_researchPageOrder.clear();
    for (const auto &id : m_tasks.keys()) {
        if (m_runtime->ownsLocalTask(id)) m_runtime->cancelTask(id);
        else m_tasks.remove(id); // Identity changes may already have retired the old Runtime tasks.
    }
    emit statusChanged(status());
}
void LocalExecutionGateway::end() {
    m_jobId.clear(); m_root.clear(); m_entry.clear(); m_healthFile.clear(); m_softwareName.clear();
    m_researchRoots.clear(); m_researchExclusions.clear(); m_seenCorrelations.clear();
    m_evidence = {}; m_toolCount = 0;
    m_healthProbe = false; m_allowExecution = false; m_softwareResearch = false;
    m_metadataOnly = false; m_hadInstallLocation = false; m_launchBlocked = false;
    cancel();
}
bool LocalExecutionGateway::approve(const QString &taskId) {
    if (m_cancelling || !m_tasks.contains(taskId) || m_approval.value("taskId").toString() != taskId) return false;
    m_approval = {}; m_runtime->approveTask(taskId); return true;
}
QJsonObject LocalExecutionGateway::status() const {
    return {{"jobId", m_jobId}, {"activeTools", m_tasks.size()}, {"toolCount", m_toolCount}, {"cancelling", m_cancelling}, {"approval", m_approval}};
}
