#ifndef DEVICEINVENTORY_H
#define DEVICEINVENTORY_H

#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <atomic>
#include <memory>

// Read-only local inventory. No disk scan, model call,
// executable discovery or upload is performed by this component.
class DeviceInventory : public QObject
{
    Q_OBJECT
public:
    explicit DeviceInventory(QObject *parent = nullptr);
    ~DeviceInventory() override;
    bool refresh();
    void adoptSnapshot(const QJsonObject &snapshot);
    void cancel();
    void clear();
    QJsonObject status() const;
    static QJsonObject collect(const std::shared_ptr<std::atomic_bool> &cancelled);
    static QJsonArray parsePackageList(const QByteArray &output, const QString &source,
                                      bool *truncated = nullptr);
signals:
    void statusChanged(const QJsonObject &status);
private:
    QFutureWatcher<QJsonObject> m_watcher;
    std::shared_ptr<std::atomic_bool> m_cancel;
    QJsonObject m_snapshot;
    QString m_state = "IDLE";
    QString m_error;
    QString m_jobId;
    quint64 m_generation = 0;
    quint64 m_runningGeneration = 0;
};

#endif
