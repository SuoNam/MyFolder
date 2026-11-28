#include "localagentpaths.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>

namespace {
QByteArray loadOrCreate(const QString &path, const QString &directoryError, QString *errorMessage)
{
    QFile existing(path);
    if (existing.open(QIODevice::ReadOnly)) {
        const QByteArray value = existing.readAll().trimmed();
        if (value.size() >= 32) return value;
    }

    QByteArray random;
    random.reserve(48);
    for (int index = 0; index < 6; ++index) {
        const quint64 value = QRandomGenerator::system()->generate64();
        random.append(reinterpret_cast<const char *>(&value), sizeof(value));
    }
    const QByteArray secret = random.toBase64(QByteArray::Base64UrlEncoding
                                               | QByteArray::OmitTrailingEquals);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (errorMessage) *errorMessage = directoryError;
        return {};
    }
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) {
        if (errorMessage) *errorMessage = output.errorString();
        return {};
    }
    output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    output.write(secret);
    if (!output.commit()) {
        if (errorMessage) *errorMessage = output.errorString();
        return {};
    }
    return secret;
}

QString userIdentity()
{
    const QByteArray identity = QCryptographicHash::hash(
            QDir::homePath().toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return QString::fromLatin1(identity);
}
}

QString LocalAgentPaths::serverName()
{
    return QStringLiteral("MyFolder.AgentService.v2.") + userIdentity();
}

QString LocalAgentPaths::secretFilePath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
            .filePath("MyFolder/AgentService/ipc-session.secret");
}

QByteArray LocalAgentPaths::loadOrCreateSecret(QString *errorMessage)
{
    return loadOrCreate(secretFilePath(), QStringLiteral("无法创建 Agent Service 配置目录"),
                        errorMessage);
}

QString LocalAgentPaths::desktopServerName()
{
    return QStringLiteral("MyFolder.DesktopAgent.v2.") + userIdentity();
}

QString LocalAgentPaths::desktopSecretFilePath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
            .filePath("MyFolder/AgentService/desktop-ipc-session.secret");
}

QByteArray LocalAgentPaths::loadOrCreateDesktopSecret(QString *errorMessage)
{
    return loadOrCreate(desktopSecretFilePath(),
                        QStringLiteral("无法创建 Desktop Agent 配置目录"), errorMessage);
}

QString LocalAgentPaths::machineCredentialFilePath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
            .filePath("MyFolder/AgentService/machine-agent-credential.bin");
}
