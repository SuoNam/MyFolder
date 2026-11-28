#pragma once
#include "softwarediscovery.h"
#include "resourcemonitor.h"
#include <QElapsedTimer>

// Scheduling is deterministic and never starts paid AI calls or programs.
class PerceptionMaintenance : public QObject {
    Q_OBJECT
public:
    PerceptionMaintenance(SoftwareDiscovery *discovery, ResourceMonitor *resources, const QString &storageRoot = {}, QObject *parent = nullptr);
    ~PerceptionMaintenance() override;
    void configureIdentity(const QString &server, const QString &deviceId);
    void clearIdentity();
    bool configure(const QJsonObject &policy, QString *error = nullptr);
    void setScopedDiscoveryAllowed(bool allowed);
    QJsonObject status() const;
signals:
    void statusChanged(const QJsonObject &status);
private:
    void load();
    void apply();
    void tick();
    QString m_storageRoot, m_owner, m_error, m_operation;
    QJsonObject m_policy;
    QFutureWatcher<QJsonObject> m_io;
    QTimer m_timer;
    QElapsedTimer m_elapsed;
    bool m_active = false, m_ready = false;
    bool m_scopedAllowed = false, m_refreshPending = false, m_startAttempted = false;
    quint64 m_generation = 0, m_runningGeneration = 0;
    SoftwareDiscovery *m_discovery;
    ResourceMonitor *m_resources;
};
