#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <atomic>
#include <memory>

namespace SoftwareCatalog {
// Connections are created and removed in the calling worker thread, never shared across threads.
QJsonObject load(const QString &databasePath);
QJsonObject update(const QString &databasePath, const QJsonObject &inventory, const QJsonObject &scan,
                   const std::shared_ptr<std::atomic_bool> &cancelled);
QString instanceId(const QJsonObject &record);
}
