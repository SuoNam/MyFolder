#pragma once
#include "scopedscanner.h"
#include <QFutureWatcher>
#include <QObject>

class SoftwareDiscovery : public QObject
{
    Q_OBJECT
public:
    explicit SoftwareDiscovery(const QString &storageRoot = {}, QObject *parent = nullptr);
    ~SoftwareDiscovery() override;
    void configureIdentity(const QString &server, const QString &deviceId);
    void clearIdentity();
    bool refresh(const QJsonObject &configuration, QString *error = nullptr, bool registeredOnly = false);
    void cancel();
    QJsonObject status() const;
    QJsonObject page(int offset, int limit, const QString &filter) const;
    QJsonArray records() const { return m_records; }
signals:
    void statusChanged(const QJsonObject &status);
    void inventoryObserved(const QJsonObject &snapshot);
private:
    void restore();
    QString databasePath() const;
    QString m_storageRoot, m_owner, m_state = "UNCONFIGURED", m_error, m_jobId;
    QJsonObject m_metadata, m_progress;
    QJsonArray m_records;
    QFutureWatcher<QJsonObject> m_watcher;
    std::shared_ptr<std::atomic_bool> m_cancel;
    quint64 m_generation = 0, m_runningGeneration = 0;
    bool m_loading = false, m_active = false;
    bool m_observedInSession = false;
};
