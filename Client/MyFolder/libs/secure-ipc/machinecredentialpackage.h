#ifndef MACHINECREDENTIALPACKAGE_H
#define MACHINECREDENTIALPACKAGE_H

#include <QDateTime>
#include <QJsonObject>
#include <QString>

namespace MachineCredentialPackage {

constexpr int FormatVersion = 1;
constexpr int LifetimeSeconds = 5 * 60;

QJsonObject create(const QString &baseUrl, const QString &deviceId,
                   const QString &deviceToken,
                   const QDateTime &now = QDateTime::currentDateTimeUtc());
bool validate(const QJsonObject &package, QJsonObject *credentials,
              QString *errorMessage = nullptr,
              const QDateTime &now = QDateTime::currentDateTimeUtc());
bool isAllowedTemporaryPath(const QString &path);
QString temporaryDirectory();

}

#endif
