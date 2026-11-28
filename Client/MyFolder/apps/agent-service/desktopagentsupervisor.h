#ifndef DESKTOPAGENTSUPERVISOR_H
#define DESKTOPAGENTSUPERVISOR_H

#include <QJsonObject>
#include <QHash>
#include <QLocalSocket>
#include <QProcess>
#include <QTimer>

class DesktopAgentSupervisor : public QObject
{
    Q_OBJECT

public:
    explicit DesktopAgentSupervisor(QObject *parent = nullptr);
    ~DesktopAgentSupervisor() override;

    void start();
    void stop();
    void restart();
    void configureEndpoint(const QString &serverName, const QByteArray &secret,
                           const QString &secretFilePath = QString());
    QJsonObject status() const { return m_status; }
    bool request(const QString &correlationId, const QString &action,
                 const QJsonObject &payload = QJsonObject());

signals:
    void statusChanged(const QJsonObject &status);
    void requestCompleted(const QString &correlationId, bool ok, const QString &code,
                          const QString &message, const QJsonObject &data);

private:
    void connectSocket();
    void authenticate();
    void readFrames();
    void processFrame(const QJsonObject &frame);
    void launchProcess();
    void requestSessionInfo();
    void scheduleReconnect();
    void failPendingRequests(const QString &code, const QString &message);
    void updateStatus(const QString &state, const QString &code = QString(),
                      const QString &message = QString(), const QJsonObject &details = QJsonObject());
    QString sendRequest(const QString &action, const QJsonObject &payload = QJsonObject());

    QProcess m_process;
    QLocalSocket m_socket;
    QTimer m_reconnectTimer;
    QTimer m_healthTimer;
    QByteArray m_buffer;
    QByteArray m_secret;
    QString m_serverName;
    QString m_secretFilePath;
    QString m_authRequestId;
    QString m_sessionInfoRequestId;
    QHash<QString, QString> m_pendingRequests;
    QJsonObject m_status{{"state", "STOPPED"}};
    int m_reconnectAttempt = 0;
    bool m_authenticated = false;
    bool m_launchAttempted = false;
    bool m_manualStop = true;
    bool m_ownsProcess = false;
};

#endif
