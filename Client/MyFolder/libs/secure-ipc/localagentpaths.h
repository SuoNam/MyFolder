#ifndef LOCALAGENTPATHS_H
#define LOCALAGENTPATHS_H

#include <QByteArray>
#include <QString>

namespace LocalAgentPaths {
QString serverName();
QString secretFilePath();
QByteArray loadOrCreateSecret(QString *errorMessage = nullptr);
QString desktopServerName();
QString desktopSecretFilePath();
QByteArray loadOrCreateDesktopSecret(QString *errorMessage = nullptr);
QString machineCredentialFilePath();
}

#endif
