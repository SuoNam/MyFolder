#pragma once
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QTimer>
#include <optional>

struct NetworkCounters {
    quint64 received = 0, sent = 0;
    bool available = false;
};
struct ResourceSample {
    qint64 monotonicMs = 0;
    QString sampledAt;
    quint64 cpuTotal = 0, cpuIdle = 0;
    bool cpuAvailable = false;
    QJsonObject memory;
    QJsonArray interfaces, routes, issues, volumes;
    QMap<QString, NetworkCounters> counters;
    bool volumesSampled = false;
};

class ResourceMonitor : public QObject {
    Q_OBJECT
public:
    explicit ResourceMonitor(QObject *parent = nullptr);
    ~ResourceMonitor() override;
    void start(int intervalMs = 5000);
    void stop();
    void sampleNow();
    QJsonObject status() const;
    static ResourceSample readNative(bool includeVolumes = true);
    static QJsonObject derive(const ResourceSample &current, const std::optional<ResourceSample> &previous = {});
signals:
    void statusChanged(const QJsonObject &status);
private:
    QTimer m_timer;
    QFutureWatcher<ResourceSample> m_watcher;
    std::optional<ResourceSample> m_previous;
    QJsonObject m_snapshot;
    QString m_error;
    bool m_active = false, m_enabled = false;
    quint64 m_generation = 0, m_runningGeneration = 0;
    qint64 m_lastVolumeSampleMs = 0;
};
