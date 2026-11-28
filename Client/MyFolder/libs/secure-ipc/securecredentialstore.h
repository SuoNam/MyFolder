#ifndef SECURECREDENTIALSTORE_H
#define SECURECREDENTIALSTORE_H

#include <QJsonObject>
#include <QString>

class SecureCredentialStore
{
public:
    enum class Scope { CurrentUser, LocalMachine };

    explicit SecureCredentialStore(QString path, Scope scope = Scope::CurrentUser);

    QJsonObject load(QString *errorMessage = nullptr) const;
    bool save(const QJsonObject &value, QString *errorMessage = nullptr) const;
    bool remove(QString *errorMessage = nullptr) const;

    static bool platformEncryptionAvailable();

private:
    QByteArray protect(const QByteArray &plain, QString *errorMessage) const;
    QByteArray unprotect(const QByteArray &cipher, QString *errorMessage) const;
    QByteArray encoded(const QJsonObject &value, QString *errorMessage) const;
    bool writeBytes(const QByteArray &bytes, QString *errorMessage) const;
    char scopeMarker() const;

    QString m_path;
    Scope m_scope;
};

#endif
