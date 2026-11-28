#include "machinecredentialpackage.h"

#include <QDir>
#include <QFileInfo>
#include <QUrl>
#include <QUuid>

namespace {
constexpr auto FormatName = "MYFOLDER_WINDOWS_SERVICE_PROVISIONING";

void setError(QString *target, const QString &message)
{
    if (target) *target = message;
}

QString normalizedBaseUrl(const QString &value)
{
    QUrl url(value.trimmed());
    if (!url.isValid() || (url.scheme() != "https" && url.scheme() != "wss")
            || url.host().isEmpty() || !url.userInfo().isEmpty()
            || !url.query().isEmpty() || !url.fragment().isEmpty()) return {};
    if (!url.path().isEmpty() && url.path() != "/") return {};
    url.setPath(QString());
    return url.toString(QUrl::FullyEncoded);
}
}

QJsonObject MachineCredentialPackage::create(const QString &baseUrl, const QString &deviceId,
                                              const QString &deviceToken,
                                              const QDateTime &now)
{
    return QJsonObject{
        {"format", FormatName},
        {"version", FormatVersion},
        {"createdAt", now.toUTC().toString(Qt::ISODateWithMs)},
        {"expiresAt", now.toUTC().addSecs(LifetimeSeconds).toString(Qt::ISODateWithMs)},
        {"nonce", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"baseUrl", normalizedBaseUrl(baseUrl)},
        {"deviceId", deviceId.trimmed()},
        {"deviceToken", deviceToken}
    };
}

bool MachineCredentialPackage::validate(const QJsonObject &package, QJsonObject *credentials,
                                         QString *errorMessage, const QDateTime &now)
{
    setError(errorMessage, QString());
    if (package.value("format").toString() != FormatName
            || package.value("version").toInt() != FormatVersion) {
        setError(errorMessage, QStringLiteral("机器凭据配置包格式或版本不受支持"));
        return false;
    }
    const QDateTime createdAt = QDateTime::fromString(package.value("createdAt").toString(),
                                                       Qt::ISODateWithMs);
    const QDateTime expiresAt = QDateTime::fromString(package.value("expiresAt").toString(),
                                                       Qt::ISODateWithMs);
    const QDateTime utcNow = now.toUTC();
    if (!createdAt.isValid() || !expiresAt.isValid() || expiresAt <= createdAt
            || createdAt > utcNow.addSecs(30) || expiresAt < utcNow
            || createdAt.secsTo(expiresAt) > LifetimeSeconds) {
        setError(errorMessage, QStringLiteral("机器凭据配置包已过期或时间范围无效"));
        return false;
    }
    const QString nonce = package.value("nonce").toString();
    const QString baseUrl = normalizedBaseUrl(package.value("baseUrl").toString());
    const QString deviceId = package.value("deviceId").toString().trimmed();
    const QString deviceToken = package.value("deviceToken").toString();
    if (nonce.size() < 32 || baseUrl.isEmpty() || deviceId.isEmpty() || deviceId.size() > 256
            || deviceToken.size() < 16 || deviceToken.size() > 8192) {
        setError(errorMessage, QStringLiteral("机器凭据配置包字段无效"));
        return false;
    }
    if (credentials) {
        *credentials = QJsonObject{{"baseUrl", baseUrl}, {"deviceId", deviceId},
                                   {"deviceToken", deviceToken}};
    }
    return true;
}

QString MachineCredentialPackage::temporaryDirectory()
{
    return QDir::cleanPath(QDir(QDir::tempPath()).filePath("MyFolder-Agent-Provisioning"));
}

bool MachineCredentialPackage::isAllowedTemporaryPath(const QString &path)
{
    const QFileInfo file(path);
    if (!file.exists() || !file.isFile()
            || !file.fileName().startsWith("machine-provision-")
            || file.suffix().compare("bin", Qt::CaseInsensitive) != 0) return false;
    const QString canonicalFile = QDir::fromNativeSeparators(file.canonicalFilePath());
    const QString canonicalRoot = QDir::fromNativeSeparators(
            QFileInfo(temporaryDirectory()).canonicalFilePath());
    if (canonicalFile.isEmpty() || canonicalRoot.isEmpty()) return false;
#ifdef Q_OS_WIN
    constexpr Qt::CaseSensitivity sensitivity = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity sensitivity = Qt::CaseSensitive;
#endif
    return canonicalFile.startsWith(canonicalRoot + '/', sensitivity);
}
