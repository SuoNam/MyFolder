#ifndef AGENTRUNTIME_H
#define AGENTRUNTIME_H

#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <memory>

class AgentRuntime : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool configured READ configured NOTIFY configuredChanged)
    Q_PROPERTY(int activeTaskCount READ activeTaskCount NOTIFY tasksChanged)
    Q_PROPERTY(QString lastTaskId READ lastTaskId NOTIFY tasksChanged)
    Q_PROPERTY(QString lastTaskState READ lastTaskState NOTIFY tasksChanged)
    Q_PROPERTY(QString authorityPreset READ authorityPreset WRITE setAuthorityPreset NOTIFY authorityPresetChanged)
    Q_PROPERTY(QString authorityHarnessPolicy READ authorityHarnessPolicy NOTIFY authorityPresetChanged)
    Q_PROPERTY(QString authorityOsExecutor READ authorityOsExecutor NOTIFY authorityPresetChanged)
    Q_PROPERTY(QString authorityActivationState READ authorityActivationState NOTIFY authorityPresetChanged)

public:
    explicit AgentRuntime(QObject *parent = nullptr);
    ~AgentRuntime() override;

    bool configured() const { return !m_deviceId.isEmpty() && !m_deviceToken.isEmpty(); }
    int activeTaskCount() const { return m_pending.size() + m_processes.size()
                + m_serviceTasks.size() + m_desktopTasks.size() + m_environmentTasks.size()
                + m_artifactTasks.size() + m_applicationTasks.size(); }
    QString lastTaskId() const { return m_lastTaskId; }
    QString lastTaskState() const { return m_lastTaskState; }
    QString authorityPreset() const { return m_authorityPreset; }
    QString authorityHarnessPolicy() const { return m_authorityHarnessPolicy; }
    QString authorityOsExecutor() const { return m_authorityOsExecutor; }
    QString authorityActivationState() const { return m_authorityActivationState; }

    Q_INVOKABLE void configure(const QString &deviceId, const QString &deviceToken);
    void configureForServer(const QString &server, const QString &deviceId, const QString &deviceToken);
    Q_INVOKABLE void clearCredentials();
    Q_INVOKABLE bool handleEnvelope(const QJsonObject &envelope);
    Q_INVOKABLE void approveTask(const QString &taskId);
    Q_INVOKABLE void cancelTask(const QString &taskId);
    Q_INVOKABLE void reportPresence();
    Q_INVOKABLE bool verifyEnvelope(const QJsonObject &envelope) const;
    Q_INVOKABLE void setAuthorityState(const QString &preset, const QString &harnessPolicy,
                                       const QString &osExecutor, const QString &activationState);
    Q_INVOKABLE void completeDesktopAction(const QString &taskId, bool ok,
                                           const QString &code, const QString &message,
                                           const QJsonObject &data = QJsonObject());
    Q_INVOKABLE void completeArtifactTransfer(const QString &taskId, const QString &state,
                                              const QString &code, const QString &message,
                                              const QJsonObject &data = QJsonObject());
    void setDesktopSessionStatus(const QJsonObject &status);
    void setAuthorityPreset(const QString &preset);
    // Internal authenticated local callers only. Not exposed as a QML or IPC command.
    bool submitLocalTool(const QString &taskId, const QString &capability, const QJsonObject &payload,
                          const QStringList &readRoots, const QString &traceId,
                          int timeoutMs = 30000, bool requireApproval = false);
    bool ownsLocalTask(const QString &taskId) const { return m_localTasks.contains(taskId); }

signals:
    void configuredChanged();
    void tasksChanged();
    void authorityPresetChanged();
    void sendAgentMessage(const QString &action, const QJsonValue &payload);
    void protocolRejected(const QString &code, const QString &message);
    void desktopActionRequested(const QString &taskId, const QString &action,
                                const QJsonObject &payload);
    void artifactTransferRequested(const QString &taskId, const QJsonObject &payload);
    void artifactTransferCancellationRequested(const QString &taskId);
    void localToolEvent(const QString &taskId, const QJsonObject &event);

private:
    struct ProcessTask;
    void execute(const QJsonObject &envelope, bool emitAccepted = true);
    void executeTerminal(const QJsonObject &envelope);
    void executeProcessList(const QJsonObject &envelope);
    void executeProcessStart(const QJsonObject &envelope);
    void executeProcessTerminate(const QJsonObject &envelope);
    void executeServiceList(const QJsonObject &envelope);
    void executeServiceControl(const QJsonObject &envelope);
    void executeDesktopOpen(const QJsonObject &envelope);
    void executeDesktopObservation(const QJsonObject &envelope);
    void executeBuildEnvironmentSnapshot(const QJsonObject &envelope);
    void executeBuild(const QJsonObject &envelope);
    void executeArtifactManifest(const QJsonObject &envelope);
    void executeArtifactSend(const QJsonObject &envelope);
    void executeArtifactInspection(const QJsonObject &envelope, bool dispatchTransfer);
    void executeApplicationInstall(const QJsonObject &envelope);
    void executeApplicationUninstall(const QJsonObject &envelope);
    void executeApplicationRepair(const QJsonObject &envelope);
    void executeApplicationPackage(const QJsonObject &envelope, const QString &operation);
    void executeWorkspaceAuthorize(const QJsonObject &envelope);
    void executeWorkspaceRevoke(const QJsonObject &envelope);
    void executeWorkspaceList(const QJsonObject &envelope);
    void executeWorkspaceLockAcquire(const QJsonObject &envelope);
    void executeWorkspaceLockRelease(const QJsonObject &envelope);
    void executeWorkspaceLockList(const QJsonObject &envelope);
    void executeFileList(const QJsonObject &envelope);
    void executeFileRead(const QJsonObject &envelope);
    void executeFileHash(const QJsonObject &envelope);
    void executeFileSearch(const QJsonObject &envelope);
    void executeFileWrite(const QJsonObject &envelope);
    void executeFileApplyPatch(const QJsonObject &envelope);
    void executeFileMkdir(const QJsonObject &envelope);
    void executeFileCopy(const QJsonObject &envelope);
    void executeFileMove(const QJsonObject &envelope);
    void executeFileDelete(const QJsonObject &envelope);
    void executeGitStatus(const QJsonObject &envelope);
    void executeGitDiff(const QJsonObject &envelope);
    void executeGitLog(const QJsonObject &envelope);
    void executeGitBranchCreate(const QJsonObject &envelope);
    void executeGitCommit(const QJsonObject &envelope);
    void startProcess(const QJsonObject &envelope, const QString &program,
                      const QStringList &arguments);
    void readProcessOutput(const QString &taskId, bool standardError);
    void completeProcess(const QString &taskId, int exitCode, int exitStatus);
    void stopProcesses(bool reportCancellation);
    QString resolveAuthorizedExistingPath(const QString &path, bool requireDirectory,
                                          QString *code, QString *message) const;
    QString resolveAuthorizedExistingEntry(const QString &path, QString *code,
                                           QString *message) const;
    QString resolveAuthorizedTargetPath(const QString &path, QString *code,
                                        QString *message) const;
    bool fullAccessHarnessActive() const;
    bool isAuthorizedPath(const QString &canonicalPath) const;
    bool isWorkspaceRoot(const QString &canonicalPath) const;
    QString workspaceRootForPath(const QString &canonicalPath) const;
    void purgeExpiredWorkspaceLocks();
    bool validateWorkspaceMutationLock(const QStringList &paths, const QJsonObject &payload,
                                       QString *code, QString *message,
                                       QJsonObject *details = nullptr);
    static QString fileSha256(const QString &path, QString *error);
    void emitEvent(const QString &taskId, const QString &eventType, const QString &state,
                   const QJsonObject &data = QJsonObject(), const QString &code = QString(),
                   const QString &message = QString());
    void rememberFinal(const QString &taskId, const QJsonObject &event);
    void expirePendingTasks();
    void scheduleDeadlineSweep();
    void renewExecutionLeases();
    void updateLeaseTimer();
    static bool deadlineExpired(const QJsonObject &envelope);
    void loadState();
    void saveState() const;
    void discardLocalState();
    static QByteArray canonicalJson(const QJsonValue &value);
    static QByteArray hmacSha256(const QByteArray &key, const QByteArray &message);

    QString m_deviceId;
    QSet<QString> m_localTasks;
    QHash<QString, QStringList> m_localReadRoots;
    QString m_currentLocalTask;
    QString m_deviceToken;
    QString m_stateDeviceId;
    QString m_stateTrustRealm;
    QString m_authorityPreset = "STANDARD";
    QString m_authorityHarnessPolicy = "STANDARD";
    QString m_authorityOsExecutor = "USER";
    QString m_authorityActivationState = "ACTIVE";
    QString m_lastTaskId;
    QString m_lastTaskState;
    QJsonObject m_desktopSessionStatus{{"state", "UNKNOWN"}};
    QHash<QString, QJsonObject> m_pending;
    QHash<QString, ProcessTask *> m_processes;
    QHash<QString, QString> m_serviceTasks;
    QHash<QString, QString> m_desktopTasks;
    QHash<QString, QString> m_environmentTasks;
    QHash<QString, std::shared_ptr<std::atomic_bool>> m_artifactTasks;
    QHash<QString, QString> m_artifactTaskKeys;
    QSet<QString> m_artifactTransferTasks;
    QHash<QString, std::shared_ptr<std::atomic_bool>> m_applicationTasks;
    QHash<QString, QString> m_applicationTaskKeys;
    QHash<QString, QJsonObject> m_workspaces;
    QHash<QString, QJsonObject> m_workspaceLocks;
    QHash<QString, QJsonObject> m_finalEvents;
    QSet<QString> m_nonces;
    QSet<QString> m_leasedTasks;
    QString m_leaseOwner;
    QTimer m_deadlineTimer;
    QTimer m_leaseTimer;
    quint64 m_runtimeGeneration = 0;
};

#endif
