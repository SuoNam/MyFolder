#include "agentservicehost.h"

#include <QCoreApplication>
#include <QTimer>
#include <QLocalSocket>
#include <QList>
#include "../../libs/perception/reportaggregator.h"

AgentServiceHost::AgentServiceHost(const AgentServiceHostOptions &options, QObject *parent)
    : QObject(parent),
      m_server(options.credentialPath, options.credentialScope, options.connectionRole),
      m_options(options)
{
    if (m_options.fixedOsExecutor == "SYSTEM_SERVICE")
        m_runtime.setAuthorityState("SYSTEM_MODE", "FULL_ACCESS", "SYSTEM_SERVICE", "ACTIVE");
    else if (m_options.fixedOsExecutor == "ADMIN_SESSION")
        m_runtime.setAuthorityState("FULL_TRUST", "FULL_ACCESS", "ADMIN_SESSION", "ACTIVE");
    if (!options.desktopServerName.isEmpty())
        m_desktopAgent.configureEndpoint(options.desktopServerName, options.desktopSecret,
                                         options.desktopSecretFilePath);
    connect(&m_ipc, &AgentIpcServer::requestReceived,
            this, &AgentServiceHost::handleRequest);
    connect(&m_inventory, &DeviceInventory::statusChanged, this, [this](const QJsonObject &status) {
        // Inventory contains local paths and is never forwarded to m_server.
        m_ipc.sendEvent("agent.inventory.status", status);
        rebuildReport(); // Only the aggregator's privacy-filtered fallback is shared.
    });
    connect(&m_discovery, &SoftwareDiscovery::statusChanged, this, [this](const QJsonObject &status) {
        m_ipc.sendEvent("agent.discovery.status", status);
        rebuildReport();
    });
    connect(&m_discovery, &SoftwareDiscovery::inventoryObserved, &m_inventory, &DeviceInventory::adoptSnapshot);
    connect(&m_resources, &ResourceMonitor::statusChanged, this, [this](const QJsonObject &status) {
        m_ipc.sendEvent("agent.resources.status", status);
        rebuildReport();
    });
    connect(&m_reports, &ReportPublisher::statusChanged, this, [this](const QJsonObject &) {
        rebuildReport(); m_ipc.sendEvent("agent.reports.status", m_reports.status());
    });
    connect(&m_reports, &ReportPublisher::sendRequested, this, [this](const QJsonObject &frame) {
        if (m_server.connected()) m_server.send("agent.device.report", frame);
        else m_reports.setConnected(false);
    });
    connect(&m_reports, &ReportPublisher::chunkRequested, this, [this](const QJsonObject &chunk) {
        if (m_server.connected()) m_server.send("agent.device.report.chunk", chunk);
        else m_reports.setConnected(false);
    });
    connect(&m_ai, &AiService::statusChanged, this, [this](const QJsonObject &status) {
        m_maintenance.setScopedDiscoveryAllowed(m_ai.hasAutomaticModel());
        m_ipc.sendEvent("agent.ai.status", status); rebuildReport();
    });
    connect(&m_maintenance, &PerceptionMaintenance::statusChanged, this, [this](const QJsonObject &status) { m_ipc.sendEvent("agent.maintenance.status", status); });
    connect(&m_runtime, &AgentRuntime::sendAgentMessage,
            this, [this](const QString &action, const QJsonValue &payload) {
        m_server.send(action, payload);
    });
    connect(&m_runtime, &AgentRuntime::protocolRejected,
            this, [this](const QString &code, const QString &message) {
        m_lastProtocolCode = code;
        m_lastProtocolMessage = message;
        m_ipc.sendEvent("agent.local.error", QJsonObject{
            {"code", code}, {"message", message}
        });
        });
    connect(&m_desktopAgent, &DesktopAgentSupervisor::statusChanged,
            this, [this](const QJsonObject &status) {
        m_runtime.setDesktopSessionStatus(status);
        m_ipc.sendEvent("agent.desktop.status", status);
        if (m_runtime.configured()) m_runtime.reportPresence();
    });
    connect(&m_runtime, &AgentRuntime::desktopActionRequested,
            this, [this](const QString &taskId, const QString &action, const QJsonObject &payload) {
        if (!m_desktopAgent.request(taskId, action, payload)) {
            m_runtime.completeDesktopAction(taskId, false, "DESKTOP_AGENT_OFFLINE",
                                            tr("交互式 Desktop Agent 当前未连接"));
        }
    });
    connect(&m_runtime, &AgentRuntime::artifactTransferRequested,
            this, [this](const QString &taskId, const QJsonObject &payload) {
        if (m_ipc.authenticatedClientCount() < 1) {
            m_runtime.completeArtifactTransfer(taskId, "FAILED", "TRANSFER_ENGINE_OFFLINE",
                    tr("MyFolder 客户端传输引擎当前未连接"));
            return;
        }
        m_ipc.sendEvent("agent.artifact.send.requested", payload);
    });
    connect(&m_runtime, &AgentRuntime::artifactTransferCancellationRequested,
            this, [this](const QString &taskId) {
        m_ipc.sendEvent("agent.artifact.send.cancelled", QJsonObject{{"taskId", taskId}});
    });
    connect(&m_desktopAgent, &DesktopAgentSupervisor::requestCompleted,
            &m_runtime, &AgentRuntime::completeDesktopAction);
    connect(&m_server, &AgentServerConnection::statusChanged,
            this, [this](const QJsonObject &status) {
        m_ipc.sendEvent("agent.server.status", status);
        m_reports.setConnected(status.value("connected").toBool()); rebuildReport();
    });
    connect(&m_server, &AgentServerConnection::credentialsAvailable, this,
            [this](const QString &deviceId, const QString &token) { m_runtime.configureForServer(m_server.endpoint(), deviceId, token); });
    connect(&m_server, &AgentServerConnection::credentialsAvailable, this,
            [this](const QString &deviceId, const QString &) { configurePerception(m_server.endpoint(), deviceId); });
    connect(&m_server, &AgentServerConnection::connectedReady,
            this, [this] { m_runtime.reportPresence(); });
    connect(&m_server, &AgentServerConnection::messageReceived,
            this, [this](const QString &action, const QJsonObject &payload) {
        if (action == "agent.hello.ack") {
            const auto features = payload.value("features").toArray();
            m_reports.negotiate(features.contains("device.report.v1"), features.contains("device.report.chunks.v1"));
        } else if (action == "agent.device.report.ack") {
            m_reports.acknowledge(payload);
        } else if (action == "agent.task.offer") {
            m_lastProtocolCode.clear();
            m_lastProtocolMessage.clear();
            m_runtime.handleEnvelope(payload);
        } else if (action == "agent.task.cancel") {
            m_runtime.cancelTask(payload.value("taskId").toString());
        } else if (action == "agent.task.approved") {
            m_runtime.approveTask(payload.value("taskId").toString());
        } else if (action == "agent.authority.request") {
            const QString requestedExecutor = payload.value("osExecutor").toString().toUpper();
            const QString sessionId = payload.value("sessionId").toString();
            if (!m_options.fixedOsExecutor.isEmpty()
                    && requestedExecutor == m_options.fixedOsExecutor) {
                const QString preset = payload.value("preset").toString().toUpper();
                const QString harness = payload.value("harnessPolicy").toString().toUpper();
                m_runtime.setAuthorityState(preset, harness, m_options.fixedOsExecutor, "ACTIVE");
                m_server.send("agent.authority.status", QJsonObject{
                    {"sessionId", sessionId}, {"status", "ACTIVE"},
                    {"actualHarnessPolicy", harness},
                    {"actualOsExecutor", m_options.fixedOsExecutor},
                    {"message", tr("高权限执行器已由实际进程令牌验证")},
                    {"details", QJsonObject{{"connectionRole", m_options.connectionRole}}}
                });
                m_runtime.reportPresence();
            } else {
                m_ipc.sendEvent(action, payload);
            }
        } else if (action == "agent.authority.revoke") {
            if (!m_options.fixedOsExecutor.isEmpty()) {
                m_runtime.setAuthorityState("STANDARD", "STANDARD",
                                            m_options.fixedOsExecutor, "INACTIVE");
                m_runtime.reportPresence();
                if (m_options.fixedOsExecutor == "ADMIN_SESSION")
                    QCoreApplication::quit();
            } else {
                m_ipc.sendEvent(action, payload);
            }
        } else if (action == "agent.authority.confirmed") {
            m_ipc.sendEvent(action, payload);
        }
    });
}

AgentServiceHost::~AgentServiceHost()
{
    // Member cleanup precedes QObject base destruction: disconnect lambdas
    // before any sibling referenced by them is destroyed.
    for (QObject *source : QList<QObject *>{&m_maintenance, &m_ai, &m_discovery, &m_inventory, &m_resources,
            &m_reports, &m_runtime, &m_desktopAgent, &m_server}) disconnect(source, nullptr, this, nullptr);
    m_ai.clearIdentity();
}

bool AgentServiceHost::start(const QString &serverName, const QByteArray &secret)
{
    if (m_options.enableLocalIpc && !m_ipc.start(serverName, secret)) return false;
    if (m_options.superviseDesktopAgent) m_desktopAgent.start();
    m_server.start();
    return true;
}

bool AgentServiceHost::configureTransient(const QString &baseUrl, const QString &deviceId,
                                          const QString &deviceToken)
{
    return m_server.configureTransient(baseUrl, deviceId, deviceToken);
}

void AgentServiceHost::configurePerception(const QString &server, const QString &deviceId)
{
    const auto key = server + "\n" + deviceId;
    const bool changed = key != m_perceptionIdentity;
    if (changed) m_inventory.clear();
    if (m_options.connectionRole == "SESSION_AGENT") m_ai.configureIdentity(server, deviceId);
    if (m_options.connectionRole == "SESSION_AGENT") m_reports.configureIdentity(server, deviceId);
    m_discovery.configureIdentity(server, deviceId);
    if (changed) {
        m_perceptionIdentity = key;
        if (m_options.connectionRole == "SESSION_AGENT") m_maintenance.configureIdentity(server, deviceId);
    }
}
void AgentServiceHost::rebuildReport()
{
    m_reports.updateData(ReportAggregator::build(m_discovery.status(), m_discovery.records(), m_resources.status(),
        m_ai.hasAutomaticModel() ? m_ai.reportData() : QJsonObject{},
        {{"state", m_server.state()}}, m_reports.policy(), QDateTime::currentDateTimeUtc(),
        m_inventory.status().value("snapshot").toObject()));
}

void AgentServiceHost::handleRequest(QLocalSocket *socket, const QString &requestId,
                                     const QString &action, const QJsonObject &payload)
{
    if (action == "agent.session.shutdown") {
        const bool allowed = m_options.clientSession && m_options.connectionRole == "SESSION_AGENT" && payload.isEmpty();
        m_ipc.sendResponse(socket, requestId, allowed, allowed ? "OK" : "IPC_INVALID_REQUEST",
                           allowed ? tr("正在结束客户端 Agent 会话") : tr("不能通过此接口关闭独立或机器级服务"));
        if (allowed) {
            socket->flush();
            QTimer::singleShot(0, QCoreApplication::instance(), &QCoreApplication::quit);
        }
        return;
    }
    if (action == "agent.configure") {
        const QString baseUrl = payload.value("baseUrl").toString();
        const QString deviceId = payload.value("deviceId").toString();
        const QString deviceToken = payload.value("deviceToken").toString();
        if (deviceId.isEmpty() || deviceToken.isEmpty()) {
            m_ipc.sendResponse(socket, requestId, false, "IPC_INVALID_REQUEST",
                               tr("设备标识或设备密钥为空"));
            return;
        }
        if (!baseUrl.isEmpty() && !m_server.configure(baseUrl, deviceId, deviceToken)) {
            m_ipc.sendResponse(socket, requestId, false, "AGENT_CREDENTIAL_STORE_FAILED",
                               m_server.lastError());
            return;
        }
        m_runtime.configureForServer(baseUrl.isEmpty() ? QString() : m_server.endpoint(), deviceId, deviceToken);
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("Agent 设备身份已配置"));
        configurePerception(baseUrl.isEmpty() ? QString() : m_server.endpoint(), deviceId);
        return;
    }
    if (action == "agent.clear_credentials") {
        m_inventory.clear();
        m_discovery.clearIdentity();
        m_ai.clearIdentity();
        m_perceptionIdentity.clear(); m_maintenance.clearIdentity();
        m_reports.clearIdentity();
        m_runtime.clearCredentials();
        if (!m_server.clearCredentials()) {
            m_ipc.sendResponse(socket, requestId, false, "AGENT_CREDENTIAL_DELETE_FAILED",
                               m_server.lastError());
            return;
        }
        m_runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("Agent 设备凭据已清除"));
        return;
    }
    if (action == "agent.windows_service.prepare") {
#ifdef Q_OS_WIN
        QString packageError;
        const QString path = m_server.createMachineProvisioningPackage(&packageError);
        if (path.isEmpty()) {
            m_ipc.sendResponse(socket, requestId, false, "MACHINE_CREDENTIAL_PACKAGE_FAILED",
                               packageError);
            return;
        }
        m_ipc.sendResponse(socket, requestId, true, "OK",
                           tr("机器凭据一次性配置包已创建"), QJsonObject{{"path", path}});
#else
        m_ipc.sendResponse(socket, requestId, false, "PLATFORM_UNSUPPORTED",
                           tr("此操作仅适用于 Windows SCM Service"));
#endif
        return;
    }
    if (action == "agent.authority.update") {
        QString executor = payload.value("osExecutor").toString().toUpper();
        QString activation = payload.value("activationState").toString().toUpper();
        if (!m_options.fixedOsExecutor.isEmpty()) {
            executor = m_options.fixedOsExecutor;
            if (activation == "ACTIVE"
                    && payload.value("osExecutor").toString().toUpper() != executor)
                activation = "ACTIVATION_REQUIRED";
        } else if (executor != "USER") {
            // A normal per-user IPC client cannot attest an elevated process token.
            executor = "USER";
            activation = "ACTIVATION_REQUIRED";
        }
        m_runtime.setAuthorityState(payload.value("preset").toString(),
                payload.value("harnessPolicy").toString(), executor, activation);
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("Agent 权限状态已更新"));
        return;
    }
    if (action == "agent.report_presence") {
        m_runtime.reportPresence();
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("Agent 画像与能力已上报"));
        return;
    }
    if (action.startsWith("agent.maintenance.")) {
        QString error; bool ok = false;
        if (action == "agent.maintenance.configure") ok = m_maintenance.configure(payload, &error);
        else if (action == "agent.maintenance.status" && payload.isEmpty()) ok = true;
        m_ipc.sendResponse(socket, requestId, ok, ok ? "OK" : "MAINTENANCE_REJECTED", error, m_maintenance.status()); return;
    }
    if (action.startsWith("agent.ai.")) {
        if (m_options.connectionRole != "SESSION_AGENT") {
            m_ipc.sendResponse(socket, requestId, false, "AI_USER_SESSION_REQUIRED", tr("AI 软件探索仅在普通用户会话 Agent 运行")); return;
        }
        bool ok = true; QString error; QJsonObject data;
        if (action == "agent.ai.configure") ok = m_ai.configureModel(payload, &error);
        else if (action == "agent.ai.batch") {
            ok = payload.size() == 3 && payload.value("kind").isString() && payload.value("softwareIds").isArray() && payload.value("options").isObject();
            if (ok) ok = m_ai.startBatch(payload.value("kind").toString(), payload.value("softwareIds").toArray(), payload.value("options").toObject(), &error);
        }
        else if (action == "agent.ai.check") {
            ok = payload.size() == 2 && payload.value("capabilityId").isString() && payload.value("capabilityId").toString().size() <= 128 && payload.value("allowExecution").isBool();
            if (ok) ok = m_ai.checkCapability(payload.value("capabilityId").toString(), payload.value("allowExecution").toBool(), &error);
        } else if (action == "agent.ai.evidence") {
            ok = payload.size() == 1 && payload.value("evidenceId").isString() && payload.value("evidenceId").toString().size() <= 128;
            if (ok) ok = m_ai.inspectEvidence(payload.value("evidenceId").toString(), &error);
        } else if (action == "agent.ai.history") {
            ok = payload.size() == 1 && payload.value("softwareId").isString() && payload.value("softwareId").toString().size() <= 128;
            if (ok) ok = m_ai.inspectHistory(payload.value("softwareId").toString(), &error);
        }
        else if (action == "agent.ai.start") {
            for (auto it = payload.begin(); it != payload.end(); ++it) ok = ok && QStringList{"kind", "softwareId", "options"}.contains(it.key());
            ok = ok && payload.value("kind").isString() && (!payload.contains("softwareId") || (payload.value("softwareId").isString() && payload.value("softwareId").toString().size() <= 128))
                && (!payload.contains("options") || payload.value("options").isObject());
            if (ok) ok = m_ai.start(payload.value("kind").toString(), payload.value("softwareId").toString(), payload.value("options").toObject(), &error);
            else error = tr("AI 任务输入字段无效");
        } else if (action == "agent.ai.page") {
            for (auto it = payload.begin(); it != payload.end(); ++it) ok = ok && QStringList{"offset", "limit", "softwareId"}.contains(it.key());
            for (const auto &key : {QString("offset"), QString("limit")}) if (payload.contains(key)) {
                const auto n = payload.value(key).toDouble(-1); ok = ok && payload.value(key).isDouble() && n >= 0 && n <= 100000 && n == int(n);
            }
            ok = ok && (!payload.contains("softwareId") || (payload.value("softwareId").isString() && payload.value("softwareId").toString().size() <= 128));
            if (ok) data = m_ai.page(payload.value("offset").toInt(), payload.value("limit").toInt(50), payload.value("softwareId").toString());
        } else if ((action == "agent.ai.status" || action == "agent.ai.cancel") && payload.isEmpty()) {
            if (action == "agent.ai.cancel") m_ai.cancel();
        } else { ok = false; error = tr("无效的 AI 请求"); }
        if (data.isEmpty()) data = m_ai.status();
        m_ipc.sendResponse(socket, requestId, ok, ok ? "OK" : "AI_REQUEST_REJECTED", error, data); return;
    }
    if (action.startsWith("agent.reports.")) {
        bool ok = true; QString error;
        if (action == "agent.reports.configure") {
            ok = m_reports.configurePolicy(payload, &error); rebuildReport();
        } else if ((action == "agent.reports.status" || action == "agent.reports.flush") && payload.isEmpty()) {
            rebuildReport(); if (action == "agent.reports.flush") m_reports.flush();
        } else { ok = false; error = tr("无效的报告请求"); }
        m_ipc.sendResponse(socket, requestId, ok, ok ? "OK" : "REPORT_REJECTED", error, m_reports.status()); return;
    }
    if (action.startsWith("agent.resources.")) {
        bool valid = true;
        if (action == "agent.resources.configure") {
            valid = !m_perceptionIdentity.isEmpty() && payload.contains("enabled") && payload.value("enabled").isBool();
            for (auto it = payload.begin(); it != payload.end(); ++it) valid = valid && (it.key() == "enabled" || it.key() == "intervalMs");
            const auto interval = payload.value("intervalMs").toDouble(5000);
            valid = valid && (!payload.contains("intervalMs") || payload.value("intervalMs").isDouble())
                && interval >= 1000 && interval <= 60000 && interval == int(interval);
            if (valid) { QString error; valid = m_maintenance.configure({{"resourcesEnabled", payload.value("enabled")}, {"resourceIntervalMs", int(interval)}}, &error); }
        } else if ((action == "agent.resources.status" || action == "agent.resources.sample") && payload.isEmpty()) {
            if (action == "agent.resources.sample") m_resources.sampleNow();
        } else valid = false;
        m_ipc.sendResponse(socket, requestId, valid, valid ? "OK" : "IPC_INVALID_REQUEST", valid ? QString() : tr("无效的资源采样配置"), m_resources.status());
        return;
    }
    if (action.startsWith("agent.discovery.")) {
        if (action == "agent.discovery.refresh") {
            QString error;
            const bool ok = m_discovery.refresh(payload, &error, !m_ai.hasAutomaticModel());
            m_ipc.sendResponse(socket, requestId, ok, ok ? "OK" : "DISCOVERY_REJECTED", error, m_discovery.status());
        } else if (action == "agent.discovery.page") {
            bool valid = payload.size() <= 3;
            for (auto it = payload.begin(); it != payload.end(); ++it)
                valid = valid && (it.key() == "offset" || it.key() == "limit" || it.key() == "filter");
            for (const auto &field : {QString("offset"), QString("limit")}) if (payload.contains(field)) {
                const auto n = payload.value(field).toDouble(-1);
                valid = valid && payload.value(field).isDouble() && n >= 0 && n <= 100000 && n == int(n);
            }
            valid = valid && (!payload.contains("filter") || (payload.value("filter").isString() && payload.value("filter").toString().size() <= 256));
            m_ipc.sendResponse(socket, requestId, valid, valid ? "OK" : "IPC_INVALID_REQUEST", QString(), valid ?
                m_ai.annotateSoftwarePage(m_discovery.page(payload.value("offset").toInt(), payload.value("limit").toInt(50), payload.value("filter").toString())) : QJsonObject());
        } else if ((action == "agent.discovery.status" || action == "agent.discovery.cancel") && payload.isEmpty()) {
            if (action == "agent.discovery.cancel") m_discovery.cancel();
            m_ipc.sendResponse(socket, requestId, true, "OK", QString(), m_discovery.status());
        } else m_ipc.sendResponse(socket, requestId, false, "IPC_INVALID_REQUEST", tr("无效的软件发现请求"));
        return;
    }
    if (action == "agent.inventory.status" || action == "agent.inventory.refresh" ||
            action == "agent.inventory.cancel") {
        if (!payload.isEmpty()) {
            m_ipc.sendResponse(socket, requestId, false, "IPC_INVALID_REQUEST",
                               tr("本地软件清单不接受路径或外部命令"));
            return;
        }
        if (action == "agent.inventory.refresh" && !m_inventory.refresh()) {
            m_ipc.sendResponse(socket, requestId, false, "INVENTORY_BUSY", tr("采集尚未结束"));
            return;
        }
        if (action == "agent.inventory.cancel") m_inventory.cancel();
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("本地软件清单状态"),
                           m_inventory.status());
        return;
    }
    if (action == "agent.desktop.status") {
        m_ipc.sendResponse(socket, requestId, true, "OK",
                           tr("Desktop Agent 状态已返回"), m_desktopAgent.status());
        return;
    }
    if (action == "agent.server.status") {
        m_ipc.sendResponse(socket, requestId, true, "OK",
                           tr("Agent 服务端连接状态已返回"), QJsonObject{
            {"state", m_server.state()}, {"lastError", m_server.lastError()},
            {"connected", m_server.connected()}
        });
        return;
    }
    if (action == "agent.authority.status") {
        if (!m_server.send("agent.authority.status", payload)) {
            m_ipc.sendResponse(socket, requestId, false, "AGENT_SERVER_OFFLINE",
                               tr("Agent 服务端控制通道尚未连接"));
            return;
        }
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("权限状态已上报"));
        return;
    }
    if (action == "agent.desktop.restart") {
        m_desktopAgent.restart();
        m_ipc.sendResponse(socket, requestId, true, "OK",
                           tr("Desktop Agent 已重新启动"), m_desktopAgent.status());
        return;
    }
    if (action == "agent.artifact.send.update") {
        const QString taskId = payload.value("taskId").toString().trimmed();
        const QString state = payload.value("state").toString().trimmed().toUpper();
        if (taskId.isEmpty() || !QSet<QString>{"PROGRESS", "SUCCEEDED", "FAILED"}.contains(state)) {
            m_ipc.sendResponse(socket, requestId, false, "IPC_INVALID_REQUEST",
                               tr("制品传输状态回报无效"));
            return;
        }
        m_runtime.completeArtifactTransfer(taskId, state,
                payload.value("code").toString(), payload.value("message").toString(),
                payload.value("data").toObject());
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("制品传输状态已回报"));
        return;
    }
    if (action == "task.offer") {
        m_lastProtocolCode.clear();
        m_lastProtocolMessage.clear();
        if (!m_runtime.handleEnvelope(payload.value("envelope").toObject())) {
            m_ipc.sendResponse(socket, requestId, false,
                    m_lastProtocolCode.isEmpty() ? QStringLiteral("TASK_REJECTED") : m_lastProtocolCode,
                    m_lastProtocolMessage.isEmpty() ? tr("任务被 Agent Runtime 拒绝")
                                                    : m_lastProtocolMessage);
            return;
        }
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("任务已交给 Agent Runtime"));
        return;
    }
    if (action == "task.cancel") {
        m_runtime.cancelTask(payload.value("taskId").toString());
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("任务取消请求已转交"));
        return;
    }
    if (action == "task.approve") {
        m_runtime.approveTask(payload.value("taskId").toString());
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("任务批准请求已转交"));
        return;
    }
    m_ipc.sendResponse(socket, requestId, false, "IPC_ACTION_UNSUPPORTED",
                       tr("Agent Service 不支持该动作"));
}
