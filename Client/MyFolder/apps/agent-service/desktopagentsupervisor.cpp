#include "desktopagentsupervisor.h"

#include "../../libs/secure-ipc/localagentpaths.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QUuid>

#include <algorithm>

DesktopAgentSupervisor::DesktopAgentSupervisor(QObject *parent)
    : QObject(parent)
{
    m_reconnectTimer.setSingleShot(true);
    m_healthTimer.setInterval(5000);
    connect(&m_reconnectTimer, &QTimer::timeout, this, &DesktopAgentSupervisor::connectSocket);
    connect(&m_healthTimer, &QTimer::timeout, this, &DesktopAgentSupervisor::requestSessionInfo);
    connect(&m_socket, &QLocalSocket::connected, this, &DesktopAgentSupervisor::authenticate);
    connect(&m_socket, &QLocalSocket::readyRead, this, &DesktopAgentSupervisor::readFrames);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        m_authenticated = false;
        m_healthTimer.stop();
        failPendingRequests("DESKTOP_AGENT_DISCONNECTED", tr("Desktop Agent IPC 已断开"));
        if (!m_manualStop) {
            updateStatus("RECONNECTING", "DESKTOP_AGENT_DISCONNECTED",
                         tr("Desktop Agent IPC 已断开"));
            scheduleReconnect();
        }
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this,
            [this](QLocalSocket::LocalSocketError) {
        if (m_manualStop) return;
        if (!m_launchAttempted) launchProcess();
        if (!m_authenticated)
            updateStatus("CONNECTING", "DESKTOP_AGENT_CONNECT_FAILED", m_socket.errorString());
        scheduleReconnect();
    });
    connect(&m_process, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus) {
        m_ownsProcess = false;
        if (m_manualStop) return;
        updateStatus("OFFLINE", "DESKTOP_AGENT_EXITED",
                     tr("Desktop Agent 已退出，退出码 %1").arg(exitCode));
        m_launchAttempted = false;
        scheduleReconnect();
    });
}

DesktopAgentSupervisor::~DesktopAgentSupervisor()
{
    stop();
}

void DesktopAgentSupervisor::start()
{
    if (!m_manualStop) return;
    QString error;
    if (m_serverName.isEmpty()) m_serverName = LocalAgentPaths::desktopServerName();
    if (m_secret.isEmpty()) m_secret = LocalAgentPaths::loadOrCreateDesktopSecret(&error);
    if (m_secretFilePath.isEmpty())
        m_secretFilePath = LocalAgentPaths::desktopSecretFilePath();
    if (m_secret.size() < 32) {
        updateStatus("FAILED", "DESKTOP_AGENT_SECRET_FAILED", error);
        return;
    }
    m_manualStop = false;
    m_launchAttempted = false;
    m_reconnectAttempt = 0;
    updateStatus("STARTING");
    connectSocket();
}

void DesktopAgentSupervisor::configureEndpoint(const QString &serverName,
                                               const QByteArray &secret,
                                               const QString &secretFilePath)
{
    if (!m_manualStop) return;
    m_serverName = serverName.trimmed();
    m_secret = secret;
    m_secretFilePath = secretFilePath;
}

void DesktopAgentSupervisor::stop()
{
    m_manualStop = true;
    m_reconnectTimer.stop();
    m_healthTimer.stop();
    if (m_authenticated && m_ownsProcess) sendRequest("agent.shutdown");
    m_socket.abort();
    m_authenticated = false;
    failPendingRequests("DESKTOP_AGENT_STOPPED", tr("Desktop Agent 已停止"));
    if (m_ownsProcess && m_process.state() != QProcess::NotRunning) {
        if (!m_process.waitForFinished(1000)) {
            m_process.terminate();
            if (!m_process.waitForFinished(1000)) {
                m_process.kill();
                m_process.waitForFinished(1000);
            }
        }
    }
    m_ownsProcess = false;
    updateStatus("STOPPED");
}

void DesktopAgentSupervisor::restart()
{
    stop();
    start();
}

void DesktopAgentSupervisor::connectSocket()
{
    if (m_manualStop || m_socket.state() == QLocalSocket::ConnectedState
            || m_socket.state() == QLocalSocket::ConnectingState) return;
    m_socket.abort();
    m_socket.connectToServer(m_serverName);
}

void DesktopAgentSupervisor::authenticate()
{
    updateStatus("AUTHENTICATING");
    const QJsonObject request{
        {"protocolVersion", 2},
        {"requestId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"action", "session.open"},
        {"sessionSecret", QString::fromUtf8(m_secret)}
    };
    m_authRequestId = request.value("requestId").toString();
    m_socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + "\n");
    m_socket.flush();
}

void DesktopAgentSupervisor::readFrames()
{
    m_buffer.append(m_socket.readAll());
    if (m_buffer.size() > 1024 * 1024) {
        updateStatus("FAILED", "DESKTOP_AGENT_FRAME_TOO_LARGE",
                     tr("Desktop Agent IPC 响应超过 1 MiB"));
        m_socket.abort();
        return;
    }
    qsizetype newline = -1;
    while ((newline = m_buffer.indexOf('\n')) >= 0) {
        const QByteArray bytes = m_buffer.left(newline).trimmed();
        m_buffer.remove(0, newline + 1);
        const QJsonDocument document = QJsonDocument::fromJson(bytes);
        if (document.isObject()) processFrame(document.object());
    }
}

void DesktopAgentSupervisor::processFrame(const QJsonObject &frame)
{
    const QString requestId = frame.value("requestId").toString();
    if (requestId == m_authRequestId) {
        if (!frame.value("ok").toBool()) {
            updateStatus("FAILED", frame.value("code").toString(), frame.value("message").toString());
            m_socket.abort();
            return;
        }
        m_authenticated = true;
        m_reconnectAttempt = 0;
        m_healthTimer.start();
        requestSessionInfo();
        return;
    }
    if (requestId == m_sessionInfoRequestId) {
        if (!frame.value("ok").toBool()) {
            updateStatus("DEGRADED", frame.value("code").toString(), frame.value("message").toString());
            return;
        }
        updateStatus("ONLINE", QString(), QString(), frame.value("data").toObject());
        return;
    }
    const QString correlationId = m_pendingRequests.take(requestId);
    if (!correlationId.isEmpty()) {
        emit requestCompleted(correlationId, frame.value("ok").toBool(),
                              frame.value("code").toString(),
                              frame.value("message").toString(),
                              frame.value("data").toObject());
    }
}

bool DesktopAgentSupervisor::request(const QString &correlationId, const QString &action,
                                     const QJsonObject &payload)
{
    if (!m_authenticated || correlationId.isEmpty() || action.isEmpty()) return false;
    const QString requestId = sendRequest(action, payload);
    if (requestId.isEmpty()) return false;
    m_pendingRequests.insert(requestId, correlationId);
    QTimer::singleShot(10000, this, [this, requestId] {
        const QString pendingCorrelation = m_pendingRequests.take(requestId);
        if (!pendingCorrelation.isEmpty()) {
            emit requestCompleted(pendingCorrelation, false, "DESKTOP_AGENT_TIMEOUT",
                                  tr("等待 Desktop Agent 响应超时"), QJsonObject());
        }
    });
    return true;
}

void DesktopAgentSupervisor::failPendingRequests(const QString &code, const QString &message)
{
    const auto pending = m_pendingRequests;
    m_pendingRequests.clear();
    for (const QString &correlationId : pending)
        emit requestCompleted(correlationId, false, code, message, QJsonObject());
}

void DesktopAgentSupervisor::launchProcess()
{
    m_launchAttempted = true;
    QString executable = QCoreApplication::applicationDirPath() + "/MyFolderDesktopAgent";
#ifdef Q_OS_WIN
    executable += ".exe";
#endif
    if (!QFileInfo::exists(executable)) {
        updateStatus("FAILED", "DESKTOP_AGENT_NOT_FOUND",
                     tr("未找到 MyFolderDesktopAgent 可执行文件"));
        return;
    }
    m_process.setProgram(executable);
    m_process.setArguments({"--server-name", m_serverName,
                            "--secret-file", m_secretFilePath});
    m_process.setWorkingDirectory(QCoreApplication::applicationDirPath());
    m_process.start();
    if (!m_process.waitForStarted(1000)) {
        updateStatus("FAILED", "DESKTOP_AGENT_START_FAILED", m_process.errorString());
        return;
    }
    m_ownsProcess = true;
    updateStatus("CONNECTING", QString(), tr("Desktop Agent 进程已启动"),
                 QJsonObject{{"pid", static_cast<qint64>(m_process.processId())}});
}

void DesktopAgentSupervisor::requestSessionInfo()
{
    if (!m_authenticated) return;
    m_sessionInfoRequestId = sendRequest("desktop.session.info");
}

void DesktopAgentSupervisor::scheduleReconnect()
{
    if (m_manualStop || m_reconnectTimer.isActive()) return;
    m_reconnectTimer.start(std::min(2000, 100 + (++m_reconnectAttempt * 100)));
}

void DesktopAgentSupervisor::updateStatus(const QString &state, const QString &code,
                                          const QString &message, const QJsonObject &details)
{
    QJsonObject next = details;
    next.insert("state", state);
    next.insert("code", code);
    next.insert("message", message);
    next.insert("observedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    if (next == m_status) return;
    m_status = next;
    emit statusChanged(m_status);
}

QString DesktopAgentSupervisor::sendRequest(const QString &action, const QJsonObject &payload)
{
    if (!m_authenticated) return {};
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QJsonObject request{{"protocolVersion", 2}, {"requestId", requestId},
                              {"action", action}, {"payload", payload}};
    m_socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + "\n");
    m_socket.flush();
    return requestId;
}
