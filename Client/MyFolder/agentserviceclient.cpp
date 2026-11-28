#include "agentserviceclient.h"

#include "libs/secure-ipc/localagentpaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QProcess>
#include <QUuid>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

namespace {
#ifdef Q_OS_WIN
QString windowsMessage(DWORD code)
{
    LPWSTR buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER
                    | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    const QString message = length && buffer
            ? QString::fromWCharArray(buffer, static_cast<int>(length)).trimmed()
            : QStringLiteral("Windows error %1").arg(code);
    if (buffer) LocalFree(buffer);
    return message;
}
#endif
}

AgentServiceClient::AgentServiceClient(QObject *parent)
    : QObject(parent)
{
    m_sessionEndpoint = LocalAgentPaths::serverName() + QStringLiteral(".Client.%1").arg(QCoreApplication::applicationPid());
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &AgentServiceClient::stopOwnedService);
    connect(&m_ownedService, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && !m_manualDisconnect) setLastError(m_ownedService.errorString());
    });
    connect(&m_ownedService, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        m_servicePid = 0;
        emit servicePidChanged();
        m_launchAttempted = false;
        if (!m_manualDisconnect) scheduleRetry();
    });
#ifdef Q_OS_WIN
    m_ownedService.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#endif
    m_retryTimer.setSingleShot(true);
    m_capabilityRefreshTimer.setSingleShot(true);
    m_capabilityRefreshTimer.setInterval(650);
    connect(&m_capabilityRefreshTimer, &QTimer::timeout, this, [this] {
        if (!m_authenticated) return;
        if (!m_capabilityRequestId.isEmpty()) { m_capabilityRefreshTimer.start(); return; }
        loadCapabilities(m_capabilityPage.value("offset").toInt(), m_capabilityFilter);
    });
    connect(&m_retryTimer, &QTimer::timeout, this, &AgentServiceClient::openSocket);
    connect(&m_socket, &QLocalSocket::connected, this, &AgentServiceClient::authenticate);
    connect(&m_socket, &QLocalSocket::readyRead, this, &AgentServiceClient::readFrames);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        setAuthenticated(false);
        if (!m_manualDisconnect) scheduleRetry();
        else setConnectionState("DISCONNECTED");
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError) {
        if (m_manualDisconnect) return;
        if (!m_launchAttempted) launchService();
        setLastError(m_socket.errorString());
        scheduleRetry();
    });
    m_machineProvisionPoll.setInterval(100);
    connect(&m_machineProvisionPoll, &QTimer::timeout,
            this, &AgentServiceClient::pollCredentialProvisioner);
    m_adminSessionPoll.setInterval(250);
    connect(&m_adminSessionPoll, &QTimer::timeout,
            this, &AgentServiceClient::pollAdminSession);
}

AgentServiceClient::~AgentServiceClient()
{
    stopOwnedService();
#ifdef Q_OS_WIN
    if (m_adminStopEvent) {
        SetEvent(reinterpret_cast<HANDLE>(m_adminStopEvent));
        CloseHandle(reinterpret_cast<HANDLE>(m_adminStopEvent));
    }
    if (m_machineProvisionProcess)
        CloseHandle(reinterpret_cast<HANDLE>(m_machineProvisionProcess));
    if (m_adminSessionProcess)
        CloseHandle(reinterpret_cast<HANDLE>(m_adminSessionProcess));
#endif
}

void AgentServiceClient::stopOwnedService()
{
    m_manualDisconnect = true;
    m_retryTimer.stop();
    deactivateFullTrust();
    if (m_ownedService.state() == QProcess::NotRunning) return;
    if (m_authenticated && !sendRequest("agent.session.shutdown").isEmpty()) {
        if (m_socket.bytesToWrite() > 0) m_socket.waitForBytesWritten(350);
        if (m_ownedService.waitForFinished(3500)) return;
    }
    // Only this client's own process may be stopped, never an SCM service.
    m_ownedService.kill();
    m_ownedService.waitForFinished(1500);
}

bool AgentServiceClient::machineServiceBusy() const
{
    return m_machineServiceState == "PREPARING"
            || m_machineServiceState == "AWAITING_UAC"
            || m_machineServiceState == "PROVISIONING";
}

void AgentServiceClient::configure(const QString &baseUrl, const QString &deviceId,
                                   const QString &deviceToken)
{
    if ((!m_baseUrl.isEmpty() && m_baseUrl != baseUrl.trimmed())
            || (!m_deviceId.isEmpty() && m_deviceId != deviceId.trimmed())
            || (!m_deviceToken.isEmpty() && m_deviceToken != deviceToken)) {
        deactivateFullTrust();
        m_inventoryStatus = QJsonObject{{"state", "IDLE"}, {"busy", false}};
          resetDiscovery();
        emit inventoryStatusChanged();
    }
    m_baseUrl = baseUrl.trimmed();
    m_deviceId = deviceId.trimmed();
    m_deviceToken = deviceToken;
    if (m_authenticated) sendConfiguration();
}

void AgentServiceClient::clearCredentials()
{
    resetDiscovery();
    m_inventoryStatus = QJsonObject{{"state", "IDLE"}, {"busy", false}};
    emit inventoryStatusChanged();
    deactivateFullTrust();
    m_deviceId.clear();
    m_deviceToken.clear();
    m_baseUrl.clear();
    m_pending.clear();
    if (m_authenticated) sendRequest("agent.clear_credentials");
}

void AgentServiceClient::startAndConnect()
{
    QString error;
    m_secret = LocalAgentPaths::loadOrCreateSecret(&error);
    if (m_secret.size() < 32) {
        setLastError(error.isEmpty() ? tr("无法读取 Agent Service 会话密钥") : error);
        setConnectionState("FAILED");
        return;
    }
    m_manualDisconnect = false;
    m_launchAttempted = false;
    m_retryAttempt = 0;
    openSocket();
}

void AgentServiceClient::disconnectFromService()
{
    m_manualDisconnect = true;
    m_retryTimer.stop();
    m_socket.abort();
    setAuthenticated(false);
    setConnectionState("DISCONNECTED");
}

void AgentServiceClient::updateAuthority(const QString &preset, const QString &harnessPolicy,
                                         const QString &osExecutor, const QString &activationState)
{
    m_authority = QJsonObject{{"preset", preset}, {"harnessPolicy", harnessPolicy},
                              {"osExecutor", osExecutor}, {"activationState", activationState}};
    if (m_authenticated) sendRequest("agent.authority.update", m_authority);
}

void AgentServiceClient::offerTask(const QJsonObject &envelope)
{
    queueOrSend("task.offer", QJsonObject{{"envelope", envelope}});
}

void AgentServiceClient::approveTask(const QString &taskId)
{
    queueOrSend("task.approve", QJsonObject{{"taskId", taskId}});
}

void AgentServiceClient::cancelTask(const QString &taskId)
{
    queueOrSend("task.cancel", QJsonObject{{"taskId", taskId}});
}

void AgentServiceClient::reportPresence()
{
    queueOrSend("agent.report_presence");
}

void AgentServiceClient::restartDesktopAgent()
{
    queueOrSend("agent.desktop.restart");
}

void AgentServiceClient::refreshInventory()
{
    if (!m_authenticated || m_inventoryStatus.value("busy").toBool()) return;
    m_inventoryStatus.insert("busy", true);
    m_inventoryStatus.insert("state", "COLLECTING");
    m_inventoryStatus.insert("lastError", "");
    m_inventoryRequestId = sendRequest("agent.inventory.refresh");
    emit inventoryStatusChanged();
}

void AgentServiceClient::cancelInventory()
{
    if (!m_authenticated || !m_inventoryStatus.value("busy").toBool()) return;
    m_inventoryRequestId = sendRequest("agent.inventory.cancel");
}

void AgentServiceClient::resetDiscovery()
{
    m_aiRequestId.clear(); m_aiSaveRequestId.clear(); m_capabilityRequestId.clear(); m_capabilityFilter.clear();
    m_capabilityRefreshTimer.stop(); m_capabilityManualRefresh = false; m_aiStatus = {}; m_capabilityPage = {};
    m_maintenanceStatus = {}; m_maintenanceRequestId.clear(); emit maintenanceStatusChanged();
    emit aiStatusChanged(); emit capabilityPageChanged();
    m_reportRequestId.clear(); m_reportStatus = {}; emit reportStatusChanged();
    m_resourceRequestId.clear(); m_resourceStatus = {}; emit resourceStatusChanged();
    m_discoveryRequestId.clear(); m_softwarePageRequestId.clear(); m_softwareFilter.clear();
    m_discoveryStatus = {{"state", "UNCONFIGURED"}, {"busy", false}};
    m_softwarePage = {};
    emit discoveryStatusChanged(); emit softwarePageChanged();
}
void AgentServiceClient::updateDiscoveryStatus(const QJsonObject &status)
{
    m_discoveryStatus = status;
    emit discoveryStatusChanged();
    if (status.value("state").toString() == "LOADING" || status.value("state").toString() == "UNCONFIGURED") {
        m_softwarePage = {}; m_softwarePageRequestId.clear(); emit softwarePageChanged();
    } else if (!status.value("busy").toBool() && (m_softwarePage.isEmpty()
            || m_softwarePage.value("revision").toInteger() != status.value("revision").toInteger()))
        loadSoftwarePage(0, m_softwareFilter);
}
void AgentServiceClient::refreshDiscovery(const QVariantMap &configuration)
{
    if (!m_authenticated || m_discoveryStatus.value("busy").toBool()) return;
    m_discoveryRequestId = sendRequest("agent.discovery.refresh", QJsonObject::fromVariantMap(configuration));
}
void AgentServiceClient::cancelDiscovery()
{
    if (m_authenticated) m_discoveryRequestId = sendRequest("agent.discovery.cancel");
}
void AgentServiceClient::loadSoftwarePage(int offset, const QString &filter)
{
    if (!m_authenticated) return;
    m_softwareFilter = filter.left(256);
    m_softwarePageRequestId = sendRequest("agent.discovery.page", {{"offset", qMax(0, offset)}, {"limit", 50}, {"filter", m_softwareFilter}});
}
void AgentServiceClient::configureResources(bool enabled, int intervalMs)
{
    if (m_authenticated) m_resourceRequestId = sendRequest("agent.resources.configure", {{"enabled", enabled}, {"intervalMs", intervalMs}});
}
void AgentServiceClient::sampleResources()
{
    if (m_authenticated) m_resourceRequestId = sendRequest("agent.resources.sample");
}
void AgentServiceClient::configureReports(const QVariantMap &policy)
{
    if (m_authenticated) m_reportRequestId = sendRequest("agent.reports.configure", QJsonObject::fromVariantMap(policy));
}
void AgentServiceClient::publishReport()
{
    if (m_authenticated) m_reportRequestId = sendRequest("agent.reports.flush");
}
void AgentServiceClient::updateAiStatus(const QJsonObject &status)
{
    const bool catalogChanged = status.value("catalogRevision") != m_aiStatus.value("catalogRevision");
    m_aiStatus = status; emit aiStatusChanged();
    if (status.value("state").toString() == "LOADING" || status.value("state").toString() == "UNCONFIGURED") {
        m_capabilityRefreshTimer.stop(); m_capabilityPage = {}; m_capabilityRequestId.clear(); emit capabilityPageChanged();
    } else if ((catalogChanged || !status.value("busy").toBool()) && status.value("ready").toBool()
            && (m_capabilityPage.isEmpty() || m_capabilityPage.value("revision").toInteger() != status.value("revision").toInteger()))
        if (!m_capabilityRefreshTimer.isActive()) m_capabilityRefreshTimer.start();
    if ((catalogChanged || !status.value("busy").toBool()) && status.value("ready").toBool() && !m_softwarePage.isEmpty()
        && m_softwarePage.value("analysisRevision").toInteger() != status.value("catalogRevision").toInteger())
        loadSoftwarePage(m_softwarePage.value("offset").toInt(), m_softwareFilter);
}
void AgentServiceClient::configureAi(const QVariantMap &configuration)
{
    if (!m_authenticated) { emit aiActionFeedback(tr("Agent 未连接，设置未保存"), false); return; }
    m_aiSaveRequestId = sendRequest("agent.ai.configure", QJsonObject::fromVariantMap(configuration));
}
void AgentServiceClient::configureMaintenance(const QVariantMap &configuration)
{
    if (m_authenticated) m_maintenanceRequestId = sendRequest("agent.maintenance.configure", QJsonObject::fromVariantMap(configuration));
}
void AgentServiceClient::startAi(const QString &kind, const QString &softwareId, const QVariantMap &options)
{
    if (m_authenticated) m_aiRequestId = sendRequest("agent.ai.start", {{"kind", kind}, {"softwareId", softwareId}, {"options", QJsonObject::fromVariantMap(options)}});
}
void AgentServiceClient::cancelAi()
{
    if (m_authenticated) m_aiRequestId = sendRequest("agent.ai.cancel");
}
void AgentServiceClient::startAiBatch(const QString &kind, const QVariantList &softwareIds, const QVariantMap &options)
{
    if (m_authenticated) m_aiRequestId = sendRequest("agent.ai.batch", {{"kind", kind}, {"softwareIds", QJsonArray::fromVariantList(softwareIds)}, {"options", QJsonObject::fromVariantMap(options)}});
}
void AgentServiceClient::checkCapability(const QString &id, bool allowExecution)
{
    if (m_authenticated) m_aiRequestId = sendRequest("agent.ai.check", {{"capabilityId", id}, {"allowExecution", allowExecution}});
}
void AgentServiceClient::inspectEvidence(const QString &id)
{
    if (m_authenticated) m_aiRequestId = sendRequest("agent.ai.evidence", {{"evidenceId", id}});
}
void AgentServiceClient::inspectCapabilityHistory(const QString &softwareId)
{
    if (m_authenticated) m_aiRequestId = sendRequest("agent.ai.history", {{"softwareId", softwareId}});
}
void AgentServiceClient::loadCapabilities(int offset, const QString &softwareId)
{
    if (!m_authenticated) return;
    m_capabilityFilter = softwareId.left(128);
    m_capabilityRequestId = sendRequest("agent.ai.page", {{"offset", qMax(0, offset)}, {"limit", 50}, {"softwareId", m_capabilityFilter}});
}
void AgentServiceClient::refreshCapabilityPage()
{
    if (!m_authenticated) { emit aiActionFeedback(tr("Agent 未连接，无法刷新"), false); return; }
    m_capabilityRefreshTimer.stop();
    m_capabilityManualRefresh = true;
    loadCapabilities(m_capabilityPage.value("offset").toInt(), m_capabilityFilter);
}

void AgentServiceClient::reportAuthorityStatus(const QJsonObject &status)
{
    queueOrSend("agent.authority.status", status);
}

void AgentServiceClient::reportArtifactSendUpdate(const QString &taskId, const QString &state,
                                                  const QString &code, const QString &message,
                                                  const QJsonObject &data)
{
    queueOrSend("agent.artifact.send.update", QJsonObject{
        {"taskId", taskId}, {"state", state}, {"code", code},
        {"message", message}, {"data", data}
    });
}

void AgentServiceClient::provisionWindowsServiceCredentials()
{
#ifndef Q_OS_WIN
    setMachineServiceState("UNSUPPORTED", tr("机器级 Agent Service 配置当前仅支持 Windows"));
#else
    if (machineServiceBusy()) return;
    if (!m_authenticated) {
        setMachineServiceState("FAILED", tr("Agent Service 尚未连接，无法创建一次性凭据包"));
        return;
    }
    setMachineServiceState("PREPARING");
    m_machineProvisionRequestId = sendRequest("agent.windows_service.prepare");
    if (m_machineProvisionRequestId.isEmpty())
        setMachineServiceState("FAILED", tr("无法向 Agent Service 请求机器凭据配置包"));
#endif
}

void AgentServiceClient::activateFullTrust()
{
#ifndef Q_OS_WIN
    setAdminSessionState("UNSUPPORTED", tr("Full Trust 当前仅支持 Windows"));
#else
    if (m_adminSessionProcess || m_adminSessionState == "PREPARING" || m_adminSessionState == "AWAITING_UAC"
            || m_adminSessionState == "RUNNING") return;
    if (!m_authenticated) {
        setAdminSessionState("FAILED", tr("Agent Service 尚未连接，无法创建一次性凭据包"));
        return;
    }
    m_adminActivationRequested = true;
    setAdminSessionState("PREPARING");
    m_adminProvisionRequestId = sendRequest("agent.windows_service.prepare");
    if (m_adminProvisionRequestId.isEmpty())
        setAdminSessionState("FAILED", tr("无法向 Agent Service 请求会话凭据包"));
#endif
}

void AgentServiceClient::deactivateFullTrust()
{
    m_adminActivationRequested = false;
#ifdef Q_OS_WIN
    if (m_adminStopEvent) {
        if (!SetEvent(reinterpret_cast<HANDLE>(m_adminStopEvent))) {
            setAdminSessionState("FAILED", windowsMessage(GetLastError()));
            return;
        }
        setAdminSessionState("STOPPING");
    } else if (m_adminSessionState == "PREPARING" || m_adminSessionState == "AWAITING_UAC") {
        setAdminSessionState("CANCELLED");
    }
#endif
}

void AgentServiceClient::openSocket()
{
    if (m_manualDisconnect || m_authenticated
            || m_socket.state() == QLocalSocket::ConnectingState
            || m_socket.state() == QLocalSocket::ConnectedState) return;
    setConnectionState("CONNECTING");
    m_socket.abort();
    m_socket.connectToServer(m_sessionEndpoint);
}

void AgentServiceClient::launchService()
{
    m_launchAttempted = true;
    if (m_ownedService.state() != QProcess::NotRunning) return;
    QString executable = QCoreApplication::applicationDirPath() + "/MyFolderAgentService";
#ifdef Q_OS_WIN
    executable += ".exe";
#endif
    if (!QFileInfo::exists(executable)) {
        setLastError(tr("未找到 MyFolderAgentService 可执行文件"));
        return;
    }
    QStringList arguments{"--server-name", m_sessionEndpoint,
                          "--secret-file", LocalAgentPaths::secretFilePath(), "--client-session"};
#ifdef Q_OS_WIN
    arguments.append({"--parent-pid", QString::number(QCoreApplication::applicationPid())});
#endif
    m_ownedService.setProgram(executable);
    m_ownedService.setArguments(arguments);
    m_ownedService.setWorkingDirectory(QCoreApplication::applicationDirPath());
    m_ownedService.setStandardOutputFile(QProcess::nullDevice());
    m_ownedService.setStandardErrorFile(QProcess::nullDevice());
    m_ownedService.start();
    if (!m_ownedService.waitForStarted(1000)) {
        setLastError(tr("无法启动 MyFolderAgentService"));
        return;
    }
    m_servicePid = m_ownedService.processId();
    emit servicePidChanged();
}

void AgentServiceClient::authenticate()
{
    setConnectionState("AUTHENTICATING");
    QJsonObject request{{"protocolVersion", 2},
                        {"requestId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                        {"action", "session.open"},
                        {"sessionSecret", QString::fromUtf8(m_secret)}};
    m_authRequestId = request.value("requestId").toString();
    m_socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + "\n");
    m_socket.flush();
}

void AgentServiceClient::readFrames()
{
    do {
        m_buffer.append(m_socket.read(64 * 1024));
        qsizetype newline = -1;
        while ((newline = m_buffer.indexOf('\n')) >= 0) {
            if (newline > 1024 * 1024) break;
            const auto bytes = m_buffer.left(newline).trimmed(); m_buffer.remove(0, newline + 1);
            const auto document = QJsonDocument::fromJson(bytes);
            if (document.isObject()) processFrame(document.object());
            if (m_socket.state() == QLocalSocket::UnconnectedState) return;
        }
        if (m_buffer.size() > 1024 * 1024) {
            setLastError(tr("Agent Service IPC 单条响应超过 1 MiB 上限")); m_socket.abort(); return;
        }
    } while (m_socket.bytesAvailable() > 0);
}

void AgentServiceClient::processFrame(const QJsonObject &frame)
{
    if (frame.value("event").toBool()) {
        const QString action = frame.value("action").toString();
        if (action == "agent.local.error") {
            const QJsonObject error = frame.value("payload").toObject();
            setLastError(error.value("code").toString() + ": "
                         + error.value("message").toString());
            return;
        }
        if (action == "agent.desktop.status") {
            updateDesktopAgentStatus(frame.value("payload").toObject());
            return;
        }
        if (action == "agent.server.status") {
            updateAgentServerStatus(frame.value("payload").toObject());
            return;
        }
        if (action == "agent.inventory.status") {
            m_inventoryStatus = frame.value("payload").toObject();
            emit inventoryStatusChanged();
            return;
        }
        if (action == "agent.discovery.status") {
            updateDiscoveryStatus(frame.value("payload").toObject()); return;
        }
        if (action == "agent.resources.status") {
            m_resourceStatus = frame.value("payload").toObject(); emit resourceStatusChanged(); return;
        }
        if (action == "agent.reports.status") {
            m_reportStatus = frame.value("payload").toObject(); emit reportStatusChanged(); return;
        }
        if (action == "agent.ai.status") { updateAiStatus(frame.value("payload").toObject()); return; }
        if (action == "agent.maintenance.status") { m_maintenanceStatus = frame.value("payload").toObject(); emit maintenanceStatusChanged(); return; }
        if (action == "agent.authority.request") {
            emit authoritySessionRequested(frame.value("payload").toObject());
            return;
        }
        if (action == "agent.authority.revoke") {
            const QJsonObject payload = frame.value("payload").toObject();
            emit authoritySessionRevoked(payload.value("sessionId").toString(),
                                         payload.value("revocationGeneration").toInteger());
            return;
        }
        emit agentMessageReceived(action, frame.value("payload"));
        return;
    }
    const QString requestId = frame.value("requestId").toString();
    const bool ok = frame.value("ok").toBool();
    const qint64 reportedPid = frame.value("data").toObject().value("pid").toInteger();
    if (reportedPid > 0 && reportedPid != m_servicePid) {
        m_servicePid = reportedPid;
        emit servicePidChanged();
    }
    if (requestId == m_authRequestId) {
        if (!ok) {
            setLastError(frame.value("message").toString(tr("Agent Service 认证失败")));
            m_socket.abort();
            return;
        }
        setAuthenticated(true);
        setConnectionState("CONNECTED");
        setLastError(QString());
        m_retryAttempt = 0;
        sendConfiguration();
        m_desktopStatusRequestId = sendRequest("agent.desktop.status");
        m_serverStatusRequestId = sendRequest("agent.server.status");
        m_inventoryRequestId = sendRequest("agent.inventory.status");
        m_discoveryRequestId = sendRequest("agent.discovery.status");
        m_resourceRequestId = sendRequest("agent.resources.status");
        m_reportRequestId = sendRequest("agent.reports.status");
        m_aiRequestId = sendRequest("agent.ai.status");
        m_maintenanceRequestId = sendRequest("agent.maintenance.status");
        while (!m_pending.isEmpty()) {
            const PendingCommand command = m_pending.dequeue();
            sendRequest(command.action, command.payload);
        }
        return;
    }
    if (requestId == m_desktopStatusRequestId && ok) {
        updateDesktopAgentStatus(frame.value("data").toObject());
        return;
    }
    if (requestId == m_serverStatusRequestId && ok) {
        updateAgentServerStatus(frame.value("data").toObject());
        return;
    }
    if (!m_aiSaveRequestId.isEmpty() && requestId == m_aiSaveRequestId) {
        m_aiSaveRequestId.clear();
        auto status = frame.value("data").toObject();
        if (!status.isEmpty()) updateAiStatus(status);
        emit aiActionFeedback(ok ? tr("设置已提交，能力表将自动继续处理") : frame.value("message").toString(), ok);
        return;
    }
    if (requestId == m_aiRequestId) {
        m_aiRequestId.clear(); auto status = frame.value("data").toObject();
        if (status.isEmpty()) status = m_aiStatus;
        if (!ok) status.insert("lastError", frame.value("message").toString());
        updateAiStatus(status); return;
    }
    if (requestId == m_maintenanceRequestId) {
        m_maintenanceRequestId.clear(); m_maintenanceStatus = frame.value("data").toObject();
        if (!ok) m_maintenanceStatus.insert("lastError", frame.value("message").toString());
        emit maintenanceStatusChanged(); return;
    }
    if (requestId == m_capabilityRequestId) {
        m_capabilityRequestId.clear();
        const bool manual = m_capabilityManualRefresh;
        m_capabilityManualRefresh = false;
        if (ok) {
            const auto page = frame.value("data").toObject();
            if (page != m_capabilityPage) { m_capabilityPage = page; emit capabilityPageChanged(); }
        }
        else { m_aiStatus.insert("lastError", frame.value("message").toString()); emit aiStatusChanged(); }
        if (manual) emit aiActionFeedback(ok ? tr("能力表已刷新") : frame.value("message").toString(), ok);
        return;
    }
    if (requestId == m_reportRequestId) {
        m_reportRequestId.clear(); m_reportStatus = frame.value("data").toObject();
        if (!ok) m_reportStatus.insert("lastError", frame.value("message").toString());
        emit reportStatusChanged(); return;
    }
    if (requestId == m_resourceRequestId) {
        m_resourceRequestId.clear();
        m_resourceStatus = frame.value("data").toObject();
        if (!ok) m_resourceStatus.insert("lastError", frame.value("message").toString());
        emit resourceStatusChanged(); return;
    }
    if (requestId == m_discoveryRequestId) {
        m_discoveryRequestId.clear();
        auto status = frame.value("data").toObject();
        if (status.isEmpty()) status = m_discoveryStatus;
        if (!ok) status.insert("lastError", frame.value("message").toString());
        updateDiscoveryStatus(status); return;
    }
    if (requestId == m_softwarePageRequestId) {
        m_softwarePageRequestId.clear();
        if (ok) { m_softwarePage = frame.value("data").toObject(); emit softwarePageChanged(); }
        else { m_discoveryStatus.insert("lastError", frame.value("message").toString()); emit discoveryStatusChanged(); }
        return;
    }
    if (requestId == m_inventoryRequestId) {
        m_inventoryRequestId.clear();
        if (ok) m_inventoryStatus = frame.value("data").toObject();
        else {
            m_inventoryStatus.insert("lastError", frame.value("message").toString());
            if (frame.value("code").toString() != "INVENTORY_BUSY")
                m_inventoryStatus.insert("busy", false);
        }
        emit inventoryStatusChanged();
        return;
    }
    if (requestId == m_machineProvisionRequestId) {
        m_machineProvisionRequestId.clear();
        if (!ok) {
            setMachineServiceState("FAILED", frame.value("code").toString() + ": "
                                   + frame.value("message").toString());
            return;
        }
        const QString path = frame.value("data").toObject().value("path").toString();
        if (path.isEmpty()) {
            setMachineServiceState("FAILED", tr("Agent Service 未返回一次性凭据包路径"));
            return;
        }
        launchElevatedCredentialProvisioner(path);
        return;
    }
    if (requestId == m_adminProvisionRequestId) {
        m_adminProvisionRequestId.clear();
        // The source service expires unused packages. Do not launch a late
        // response after logout/downgrade while package creation was pending.
        if (!m_adminActivationRequested) return;
        if (!ok) {
            setAdminSessionState("FAILED", frame.value("code").toString() + ": "
                                 + frame.value("message").toString());
            return;
        }
        const QString path = frame.value("data").toObject().value("path").toString();
        if (path.isEmpty()) {
            setAdminSessionState("FAILED", tr("Agent Service 未返回一次性会话凭据包路径"));
            return;
        }
        launchElevatedAdminSession(path);
        return;
    }
    if (!ok) setLastError(frame.value("code").toString() + ": "
                          + frame.value("message").toString());
}

void AgentServiceClient::queueOrSend(const QString &action, const QJsonObject &payload)
{
    if (m_authenticated) {
        sendRequest(action, payload);
        return;
    }
    if (m_pending.size() >= 256) m_pending.dequeue();
    m_pending.enqueue({action, payload});
    if (m_manualDisconnect) startAndConnect();
}

QString AgentServiceClient::sendRequest(const QString &action, const QJsonObject &payload)
{
    if (!m_authenticated) return {};
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QJsonObject request{{"protocolVersion", 2}, {"requestId", requestId},
                              {"action", action}, {"payload", payload}};
    m_socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + "\n");
    m_socket.flush();
    return requestId;
}

void AgentServiceClient::sendConfiguration()
{
    if (!m_authenticated) return;
    if (!m_baseUrl.isEmpty() && !m_deviceId.isEmpty() && !m_deviceToken.isEmpty())
        sendRequest("agent.configure", QJsonObject{{"baseUrl", m_baseUrl},
                                                    {"deviceId", m_deviceId},
                                                    {"deviceToken", m_deviceToken}});
    if (!m_authority.isEmpty()) sendRequest("agent.authority.update", m_authority);
}

void AgentServiceClient::scheduleRetry()
{
    if (m_manualDisconnect || m_retryTimer.isActive()) return;
    if (++m_retryAttempt > 20) {
        setConnectionState("FAILED");
        return;
    }
    setConnectionState("RECONNECTING");
    m_retryTimer.start(std::min(2000, 100 + m_retryAttempt * 100));
}

void AgentServiceClient::setConnectionState(const QString &value)
{
    if (m_connectionState == value) return;
    m_connectionState = value;
    emit connectionStateChanged();
}

void AgentServiceClient::setLastError(const QString &value)
{
    if (m_lastError == value) return;
    m_lastError = value;
    emit lastErrorChanged();
}

void AgentServiceClient::setAuthenticated(bool value)
{
    if (m_authenticated == value) return;
    m_authenticated = value;
    if (!value) {
        m_discoveryRequestId.clear(); m_softwarePageRequestId.clear();
        m_resourceRequestId.clear();
        m_inventoryRequestId.clear();
        m_inventoryStatus.insert("busy", false);
        emit inventoryStatusChanged();
    }
    emit connectedChanged();
}

void AgentServiceClient::updateDesktopAgentStatus(const QJsonObject &status)
{
    if (m_desktopAgentStatus == status) return;
    m_desktopAgentStatus = status;
    emit desktopAgentStatusChanged();
}

void AgentServiceClient::updateAgentServerStatus(const QJsonObject &status)
{
    if (m_agentServerStatus == status) return;
    m_agentServerStatus = status;
    emit agentServerStatusChanged();
}

void AgentServiceClient::setMachineServiceState(const QString &state, const QString &error)
{
    if (m_machineServiceState == state && m_machineServiceError == error) return;
    m_machineServiceState = state;
    m_machineServiceError = error;
    emit machineServiceStateChanged();
}

void AgentServiceClient::setAdminSessionState(const QString &state, const QString &error)
{
    if (m_adminSessionState == state && m_adminSessionError == error) return;
    m_adminSessionState = state;
    m_adminSessionError = error;
    emit adminSessionStateChanged();
}

void AgentServiceClient::launchElevatedCredentialProvisioner(const QString &packagePath)
{
#ifndef Q_OS_WIN
    Q_UNUSED(packagePath)
    setMachineServiceState("UNSUPPORTED", tr("机器级 Agent Service 配置当前仅支持 Windows"));
#else
    const QString executable = QDir::toNativeSeparators(
            QCoreApplication::applicationDirPath() + "/MyFolderAgentService.exe");
    const QString workingDirectory = QDir::toNativeSeparators(
            QCoreApplication::applicationDirPath());
    if (!QFileInfo::exists(executable)) {
        setMachineServiceState("FAILED", tr("未找到 MyFolderAgentService 可执行文件"));
        return;
    }
    const QString parameters = QStringLiteral("--provision-windows-service-credentials \"")
            + QDir::toNativeSeparators(packagePath) + '"';
    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    execute.lpVerb = L"runas";
    execute.lpFile = reinterpret_cast<LPCWSTR>(executable.utf16());
    execute.lpParameters = reinterpret_cast<LPCWSTR>(parameters.utf16());
    execute.lpDirectory = reinterpret_cast<LPCWSTR>(workingDirectory.utf16());
    execute.nShow = SW_HIDE;
    setMachineServiceState("AWAITING_UAC");
    if (!ShellExecuteExW(&execute)) {
        const DWORD error = GetLastError();
        setMachineServiceState(error == ERROR_CANCELLED ? "CANCELLED" : "FAILED",
                error == ERROR_CANCELLED ? tr("已取消管理员授权") : windowsMessage(error));
        return;
    }
    m_machineProvisionProcess = reinterpret_cast<quintptr>(execute.hProcess);
    setMachineServiceState("PROVISIONING");
    m_machineProvisionPoll.start();
#endif
}

void AgentServiceClient::pollCredentialProvisioner()
{
#ifdef Q_OS_WIN
    if (!m_machineProvisionProcess) {
        m_machineProvisionPoll.stop();
        return;
    }
    HANDLE process = reinterpret_cast<HANDLE>(m_machineProvisionProcess);
    if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) return;
    DWORD exitCode = ERROR_GEN_FAILURE;
    GetExitCodeProcess(process, &exitCode);
    CloseHandle(process);
    m_machineProvisionProcess = 0;
    m_machineProvisionPoll.stop();
    if (exitCode == ERROR_SUCCESS)
        setMachineServiceState("READY");
    else
        setMachineServiceState("FAILED", windowsMessage(exitCode));
#endif
}

void AgentServiceClient::launchElevatedAdminSession(const QString &packagePath)
{
#ifndef Q_OS_WIN
    Q_UNUSED(packagePath)
    setAdminSessionState("UNSUPPORTED", tr("Full Trust 当前仅支持 Windows"));
#else
    if (!m_adminActivationRequested) return;
    const QString executable = QDir::toNativeSeparators(
            QCoreApplication::applicationDirPath() + "/MyFolderAgentService.exe");
    const QString workingDirectory = QDir::toNativeSeparators(
            QCoreApplication::applicationDirPath());
    if (!QFileInfo::exists(executable)) {
        setAdminSessionState("FAILED", tr("未找到 MyFolderAgentService 可执行文件"));
        return;
    }
    const QString stopEventName = QStringLiteral("Local\\MyFolder.FullTrust.Stop.")
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE,
                                    reinterpret_cast<LPCWSTR>(stopEventName.utf16()));
    const DWORD eventError = GetLastError();
    if (!stopEvent || eventError == ERROR_ALREADY_EXISTS) {
        if (stopEvent) CloseHandle(stopEvent);
        setAdminSessionState("FAILED", windowsMessage(eventError));
        return;
    }
    m_adminStopEvent = reinterpret_cast<quintptr>(stopEvent);
    const QString parameters = QStringLiteral("--run-admin-session \"")
            + QDir::toNativeSeparators(packagePath) + QStringLiteral("\" --parent-pid ")
            + QString::number(QCoreApplication::applicationPid())
            + QStringLiteral(" --stop-event \"") + stopEventName + '"';
    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    execute.lpVerb = L"runas";
    execute.lpFile = reinterpret_cast<LPCWSTR>(executable.utf16());
    execute.lpParameters = reinterpret_cast<LPCWSTR>(parameters.utf16());
    execute.lpDirectory = reinterpret_cast<LPCWSTR>(workingDirectory.utf16());
    execute.nShow = SW_HIDE;
    setAdminSessionState("AWAITING_UAC");
    if (!ShellExecuteExW(&execute)) {
        const DWORD error = GetLastError();
        CloseHandle(stopEvent);
        m_adminStopEvent = 0;
        setAdminSessionState(error == ERROR_CANCELLED ? "CANCELLED" : "FAILED",
                error == ERROR_CANCELLED ? tr("已取消管理员授权") : windowsMessage(error));
        return;
    }
    if (!execute.hProcess) {
        SetEvent(stopEvent);
        CloseHandle(stopEvent);
        m_adminStopEvent = 0;
        setAdminSessionState("FAILED", tr("管理员执行器未返回进程句柄"));
        return;
    }
    m_adminSessionProcess = reinterpret_cast<quintptr>(execute.hProcess);
    if (!m_adminActivationRequested) SetEvent(stopEvent);
    setAdminSessionState(m_adminActivationRequested ? "RUNNING" : "STOPPING");
    m_adminSessionPoll.start();
#endif
}

void AgentServiceClient::pollAdminSession()
{
#ifdef Q_OS_WIN
    if (!m_adminSessionProcess) {
        m_adminSessionPoll.stop();
        return;
    }
    HANDLE process = reinterpret_cast<HANDLE>(m_adminSessionProcess);
    if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) return;
    DWORD exitCode = ERROR_GEN_FAILURE;
    GetExitCodeProcess(process, &exitCode);
    CloseHandle(process);
    m_adminSessionProcess = 0;
    m_adminActivationRequested = false;
    if (m_adminStopEvent) CloseHandle(reinterpret_cast<HANDLE>(m_adminStopEvent));
    m_adminStopEvent = 0;
    m_adminSessionPoll.stop();
    setAdminSessionState(exitCode == ERROR_SUCCESS ? "STOPPED" : "FAILED",
            exitCode == ERROR_SUCCESS ? QString() : windowsMessage(exitCode));
#endif
}
