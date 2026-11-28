#ifndef AGENTSERVICECLIENT_H
#define AGENTSERVICECLIENT_H

#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QQueue>
#include <QTimer>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class AgentServiceClient : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool connected READ connected NOTIFY connectedChanged)
    Q_PROPERTY(QString connectionState READ connectionState NOTIFY connectionStateChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)
    Q_PROPERTY(qint64 servicePid READ servicePid NOTIFY servicePidChanged)
    Q_PROPERTY(QString desktopAgentState READ desktopAgentState NOTIFY desktopAgentStatusChanged)
    Q_PROPERTY(qint64 desktopAgentPid READ desktopAgentPid NOTIFY desktopAgentStatusChanged)
    Q_PROPERTY(QString desktopSessionId READ desktopSessionId NOTIFY desktopAgentStatusChanged)
    Q_PROPERTY(QString agentServerState READ agentServerState NOTIFY agentServerStatusChanged)
    Q_PROPERTY(QString agentServerError READ agentServerError NOTIFY agentServerStatusChanged)
    Q_PROPERTY(QString machineServiceState READ machineServiceState NOTIFY machineServiceStateChanged)
    Q_PROPERTY(QString machineServiceError READ machineServiceError NOTIFY machineServiceStateChanged)
    Q_PROPERTY(bool machineServiceBusy READ machineServiceBusy NOTIFY machineServiceStateChanged)
    Q_PROPERTY(QString adminSessionState READ adminSessionState NOTIFY adminSessionStateChanged)
    Q_PROPERTY(QString adminSessionError READ adminSessionError NOTIFY adminSessionStateChanged)
    Q_PROPERTY(QVariantMap inventoryStatus READ inventoryStatus NOTIFY inventoryStatusChanged)
    Q_PROPERTY(QVariantMap discoveryStatus READ discoveryStatus NOTIFY discoveryStatusChanged)
    Q_PROPERTY(QVariantMap softwarePage READ softwarePage NOTIFY softwarePageChanged)
    Q_PROPERTY(QVariantMap resourceStatus READ resourceStatus NOTIFY resourceStatusChanged)
    Q_PROPERTY(QVariantMap reportStatus READ reportStatus NOTIFY reportStatusChanged)
    Q_PROPERTY(QVariantMap aiStatus READ aiStatus NOTIFY aiStatusChanged)
    Q_PROPERTY(QVariantMap capabilityPage READ capabilityPage NOTIFY capabilityPageChanged)
    Q_PROPERTY(QVariantMap maintenanceStatus READ maintenanceStatus NOTIFY maintenanceStatusChanged)

public:
    explicit AgentServiceClient(QObject *parent = nullptr);
    ~AgentServiceClient() override;

    bool connected() const { return m_authenticated; }
    QString connectionState() const { return m_connectionState; }
    QString lastError() const { return m_lastError; }
    qint64 servicePid() const { return m_servicePid; }
    QString desktopAgentState() const { return m_desktopAgentStatus.value("state").toString("UNKNOWN"); }
    qint64 desktopAgentPid() const { return m_desktopAgentStatus.value("pid").toInteger(); }
    QString desktopSessionId() const { return m_desktopAgentStatus.value("sessionId").toString(); }
    QString agentServerState() const { return m_agentServerStatus.value("state").toString("UNKNOWN"); }
    QString agentServerError() const { return m_agentServerStatus.value("lastError").toString(); }
    QString machineServiceState() const { return m_machineServiceState; }
    QString machineServiceError() const { return m_machineServiceError; }
    bool machineServiceBusy() const;
    QString adminSessionState() const { return m_adminSessionState; }
    QString adminSessionError() const { return m_adminSessionError; }
    QVariantMap inventoryStatus() const { return m_inventoryStatus.toVariantMap(); }
    QVariantMap discoveryStatus() const { return m_discoveryStatus.toVariantMap(); }
    QVariantMap softwarePage() const { return m_softwarePage.toVariantMap(); }
    QVariantMap resourceStatus() const { return m_resourceStatus.toVariantMap(); }
    QVariantMap reportStatus() const { return m_reportStatus.toVariantMap(); }
    QVariantMap aiStatus() const { return m_aiStatus.toVariantMap(); }
    QVariantMap capabilityPage() const { return m_capabilityPage.toVariantMap(); }
    QVariantMap maintenanceStatus() const { return m_maintenanceStatus.toVariantMap(); }

    Q_INVOKABLE void configure(const QString &baseUrl, const QString &deviceId,
                               const QString &deviceToken);
    Q_INVOKABLE void clearCredentials();
    Q_INVOKABLE void startAndConnect();
    Q_INVOKABLE void disconnectFromService();
    Q_INVOKABLE void updateAuthority(const QString &preset, const QString &harnessPolicy,
                                     const QString &osExecutor, const QString &activationState);
    Q_INVOKABLE void offerTask(const QJsonObject &envelope);
    Q_INVOKABLE void approveTask(const QString &taskId);
    Q_INVOKABLE void cancelTask(const QString &taskId);
    Q_INVOKABLE void reportPresence();
    Q_INVOKABLE void restartDesktopAgent();
    Q_INVOKABLE void refreshInventory();
    Q_INVOKABLE void cancelInventory();
    Q_INVOKABLE void refreshDiscovery(const QVariantMap &configuration);
    Q_INVOKABLE void cancelDiscovery();
    Q_INVOKABLE void loadSoftwarePage(int offset = 0, const QString &filter = QString());
    Q_INVOKABLE void configureResources(bool enabled, int intervalMs = 5000);
    Q_INVOKABLE void configureMaintenance(const QVariantMap &configuration);
    Q_INVOKABLE void sampleResources();
    Q_INVOKABLE void configureReports(const QVariantMap &policy);
    Q_INVOKABLE void publishReport();
    Q_INVOKABLE void configureAi(const QVariantMap &configuration);
    Q_INVOKABLE void startAi(const QString &kind, const QString &softwareId = QString(), const QVariantMap &options = QVariantMap());
    Q_INVOKABLE void cancelAi();
    Q_INVOKABLE void startAiBatch(const QString &kind, const QVariantList &softwareIds, const QVariantMap &options);
    Q_INVOKABLE void checkCapability(const QString &id, bool allowExecution);
    Q_INVOKABLE void inspectEvidence(const QString &id);
    Q_INVOKABLE void inspectCapabilityHistory(const QString &softwareId);
    Q_INVOKABLE void loadCapabilities(int offset = 0, const QString &softwareId = QString());
    Q_INVOKABLE void refreshCapabilityPage();
    Q_INVOKABLE void reportAuthorityStatus(const QJsonObject &status);
    Q_INVOKABLE void provisionWindowsServiceCredentials();
    Q_INVOKABLE void activateFullTrust();
    Q_INVOKABLE void deactivateFullTrust();
    Q_INVOKABLE void reportArtifactSendUpdate(const QString &taskId, const QString &state,
                                              const QString &code, const QString &message,
                                              const QJsonObject &data = QJsonObject());

signals:
    void aiActionFeedback(const QString &message, bool ok);
    void connectedChanged();
    void connectionStateChanged();
    void lastErrorChanged();
    void servicePidChanged();
    void desktopAgentStatusChanged();
    void agentServerStatusChanged();
    void machineServiceStateChanged();
    void adminSessionStateChanged();
    void inventoryStatusChanged();
    void discoveryStatusChanged();
    void softwarePageChanged();
    void resourceStatusChanged();
    void reportStatusChanged();
    void aiStatusChanged();
    void capabilityPageChanged();
    void maintenanceStatusChanged();
    void authoritySessionRequested(const QJsonObject &session);
    void authoritySessionRevoked(const QString &sessionId, qint64 revocationGeneration);
    void agentMessageReceived(const QString &action, const QJsonValue &payload);

private:
    struct PendingCommand { QString action; QJsonObject payload; };
    void openSocket();
    void launchService();
    void stopOwnedService();
    void authenticate();
    void readFrames();
    void processFrame(const QJsonObject &frame);
    void queueOrSend(const QString &action, const QJsonObject &payload = QJsonObject());
    QString sendRequest(const QString &action, const QJsonObject &payload = QJsonObject());
    void sendConfiguration();
    void scheduleRetry();
    void setConnectionState(const QString &value);
    void setLastError(const QString &value);
    void setAuthenticated(bool value);
    void updateDesktopAgentStatus(const QJsonObject &status);
    void updateAgentServerStatus(const QJsonObject &status);
    void updateDiscoveryStatus(const QJsonObject &status);
    void resetDiscovery();
    void updateAiStatus(const QJsonObject &status);
    void setMachineServiceState(const QString &state, const QString &error = QString());
    void launchElevatedCredentialProvisioner(const QString &packagePath);
    void pollCredentialProvisioner();
    void setAdminSessionState(const QString &state, const QString &error = QString());
    void launchElevatedAdminSession(const QString &packagePath);
    void pollAdminSession();

    QLocalSocket m_socket;
    QProcess m_ownedService;
    QString m_sessionEndpoint;
    QTimer m_retryTimer;
    QByteArray m_buffer;
    QByteArray m_secret;
    QString m_authRequestId;
    QString m_desktopStatusRequestId;
    QString m_serverStatusRequestId;
    QString m_inventoryRequestId;
    QJsonObject m_inventoryStatus{{"state", "IDLE"}, {"busy", false}};
    QString m_discoveryRequestId, m_softwarePageRequestId, m_softwareFilter;
    QJsonObject m_discoveryStatus{{"state", "UNCONFIGURED"}, {"busy", false}}, m_softwarePage;
    QString m_resourceRequestId;
    QJsonObject m_resourceStatus;
    QString m_reportRequestId;
    QJsonObject m_reportStatus;
    QString m_aiRequestId, m_capabilityRequestId, m_capabilityFilter;
    QString m_aiSaveRequestId;
    QTimer m_capabilityRefreshTimer;
    bool m_capabilityManualRefresh = false;
    QJsonObject m_aiStatus, m_capabilityPage;
    QJsonObject m_maintenanceStatus;
    QString m_maintenanceRequestId;
    QString m_machineProvisionRequestId;
    QString m_adminProvisionRequestId;
    QString m_connectionState = "DISCONNECTED";
    QString m_lastError;
    QString m_deviceId;
    QString m_deviceToken;
    QString m_baseUrl;
    QJsonObject m_authority;
    QJsonObject m_desktopAgentStatus{{"state", "UNKNOWN"}};
    QJsonObject m_agentServerStatus{{"state", "UNKNOWN"}};
    QQueue<PendingCommand> m_pending;
    qint64 m_servicePid = 0;
    int m_retryAttempt = 0;
    bool m_authenticated = false;
    bool m_manualDisconnect = true;
    bool m_launchAttempted = false;
    QString m_machineServiceState = "IDLE";
    QString m_machineServiceError;
    QTimer m_machineProvisionPoll;
    quintptr m_machineProvisionProcess = 0;
    QString m_adminSessionState = "IDLE";
    QString m_adminSessionError;
    QTimer m_adminSessionPoll;
    quintptr m_adminSessionProcess = 0;
    quintptr m_adminStopEvent = 0;
    bool m_adminActivationRequested = false;
};

#endif
