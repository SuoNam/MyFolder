#pragma once

#include "../perception/scopedscanner.h"
#include <QDir>
#include <QFileInfo>

namespace AutomaticResearchPolicy {
inline QString absoluteLocalPath(const QString &value)
{
    const auto path = QDir::fromNativeSeparators(value.trimmed());
    if (path.size() > 2048 || path.contains(QChar::Null) || !QDir::isAbsolutePath(path)
        || path.startsWith("//") || path.startsWith(":/")) return {};
    return QDir::cleanPath(path);
}

inline constexpr auto pathCase =
#ifdef Q_OS_WIN
    Qt::CaseInsensitive;
#else
    Qt::CaseSensitive;
#endif

inline QString verifiedDirectory(const QString &value)
{
    const auto path = absoluteLocalPath(value);
    if (path.isEmpty() || QDir(path).isRoot() || path.compare(QDir::homePath(), pathCase) == 0) return {};
#ifdef Q_OS_WIN
    const auto windows = absoluteLocalPath(qEnvironmentVariable("SystemRoot"));
    if (!windows.isEmpty() && (path.compare(windows, pathCase) == 0 || path.startsWith(windows + '/', pathCase))) return {};
#endif
    const QFileInfo info(path);
    if (!info.isDir() || !info.isReadable() || ScopedScanner::isLinkedPath(path)) return {};
    return path;
}

inline bool genericDirectory(const QString &path)
{
#ifdef Q_OS_WIN
    const QStringList shared{qEnvironmentVariable("ProgramW6432"), qEnvironmentVariable("ProgramFiles"),
        qEnvironmentVariable("ProgramFiles(x86)"), qEnvironmentVariable("ProgramData")};
#else
    const QStringList shared{"/usr", "/usr/local", "/bin", "/sbin", "/lib", "/lib64", "/usr/bin", "/usr/sbin",
        "/usr/share", "/usr/lib", "/usr/lib64", "/usr/local/bin", "/usr/local/sbin", "/usr/local/share", "/usr/local/lib", "/opt"};
#endif
    for (const auto &item : shared) {
        const auto root = absoluteLocalPath(item);
        if (!root.isEmpty() && path.compare(root, pathCase) == 0) return true;
    }
    return false;
}

inline QString softwareDirectory(const QJsonObject &software)
{
    const auto installed = verifiedDirectory(software.value("installLocation").toString());
    if (!installed.isEmpty() && !genericDirectory(installed)) return installed;

    // A recorded executable/file gives a concrete local anchor even if the
    // registered installation directory is missing or only a generic folder.
    const auto entry = absoluteLocalPath(software.value("entryPath").toString());
    if (entry.isEmpty()) return {};
    const QFileInfo info(entry);
    if (!info.isFile() || !info.isReadable() || ScopedScanner::isLinkedPath(entry)) return {};
    const auto parent = verifiedDirectory(info.absolutePath());
    // Do not promote a shared directory to the private `software` scope:
    // LIST/FIND on that scope allow inspection at its root.
    return genericDirectory(parent) ? QString() : parent;
}

inline bool hasApprovedLocalAnchor(const QJsonArray &gatewayScopes)
{
    if (gatewayScopes.contains("software")) return true;
    for (int index = 1; index <= 16; ++index)
        if (gatewayScopes.contains(QStringLiteral("scan_%1").arg(index))) return true;
    return false;
}
}
