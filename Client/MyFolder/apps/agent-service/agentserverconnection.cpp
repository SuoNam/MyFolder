#include "agentserverconnection.h"
#include "../../libs/secure-ipc/securecredentialstore.h"
#include "../../libs/secure-ipc/machinecredentialpackage.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>

namespace {
constexpr int HeartbeatIntervalMs = 25000;
constexpr int HeartbeatTimeoutMs = 15000;
constexpr int ConnectTimeoutMs = 20000;
constexpr int MaxReconnectDelayMs = 30000;
}

AgentServerConnection::AgentServerConnection(const QString &configurationPath,
                                             SecureCredentialStore::Scope credentialScope,
                                             const QString &connectionRole,
                                             QObject *parent)
    : QObject(parent),
      m_configurationPath(configurationPath),
      m_credentialScope(credentialScope),
      m_connectionRole(connectionRole.trimmed().toUpper())
{
    if (m_connectionRole != "SYSTEM_SERVICE" && m_connectionRole != "ADMIN_SESSION")
        m_connectionRole = "SESSION_AGENT";
    m_heartbeatTimer.setInterval(HeartbeatIntervalMs);
    connect(&m_heartbeatTimer, &QTimer::timeout, this, [this] {
        if (!send("agent.heartbeat")) {
            m_socket.abort();
            return;
        }
        m_heartbeatAckTimer.start();
    });
    m_heartbeatAckTimer.setSingleShot(true);
    m_heartbeatAckTimer.setInterval(HeartbeatTimeoutMs);
    connect(&m_heartbeatAckTimer, &QTimer::timeout, this, [this] {
        setState("RECONNECTING", tr("Agent 心跳响应超时"));
        m_socket.abort();
    });
    m_connectTimer.setSingleShot(true);
    m_connectTimer.setInterval(ConnectTimeoutMs);
    connect(&m_connectTimer, &QTimer::timeout, this, [this] {
        setState("RECONNECTING", tr("Agent 控制通道连接超时"));
        m_socket.abort();
    });
    m_reconnectTimer.setSingleShot(true);
    connect(&m_reconnectTimer, &QTimer::timeout, this, &AgentServerConnection::open);
    connect(&m_socket, &QWebSocket::connected, this, [this] {
        m_connectTimer.stop();
        m_reconnectTimer.stop();
        m_reconnectAttempt = 0;
        m_heartbeatTimer.start();
        setState("CONNECTED");
        while (!m_pending.isEmpty()) {
            const PendingMessage pending = m_pending.dequeue();
            send(pending.action, pending.payload);
        }
        emit connectedReady();
    });
    connect(&m_socket, &QWebSocket::disconnected, this, [this] {
        m_connectTimer.stop();
        m_heartbeatTimer.stop();
        m_heartbeatAckTimer.stop();
        if (m_started && !m_deviceToken.isEmpty()) reconnectLater();
    });
    connect(&m_socket, &QWebSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError) {
        setState("RECONNECTING", m_socket.errorString());
    });
    connect(&m_socket, &QWebSocket::textMessageReceived, this, [this](const QString &text) {
        const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
        if (!document.isObject()) {
            setState(m_state, tr("服务端返回了无效 Agent JSON"));
            return;
        }
        const QJsonObject root = document.object();
        const QString action = root.value("action").toString();
        const QJsonObject payload = root.value("payload").toObject();
        if (action == "agent.heartbeat.ack") {
            m_heartbeatAckTimer.stop();
            return;
        }
        if (action == "protocol.error") {
            setState(m_state, payload.value("code").toString() + ": "
                     + payload.value("message").toString());
            return;
        }
        if (action == "agent.hello.ack" || action == "agent.device.report.ack") { emit messageReceived(action, payload); return; }
        if (action.endsWith(".ack")) return;
        emit messageReceived(action, payload);
    });
}

void AgentServerConnection::start()
{
    if (m_started) return;
    m_started = true;
    if (!m_configurationProvided) loadConfiguration();
    if (m_baseUrl.isEmpty() || m_deviceId.isEmpty() || m_deviceToken.isEmpty()) {
        setState(m_lastError.isEmpty() ? "UNCONFIGURED" : "FAILED", m_lastError);
        return;
    }
    emit credentialsAvailable(m_deviceId, m_deviceToken);
    open();
}

bool AgentServerConnection::configure(const QString &baseUrl, const QString &deviceId,
                                      const QString &deviceToken)
{
    return configureImpl(baseUrl, deviceId, deviceToken, true);
}

bool AgentServerConnection::configureTransient(const QString &baseUrl, const QString &deviceId,
                                               const QString &deviceToken)
{
    return configureImpl(baseUrl, deviceId, deviceToken, false);
}

bool AgentServerConnection::configureImpl(const QString &baseUrl, const QString &deviceId,
                                          const QString &deviceToken, bool persistent)
{
    QString normalizedUrl = baseUrl.trimmed();
    while (normalizedUrl.endsWith('/')) normalizedUrl.chop(1);
    const QString normalizedDevice = deviceId.trimmed();
    const QUrl url(normalizedUrl);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
            || !QStringList{"http", "https", "ws", "wss"}.contains(url.scheme())
            || normalizedDevice.isEmpty() || deviceToken.trimmed().isEmpty()) {
        setState("FAILED", tr("Agent 服务器地址或设备凭据无效"));
        return false;
    }
    // Commit persistent credentials before changing identity or opening the
    // socket; an unwritable store must not start an uncommitted connection.
    if (persistent) {
        QString saveError;
        if (!SecureCredentialStore(configurationPath(), m_credentialScope).save(QJsonObject{
                    {"baseUrl", normalizedUrl}, {"deviceId", normalizedDevice},
                    {"deviceToken", deviceToken}}, &saveError)) {
            setState("FAILED", saveError);
            return false;
        }
    }
    const bool changed = m_baseUrl != normalizedUrl || m_deviceId != normalizedDevice
            || m_deviceToken != deviceToken;
    if (changed) m_pending.clear();
    m_configurationProvided = true;
    m_transientConfiguration = !persistent;
    m_baseUrl = normalizedUrl;
    m_deviceId = normalizedDevice;
    m_deviceToken = deviceToken;
    if (!m_deviceId.isEmpty() && !m_deviceToken.isEmpty())
        emit credentialsAvailable(m_deviceId, m_deviceToken);
    if (!m_started || !changed) return true;
    m_reconnectTimer.stop();
    m_socket.abort();
    m_reconnectAttempt = 0;
    open();
    return true;
}

bool AgentServerConnection::clearCredentials()
{
    m_baseUrl.clear();
    m_deviceId.clear();
    m_deviceToken.clear();
    m_pending.clear();
    m_configurationProvided = true;
    m_reconnectTimer.stop();
    m_socket.abort();
    QString removeError;
    if (!m_transientConfiguration && !removeConfiguration(&removeError)) {
        setState("FAILED", removeError);
        return false;
    }
    setState("UNCONFIGURED");
    return true;
}

QString AgentServerConnection::createMachineProvisioningPackage(QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    if (m_baseUrl.isEmpty() || m_deviceId.isEmpty() || m_deviceToken.isEmpty()) {
        if (errorMessage) *errorMessage = tr("Agent 设备凭据尚未配置");
        return {};
    }
    const QJsonObject package = MachineCredentialPackage::create(
            m_baseUrl, m_deviceId, m_deviceToken);
    QJsonObject ignored;
    if (!MachineCredentialPackage::validate(package, &ignored, errorMessage)) return {};
    const QString directory = MachineCredentialPackage::temporaryDirectory();
    if (!QDir().mkpath(directory)) {
        if (errorMessage) *errorMessage = tr("无法创建机器凭据临时目录");
        return {};
    }
    const QString path = QDir(directory).filePath(
            "machine-provision-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".bin");
    if (!SecureCredentialStore(path, SecureCredentialStore::Scope::CurrentUser)
                 .save(package, errorMessage)) return {};
    QTimer::singleShot(MachineCredentialPackage::LifetimeSeconds * 1000, this, [path] {
        QFile::remove(path);
    });
    return path;
}

bool AgentServerConnection::send(const QString &action, const QJsonValue &payload)
{
    const QString normalizedAction = action.trimmed();
    if (normalizedAction.isEmpty()) return false;
    if (!connected()) {
        if (normalizedAction != "agent.heartbeat" && normalizedAction != "agent.task.lease.renew"
                && !m_deviceToken.isEmpty()) {
            if (m_pending.size() >= 512) m_pending.dequeue();
            m_pending.enqueue({normalizedAction, payload});
            return true;
        }
        return false;
    }
    QJsonObject message{{"action", normalizedAction},
                        {"timestamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                        {"msgId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                        {"payload", payload}};
    return m_socket.sendTextMessage(QString::fromUtf8(
            QJsonDocument(message).toJson(QJsonDocument::Compact))) > 0;
}

void AgentServerConnection::open()
{
    if (!m_started || m_baseUrl.isEmpty() || m_deviceId.isEmpty() || m_deviceToken.isEmpty()) {
        setState("UNCONFIGURED");
        return;
    }
    if (m_socket.state() != QAbstractSocket::UnconnectedState) return;
    const QUrl url = socketUrl();
    if (!url.isValid()) {
        setState("FAILED", tr("Agent 服务器地址无效"));
        return;
    }
    QNetworkRequest request(url);
    request.setRawHeader("X-Device-Token", m_deviceToken.toUtf8());
    setState("CONNECTING");
    m_connectTimer.start();
    m_socket.open(request);
}

void AgentServerConnection::reconnectLater()
{
    if (m_reconnectTimer.isActive() || m_deviceToken.isEmpty()) return;
    const int exponent = std::min(m_reconnectAttempt++, 5);
    setState("RECONNECTING", m_lastError);
    m_reconnectTimer.start(std::min(MaxReconnectDelayMs, 1000 * (1 << exponent)));
}

void AgentServerConnection::setState(const QString &state, const QString &error)
{
    if (m_state == state && m_lastError == error) return;
    m_state = state;
    m_lastError = error;
    emit statusChanged(QJsonObject{{"state", m_state}, {"lastError", m_lastError},
                                   {"deviceId", m_deviceId},
                                   {"connected", connected()}});
}

void AgentServerConnection::loadConfiguration()
{
    QString error;
    const QJsonObject value = SecureCredentialStore(configurationPath(), m_credentialScope).load(&error);
    if (!error.isEmpty()) {
        m_lastError = error;
        return;
    }
    m_baseUrl = value.value("baseUrl").toString();
    m_deviceId = value.value("deviceId").toString();
    m_deviceToken = value.value("deviceToken").toString();
}

bool AgentServerConnection::removeConfiguration(QString *errorMessage) const
{
    return SecureCredentialStore(configurationPath(), m_credentialScope).remove(errorMessage);
}

QString AgentServerConnection::configurationPath() const
{
    if (!m_configurationPath.isEmpty()) return m_configurationPath;
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(directory);
    QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                          | QFileDevice::ExeOwner);
    return QDir(directory).filePath("agent-server-v2.json");
}

QUrl AgentServerConnection::socketUrl() const
{
    QUrl url(m_baseUrl);
    if (url.scheme() == "https") url.setScheme("wss");
    else if (url.scheme() == "http") url.setScheme("ws");
    else if (url.scheme() != "ws" && url.scheme() != "wss") return {};
    if (url.host().isEmpty()) return {};
    url.setPath("/api/v2/agent/connect");
    QUrlQuery query;
    query.addQueryItem("deviceId", m_deviceId);
    query.addQueryItem("role", m_connectionRole);
    url.setQuery(query);
    return url;
}
