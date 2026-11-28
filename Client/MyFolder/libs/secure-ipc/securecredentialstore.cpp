#include "securecredentialstore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace {
const QByteArray Header("MFCRED2");
const QByteArray Entropy("MyFolder Agent Service credential v2");

void setError(QString *target, const QString &message)
{
    if (target) *target = message;
}

#ifdef Q_OS_WIN
QString windowsError(const QString &prefix)
{
    return prefix + QStringLiteral(" (Windows error %1)").arg(GetLastError());
}
#endif
}

SecureCredentialStore::SecureCredentialStore(QString path, Scope scope)
    : m_path(std::move(path)), m_scope(scope)
{
}

QJsonObject SecureCredentialStore::load(QString *errorMessage) const
{
    setError(errorMessage, QString());
    QFile file(m_path);
    if (!file.exists()) return {};
    if (!file.open(QIODevice::ReadOnly)) {
        setError(errorMessage, file.errorString());
        return {};
    }
    const QByteArray bytes = file.readAll();
    file.close();
    QByteArray plain;
    bool legacyPlaintext = false;
    if (bytes.startsWith(Header)) {
        if (bytes.size() <= Header.size() || bytes.at(Header.size()) != scopeMarker()) {
            setError(errorMessage, QStringLiteral("Agent 凭据作用域不匹配或文件格式无效"));
            return {};
        }
        plain = unprotect(bytes.mid(Header.size() + 1), errorMessage);
        if (plain.isEmpty()) return {};
    } else {
        // v2 early builds wrote this JSON directly. Read it once, then replace it atomically.
        plain = bytes;
        legacyPlaintext = true;
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(plain, &parseError);
    if (!document.isObject()) {
        setError(errorMessage, QStringLiteral("Agent 凭据文件不是有效 JSON：%1")
                 .arg(parseError.errorString()));
        return {};
    }
    const QJsonObject value = document.object();
    if (legacyPlaintext && !save(value, errorMessage)) return {};
    return value;
}

bool SecureCredentialStore::save(const QJsonObject &value, QString *errorMessage) const
{
    setError(errorMessage, QString());
    if (value.isEmpty()) {
        setError(errorMessage, QStringLiteral("拒绝保存空 Agent 凭据"));
        return false;
    }
    const QByteArray bytes = encoded(value, errorMessage);
    return !bytes.isEmpty() && writeBytes(bytes, errorMessage);
}

bool SecureCredentialStore::remove(QString *errorMessage) const
{
    setError(errorMessage, QString());
    if (!QFile::exists(m_path)) return true;
    if (QFile::remove(m_path)) return true;
    setError(errorMessage, QStringLiteral("无法删除 Agent 凭据文件"));
    return false;
}

bool SecureCredentialStore::platformEncryptionAvailable()
{
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

QByteArray SecureCredentialStore::protect(const QByteArray &plain, QString *errorMessage) const
{
#ifdef Q_OS_WIN
    DATA_BLOB input{static_cast<DWORD>(plain.size()),
                    reinterpret_cast<BYTE *>(const_cast<char *>(plain.constData()))};
    DATA_BLOB entropy{static_cast<DWORD>(Entropy.size()),
                      reinterpret_cast<BYTE *>(const_cast<char *>(Entropy.constData()))};
    DATA_BLOB output{};
    DWORD flags = CRYPTPROTECT_UI_FORBIDDEN;
    if (m_scope == Scope::LocalMachine) flags |= CRYPTPROTECT_LOCAL_MACHINE;
    if (!CryptProtectData(&input, L"MyFolder Agent credential", &entropy, nullptr, nullptr,
                          flags, &output)) {
        setError(errorMessage, windowsError(QStringLiteral("Windows DPAPI 加密 Agent 凭据失败")));
        return {};
    }
    QByteArray result(reinterpret_cast<const char *>(output.pbData),
                      static_cast<int>(output.cbData));
    LocalFree(output.pbData);
    return result;
#else
    Q_UNUSED(errorMessage)
    return plain;
#endif
}

QByteArray SecureCredentialStore::unprotect(const QByteArray &cipher, QString *errorMessage) const
{
#ifdef Q_OS_WIN
    DATA_BLOB input{static_cast<DWORD>(cipher.size()),
                    reinterpret_cast<BYTE *>(const_cast<char *>(cipher.constData()))};
    DATA_BLOB entropy{static_cast<DWORD>(Entropy.size()),
                      reinterpret_cast<BYTE *>(const_cast<char *>(Entropy.constData()))};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        setError(errorMessage, windowsError(QStringLiteral("Windows DPAPI 解密 Agent 凭据失败")));
        return {};
    }
    QByteArray result(reinterpret_cast<const char *>(output.pbData),
                      static_cast<int>(output.cbData));
    LocalFree(output.pbData);
    return result;
#else
    Q_UNUSED(errorMessage)
    return cipher;
#endif
}

QByteArray SecureCredentialStore::encoded(const QJsonObject &value, QString *errorMessage) const
{
    const QByteArray plain = QJsonDocument(value).toJson(QJsonDocument::Compact);
    const QByteArray cipher = protect(plain, errorMessage);
    if (cipher.isEmpty()) return {};
    QByteArray result = Header;
    result.append(scopeMarker());
    result.append(cipher);
    return result;
}

bool SecureCredentialStore::writeBytes(const QByteArray &bytes, QString *errorMessage) const
{
    const QString directory = QFileInfo(m_path).absolutePath();
    if (!QDir().mkpath(directory)) {
        setError(errorMessage, QStringLiteral("无法创建 Agent 凭据目录"));
        return false;
    }
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly)) {
        setError(errorMessage, file.errorString());
        return false;
    }
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        setError(errorMessage, file.errorString());
        return false;
    }
    QFile::setPermissions(m_path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

char SecureCredentialStore::scopeMarker() const
{
    return m_scope == Scope::LocalMachine ? 'M' : 'U';
}
