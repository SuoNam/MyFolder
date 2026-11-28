#pragma once
#include "aiworkerbridge.h"
#include "localexecutiongateway.h"
#include "../perception/softwarediscovery.h"
#include <QFutureWatcher>
#include <QFileSystemWatcher>
#include <QTimer>
#include <QQueue>
#include <array>

class AiService : public QObject {
    Q_OBJECT
public:
    AiService(AgentRuntime *runtime, SoftwareDiscovery *discovery, const QString &storageRoot = {}, QObject *parent = nullptr);
    ~AiService() override;
    void configureIdentity(const QString &server, const QString &deviceId);
    void clearIdentity();
    bool configureModel(const QJsonObject &configuration, QString *error = nullptr);
    bool start(const QString &kind, const QString &softwareId, const QJsonObject &options, QString *error = nullptr);
    bool startBatch(const QString &kind, const QJsonArray &softwareIds, const QJsonObject &options, QString *error = nullptr);
    void cancel();
    bool checkCapability(const QString &id, bool allowExecution, QString *error = nullptr);
    bool inspectEvidence(const QString &id, QString *error = nullptr);
    bool inspectHistory(const QString &softwareId, QString *error = nullptr);
    QJsonObject status() const;
    QJsonObject page(int offset, int limit, const QString &softwareId = {}) const;
    QJsonObject annotateSoftwarePage(QJsonObject page) const;
    QJsonObject reportData() const;
    bool hasAutomaticModel() const;
signals:
    void statusChanged(const QJsonObject &status);
private:
    void restore();
    void announce();
    void finishJob(bool ok, const QString &code, const QString &message);
    void onWorkerFinished(const QString &id, bool ok, const QJsonObject &result, const QString &code, const QString &message);
    QString ownedPath(const QString &name) const;
    QString runtimePython() const;
    QString runtimeScript() const;
    QJsonObject publicConfiguration() const;
    QJsonObject software(const QString &id) const;
    QJsonObject effectiveCapability(QJsonObject row) const;
    void rebuildSoftwareIndex();
    void rebuildWatches();
    void onProbeFinished(const QJsonObject &result);
    void advanceBatch();
    void advanceAutomatic();
    struct AutoLane {
        explicit AutoLane(AgentRuntime *runtime) : gateway(runtime) {}
        AiWorkerBridge worker;
        LocalExecutionGateway gateway;
        QJsonObject context;
        quint64 epoch = 0;
    };
    struct AutoSave { QJsonObject context, result, proofs; quint64 epoch = 0; };
    bool automaticBusy() const;
    int activeAutomatic() const;
    bool startAutomatic(AutoLane &lane, const QJsonObject &software, const QString &kind,
                        const QString &root, QString *error);
    void saveNextAutomatic();
    void recordAutomatic(const QJsonObject &context, bool ok, const QString &code, const QString &message);
    void logAutomaticFailure(const QJsonObject &context, const QString &code, const QString &message, const QString &phase = {});
    void persistInvalidations();
    AgentRuntime *m_runtime;
    SoftwareDiscovery *m_discovery;
    AiWorkerBridge m_worker;
    LocalExecutionGateway m_gateway;
    QFutureWatcher<QJsonObject> m_io;
    QString m_storageRoot, m_owner, m_state = "UNCONFIGURED", m_error, m_operation;
    QJsonObject m_configuration, m_catalog, m_context, m_lastJob;
    std::shared_ptr<std::atomic_bool> m_cancel;
    quint64 m_generation = 0, m_runningGeneration = 0;
    bool m_ioActive = false, m_ready = false;
    QHash<QString, QJsonObject> m_softwareIndex;
    qint64 m_sourceRevision = -1;
    QFileSystemWatcher m_changes;
    QTimer m_freshness;
    QTimer m_automatic;
    QJsonObject m_autoStatus;
    QJsonArray m_failureEntries;
    QString m_failureLogError;
    QSet<QString> m_missingRootLogged;
    QHash<QString, QString> m_autoAttempts;
    bool m_autoPaused = false;
    QSet<QString> m_healthAttempts;
    QJsonObject m_pendingConfiguration;
    bool m_pendingModelTest = false;
    std::array<std::unique_ptr<AutoLane>, 3> m_autoLanes;
    QQueue<AutoSave> m_autoSaves;
    AutoSave m_autoSaving;
    QHash<QString, QSet<QString>> m_watchOwners;
    QSet<QString> m_invalidated;
    quint64 m_viewRevision = 0;
    QJsonObject m_lastEvidence;
    QJsonObject m_lastHistory;
    QJsonArray m_queue;
    QJsonObject m_batch;
    bool m_batchDispatch = false;
    quint64 m_environmentEpoch = 0, m_jobEnvironmentEpoch = 0;
};
