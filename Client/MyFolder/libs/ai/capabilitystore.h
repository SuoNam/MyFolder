#pragma once
#include <QJsonObject>
#include <QHash>
#include <QString>
#include <atomic>
#include <memory>

namespace CapabilityStore {
inline constexpr int AvailabilityPolicyVersion = 4;
QString softwareFingerprint(const QJsonObject &software);
QJsonObject previousExploration(const QString &path, const QJsonObject &catalog, const QJsonObject &software);
QJsonObject load(const QString &path);
QJsonObject resetWithBackup(const QString &path, const QString &resetId);
QJsonObject saveAnalysis(const QString &path, const QJsonObject &context, const QJsonObject &analysis,
                         const QJsonObject &proofs, const std::shared_ptr<std::atomic_bool> &cancelled);
QJsonObject updateAvailability(const QString &path, const QString &id, const QJsonObject &update);
QJsonObject saveProgramAvailability(const QString &path, const QString &softwareId, const QString &fingerprint,
                                    const QJsonObject &proofs, const std::shared_ptr<std::atomic_bool> &cancelled,
                                    const QString &assessment = {});
QJsonObject evidence(const QString &path, const QString &id);
QJsonObject history(const QString &path, const QString &softwareId);
}
