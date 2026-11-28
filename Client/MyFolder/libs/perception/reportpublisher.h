#pragma once
#include <QFutureWatcher>
#include <QJsonObject>
#include <QTimer>

class ReportPublisher : public QObject {
    Q_OBJECT
public:
    explicit ReportPublisher(const QString &storageRoot = {}, QObject *parent = nullptr);
    ~ReportPublisher() override;
    void configureIdentity(const QString &server, const QString &deviceId);
    void clearIdentity();
    bool configurePolicy(const QJsonObject &policy, QString *error = nullptr);
    QJsonObject policy() const;
    void updateData(const QJsonObject &data);
    void setConnected(bool connected);
    void negotiate(bool supported, bool chunked = false);
    void acknowledge(const QJsonObject &ack);
    void flush();
    QJsonObject status() const;
signals:
    void statusChanged(const QJsonObject &status);
    void sendRequested(const QJsonObject &report);
    void chunkRequested(const QJsonObject &chunk);
private:
    void load();
    void save();
    void sendPending();
    QString statePath() const;
    QTimer m_interval, m_retry;
    QFutureWatcher<QJsonObject> m_io;
    QString m_storageRoot, m_owner, m_error, m_savedPending;
    QJsonObject m_document, m_latest;
    bool m_active = false, m_loading = false, m_saveAgain = false, m_dirty = false;
    bool m_connected = false, m_supported = false, m_forceFull = true, m_inFlight = false;
    bool m_chunked = false;
    quint64 m_generation = 0, m_runningGeneration = 0;
};
