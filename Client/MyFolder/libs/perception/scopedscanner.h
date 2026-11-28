#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <atomic>
#include <functional>
#include <memory>

struct ScanOptions {
    QStringList roots;
    QStringList exclusions;
    int maxEntries = 20000;
    int maxCandidates = 500;
    int maxDurationMs = 30000;
    int maxDepth = 24;
    bool includePathTools = false;
    static bool parse(const QJsonObject &json, ScanOptions *options, QString *error);
    QJsonObject toJson() const;
};

namespace ScopedScanner {
using Progress = std::function<void(const QJsonObject &)>;
QJsonObject scan(const ScanOptions &options, const std::shared_ptr<std::atomic_bool> &cancelled,
                 const Progress &progress = {});
bool isLinkedPath(const QString &path);
}
