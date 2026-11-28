#ifndef AGENTSERVICEHOST_H
#define AGENTSERVICEHOST_H

#include "../../agentruntime.h"
#include "../../libs/secure-ipc/agentipcserver.h"
#include "desktopagentsupervisor.h"
#include "agentserverconnection.h"
#include "../../libs/perception/deviceinventory.h"
#include "../../libs/perception/softwarediscovery.h"
#include "../../libs/perception/resourcemonitor.h"
#include "../../libs/perception/reportpublisher.h"
#include "../../libs/perception/perceptionmaintenance.h"
#include "../../libs/ai/aiservice.h"

class QLocalSocket;

struct AgentServiceHostOptions
{
    bool enableLocalIpc = true;
    bool superviseDesktopAgent = true;
    bool clientSession = false;
    QString credentialPath;
    SecureCredentialStore::Scope credentialScope = SecureCredentialStore::Scope::CurrentUser;
    QString desktopServerName;
    QByteArray desktopSecret;
    QString desktopSecretFilePath;
    QString connectionRole = "SESSION_AGENT";
    QString fixedOsExecutor;
};

class AgentServiceHost : public QObject
{
    Q_OBJECT

public:
    explicit AgentServiceHost(const AgentServiceHostOptions &options = {},
                              QObject *parent = nullptr);
    ~AgentServiceHost() override;
    bool start(const QString &serverName, const QByteArray &secret);
    bool configureTransient(const QString &baseUrl, const QString &deviceId,
                            const QString &deviceToken);
    QString lastError() const { return m_ipc.lastError(); }

private:
    void configurePerception(const QString &server, const QString &deviceId);
    void rebuildReport();
    void handleRequest(QLocalSocket *socket, const QString &requestId,
                       const QString &action, const QJsonObject &payload);

    AgentIpcServer m_ipc;
    AgentRuntime m_runtime;
    DeviceInventory m_inventory;
    SoftwareDiscovery m_discovery;
    ResourceMonitor m_resources;
    PerceptionMaintenance m_maintenance{&m_discovery, &m_resources};
    ReportPublisher m_reports;
    AiService m_ai{&m_runtime, &m_discovery};
    QString m_perceptionIdentity;
    DesktopAgentSupervisor m_desktopAgent;
    AgentServerConnection m_server;
    AgentServiceHostOptions m_options;
    QString m_lastProtocolCode;
    QString m_lastProtocolMessage;
};

#endif
