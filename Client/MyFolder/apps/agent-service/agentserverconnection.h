#ifndef AGENTSERVERCONNECTION_H
#define AGENTSERVERCONNECTION_H

#include <QJsonObject>
#include <QObject>
#include <QQueue>
#include <QTimer>
#include <QWebSocket>

#include "../../libs/secure-ipc/securecredentialstore.h"

class AgentServerConnection : public QObject
{
    Q_OBJECT

public:
    explicit AgentServerConnection(const QString &configurationPath = QString(),
                                   SecureCredentialStore::Scope credentialScope
                                           = SecureCredentialStore::Scope::CurrentUser,
                                   const QString &connectionRole = QStringLiteral("SESSION_AGENT"),
                                   QObject *parent = nullptr);

    void start();
    bool configure(const QString &baseUrl, const QString &deviceId, const QString &deviceToken);
    bool configureTransient(const QString &baseUrl, const QString &deviceId,
                            const QString &deviceToken);
    bool clearCredentials();
    QString createMachineProvisioningPackage(QString *errorMessage = nullptr);
    bool send(const QString &action, const QJsonValue &payload = QJsonObject());
    QString state() const { return m_state; }
    QString lastError() const { return m_lastError; }
    bool connected() const { return m_socket.state() == QAbstractSocket::ConnectedState; }
    QString endpoint() const { return m_baseUrl; }

signals:
    void credentialsAvailable(const QString &deviceId, const QString &deviceToken);
    void messageReceived(const QString &action, const QJsonObject &payload);
    void statusChanged(const QJsonObject &status);
    void connectedReady();

private:
    struct PendingMessage { QString action; QJsonValue payload; };
    void open();
    bool configureImpl(const QString &baseUrl, const QString &deviceId,
                       const QString &deviceToken, bool persistent);
    void reconnectLater();
    void setState(const QString &state, const QString &error = QString());
    void loadConfiguration();
    bool removeConfiguration(QString *errorMessage = nullptr) const;
    QString configurationPath() const;
    QUrl socketUrl() const;

    QWebSocket m_socket;
    QTimer m_heartbeatTimer;
    QTimer m_heartbeatAckTimer;
    QTimer m_connectTimer;
    QTimer m_reconnectTimer;
    QString m_baseUrl;
    QString m_deviceId;
    QString m_deviceToken;
    QString m_configurationPath;
    SecureCredentialStore::Scope m_credentialScope;
    QString m_connectionRole;
    QString m_state = "UNCONFIGURED";
    QString m_lastError;
    int m_reconnectAttempt = 0;
    bool m_started = false;
    bool m_configurationProvided = false;
    bool m_transientConfiguration = false;
    QQueue<PendingMessage> m_pending;
};

#endif
