#include "scopedscanner.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
QString normalized(QString path) { return QDir::cleanPath(QDir::fromNativeSeparators(path)); }
bool within(const QString &path, const QString &root)
{
#ifdef Q_OS_WIN
    constexpr auto cs = Qt::CaseInsensitive;
#else
    constexpr auto cs = Qt::CaseSensitive;
#endif
    return path.compare(root, cs) == 0 || path.startsWith(root.endsWith('/') ? root : root + '/', cs);
}
const QSet<QString> ignoredNames{ ".git", ".hg", ".svn", ".ssh", ".gnupg", ".aws", ".azure",
    ".config", ".cache", "node_modules", "__pycache__", ".venv", "venv", "cache", "caches",
    "$recycle.bin", "system volume information", "credentials", "secrets" };
QString candidateKind(const QFileInfo &info)
{
    const auto name = info.fileName().toLower();
    if (name == "package.json" || name == "pyproject.toml" || name == "cmakelists.txt"
            || name == "environment.yml" || name == "environment.yaml") return "PROJECT_MANIFEST";
    const auto suffix = info.suffix().toLower();
    if (QStringList{"exe", "com", "cmd", "bat", "ps1", "sh", "appimage"}.contains(suffix)) return "EXECUTABLE";
#ifndef Q_OS_WIN
    if (info.isExecutable()) return "EXECUTABLE";
#endif
    return {};
}
}

bool ScanOptions::parse(const QJsonObject &json, ScanOptions *options, QString *error)
{
    auto reject = [&](const QString &message) { if (error) *error = message; return false; };
    const QSet<QString> fields{"roots", "exclusions", "maxEntries", "maxCandidates", "maxDurationMs", "maxDepth", "includePathTools"};
    for (auto it = json.begin(); it != json.end(); ++it) if (!fields.contains(it.key()))
        return reject(QStringLiteral("扫描配置包含未知字段"));
    ScanOptions result;
    for (const auto &field : {QString("roots"), QString("exclusions")}) {
        if (json.contains(field) && !json.value(field).isArray()) return reject(QStringLiteral("扫描路径必须是数组"));
        const auto paths = json.value(field).toArray();
        if (paths.size() > (field == "roots" ? 16 : 64)) return reject(QStringLiteral("扫描根或排除路径数量过多"));
        for (const auto &value : paths) {
            if (!value.isString() || value.toString().isEmpty() || value.toString().size() > 1024
                    || value.toString().contains(QChar::Null) || !QDir::isAbsolutePath(value.toString()))
                return reject(QStringLiteral("请提供有效的绝对目录路径"));
            auto &list = field == "roots" ? result.roots : result.exclusions;
            const auto path = normalized(value.toString());
#ifdef Q_OS_WIN
            if (path.startsWith("//")) return reject(QStringLiteral("扫描不接受网络共享路径"));
#endif
            if (!list.contains(path)) list.append(path);
        }
    }
    auto number = [&](const QString &key, int &target, int minimum, int maximum) {
        if (!json.contains(key)) return true;
        const auto value = json.value(key);
        const double n = value.toDouble(-1);
        if (!value.isDouble() || n < minimum || n > maximum || n != int(n)) return false;
        target = int(n); return true;
    };
    if (!number("maxEntries", result.maxEntries, 1, 100000)
            || !number("maxCandidates", result.maxCandidates, 1, 2000)
            || !number("maxDurationMs", result.maxDurationMs, 10, 120000)
            || !number("maxDepth", result.maxDepth, 0, 64)) return reject(QStringLiteral("扫描预算超出允许范围"));
    if (json.contains("includePathTools") && !json.value("includePathTools").isBool())
        return reject(QStringLiteral("PATH 采集开关必须是布尔值"));
    result.includePathTools = json.value("includePathTools").toBool();
    *options = result;
    return true;
}
QJsonObject ScanOptions::toJson() const
{
    return {{"roots", QJsonArray::fromStringList(roots)}, {"exclusions", QJsonArray::fromStringList(exclusions)},
        {"maxEntries", maxEntries}, {"maxCandidates", maxCandidates}, {"maxDurationMs", maxDurationMs},
        {"maxDepth", maxDepth}, {"includePathTools", includePathTools}};
}
bool ScopedScanner::isLinkedPath(const QString &path)
{
    QString current = normalized(QFileInfo(path).absoluteFilePath());
    while (!current.isEmpty()) {
        if (QFileInfo(current).isSymLink()) return true;
#ifdef Q_OS_WIN
        const auto native = QDir::toNativeSeparators(current);
        const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#endif
        const QString parent = normalized(QFileInfo(current).absolutePath());
        if (parent == current) break;
        current = parent;
    }
    return false;
}
QJsonObject ScopedScanner::scan(const ScanOptions &options, const std::shared_ptr<std::atomic_bool> &cancelled,
                              const Progress &progress)
{
    QElapsedTimer timer, notified;
    timer.start(); notified.start();
    QJsonArray roots, candidates, issues;
    QSet<QString> visited, seenCandidates;
    int entries = 0, skipped = 0, candidateBytes = 0;
    bool truncated = false;
    struct Pending { QString directory; QString root; int depth; bool pathOnly; };
    QList<Pending> pending;
    auto addRoot = [&](const QString &path, bool pathOnly) {
        const QFileInfo info(path);
        if (!info.isDir() || isLinkedPath(path) || info.isHidden() || ignoredNames.contains(info.fileName().toLower())) {
            if (issues.size() < 64) issues.append(QJsonObject{{"path", path}, {"code", "ROOT_UNAVAILABLE_OR_LINKED"}});
            return;
        }
        const QString canonical = normalized(info.canonicalFilePath());
        if (canonical.isEmpty()) return;
        for (const auto &excluded : options.exclusions) if (within(canonical, excluded)) return;
        if (!pathOnly) roots.append(canonical);
        pending.append({canonical, canonical, 0, pathOnly});
    };
    for (const auto &path : options.roots) if (!cancelled->load()) addRoot(path, false);
    if (options.includePathTools && !cancelled->load()) {
        const auto paths = qEnvironmentVariable("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
        int accepted = 0;
        for (const auto &path : paths) {
            // A relative PATH entry must not silently enlarge the user's selected scope.
            if (++accepted > 128) { truncated = true; break; }
            if (QDir::isAbsolutePath(path) && path.size() <= 1024) addRoot(normalized(path), true);
        }
    }
    auto limited = [&] {
        if (cancelled->load()) return true;
        if (entries >= options.maxEntries || timer.elapsed() >= options.maxDurationMs) { truncated = true; return true; }
        return false;
    };
    while (!pending.isEmpty() && !limited()) {
        const auto directory = pending.takeLast();
        const auto visitKey = directory.directory + (directory.pathOnly ? "|PATH" : "|SCAN");
        if (visited.contains(visitKey)) continue;
        visited.insert(visitKey);
        if (isLinkedPath(directory.directory)) { ++skipped; continue; }
        const auto canonical = normalized(QFileInfo(directory.directory).canonicalFilePath());
        if (!within(canonical, directory.root) || canonical.isEmpty()) { ++skipped; continue; }
        if (!QFileInfo(canonical).isReadable()) {
            if (issues.size() < 64) issues.append(QJsonObject{{"path", canonical}, {"code", "DIRECTORY_NOT_READABLE"}});
            continue;
        }
        QDirIterator it(canonical, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        while (!limited() && it.hasNext()) {
            const auto info = it.nextFileInfo();
            ++entries;
            const auto path = normalized(info.absoluteFilePath());
            if (progress && notified.elapsed() >= 100) {
                progress({{"entriesVisited", entries}, {"candidatesFound", candidates.size()}, {"elapsedMs", timer.elapsed()}});
                notified.restart();
            }
            if (path.size() > 1024) { truncated = true; ++skipped; continue; }
            if (ignoredNames.contains(info.fileName().toLower()) || info.isHidden() || isLinkedPath(path)) { ++skipped; continue; }
            bool excluded = false;
            for (const auto &exclude : options.exclusions) if (within(path, exclude)) { excluded = true; break; }
            if (excluded) { ++skipped; continue; }
            if (!within(normalized(info.canonicalFilePath()), directory.root)) { ++skipped; continue; }
            if (info.isDir()) {
                if (directory.pathOnly) continue;
                if (directory.depth < options.maxDepth && pending.size() < options.maxEntries)
                    pending.append({path, directory.root, directory.depth + 1, false});
                else { truncated = true; ++skipped; }
                continue;
            }
            if (!info.isFile()) continue;
            const auto kind = candidateKind(info);
            if (kind.isEmpty() || (directory.pathOnly && kind != "EXECUTABLE") || seenCandidates.contains(path)) continue;
            QJsonObject row{{"name", info.completeBaseName().left(512)}, {"version", ""}, {"publisher", ""},
                {"installLocation", info.absolutePath().left(1024)}, {"entryPath", path.left(1024)},
                {"source", directory.pathOnly ? "PATH" : "SCOPED_SCAN"}, {"sourceKey", path.left(1024)},
                {"architecture", ""}, {"discoveryState", "CANDIDATE"}, {"availability", "UNKNOWN"},
                {"candidateKind", kind}, {"scanRoot", directory.root}, {"sizeBytes", info.size()},
                {"modifiedAt", info.lastModified().toUTC().toString(Qt::ISODateWithMs)}};
            row.insert("softwareId", QString::fromLatin1(QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha256).toHex()));
            const int bytes = QJsonDocument(row).toJson(QJsonDocument::Compact).size();
            if (candidates.size() >= options.maxCandidates || bytes + candidateBytes > 256 * 1024) {
                truncated = true; pending.clear(); break;
            }
            candidateBytes += bytes;
            candidates.append(row); seenCandidates.insert(path);
        }
    }
    return {{"schemaVersion", "1.0"}, {"collectedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"status", cancelled->load() ? "CANCELLED" : truncated || !issues.isEmpty() ? "PARTIAL" : "READY"},
        {"roots", roots}, {"configuration", options.toJson()}, {"candidates", candidates},
        {"entriesVisited", entries}, {"skippedEntries", skipped}, {"truncated", truncated},
        {"durationMs", timer.elapsed()}, {"issues", issues}};
}
