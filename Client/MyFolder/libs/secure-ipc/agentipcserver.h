#ifndef AGENTIPCSERVER_H
#define AGENTIPCSERVER_H

#include <QHash>
#include <QJsonObject>
#include <QLocalServer>
#include <QSet>
#include <QJsonValue>

class QLocalSocket;

class AgentIpcServer : public QObject
{
    Q_OBJECT

public:
    explicit AgentIpcServer(QObject *parent = nullptr);
    ~AgentIpcServer() override;

    bool start(const QString &serverName, const QByteArray &sessionSecret);
    void stop();
    QString serverName() const { return m_server.serverName(); }
    QString lastError() const { return m_lastError; }
    int authenticatedClientCount() const { return m_authenticated.size(); }
    void sendResponse(QLocalSocket *socket, const QString &requestId, bool ok,
                      const QString &code, const QString &message,
                      const QJsonObject &data = QJsonObject());
    void sendEvent(const QString &action, const QJsonValue &payload);

signals:
    void authenticatedClientConnected();
    void protocolViolation(const QString &code);
    void requestReceived(QLocalSocket *socket, const QString &requestId,
                         const QString &action, const QJsonObject &payload);

private:
    void acceptConnections();
    void readClient(QLocalSocket *socket);
    void processFrame(QLocalSocket *socket, const QByteArray &frame);
    bool constantTimeSecretMatch(const QByteArray &candidate) const;
    bool verifyOperatingSystemPeer(QLocalSocket *socket, qint64 *peerPid,
                                   QString *errorMessage) const;

    QLocalServer m_server;
    QByteArray m_secret;
    QString m_lastError;
    QHash<QLocalSocket *, QByteArray> m_buffers;
    QHash<QLocalSocket *, qint64> m_peerProcessIds;
    QSet<QLocalSocket *> m_authenticated;
};

#endif
