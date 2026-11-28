#ifndef DESKTOPAGENTHOST_H
#define DESKTOPAGENTHOST_H

#include "../../libs/secure-ipc/agentipcserver.h"
#include "../../libs/desktop/desktopwindowadapter.h"

#include <QDateTime>

class QLocalSocket;

class DesktopAgentHost : public QObject
{
    Q_OBJECT

public:
    explicit DesktopAgentHost(QObject *parent = nullptr);
    bool start(const QString &serverName, const QByteArray &secret);
    QString lastError() const { return m_ipc.lastError(); }

private:
    void handleRequest(QLocalSocket *socket, const QString &requestId,
                       const QString &action, const QJsonObject &payload);
    QJsonObject sessionInfo() const;
    static QString actualOsExecutor();
    static QString currentSessionId();

    AgentIpcServer m_ipc;
    DesktopWindowAdapter m_windows;
    QDateTime m_startedAt = QDateTime::currentDateTimeUtc();
};

#endif
