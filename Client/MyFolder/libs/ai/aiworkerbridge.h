#pragma once
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QTimer>

class AiWorkerBridge : public QObject {
    Q_OBJECT
public:
    explicit AiWorkerBridge(QObject *parent = nullptr);
    ~AiWorkerBridge() override;
    bool setRuntime(const QString &python, const QString &script, QString *error = nullptr);
    bool startJob(const QString &jobId, const QJsonObject &payload, QString *error = nullptr);
    void sendToolResult(const QString &correlationId, const QJsonObject &result);
    void cancel();
    void stop();
    QJsonObject status() const;
    static bool ordinaryProcess();
    static QJsonObject redactData(const QJsonObject &value, const QString &secret);
signals:
    void statusChanged(const QJsonObject &status);
    void progress(const QString &jobId, const QJsonObject &progress);
    void toolRequested(const QString &jobId, const QString &correlationId, const QJsonObject &request);
    void jobFinished(const QString &jobId, bool ok, const QJsonObject &result, const QString &code, const QString &message);
    void cancellationRequested(const QString &jobId);
private:
    void launch();
    void startConnectionTestDeadline(const QJsonObject &payload);
    void readFrames();
    void handleFrame(const QJsonObject &frame);
    bool write(const QString &type, const QJsonObject &payload = {}, const QString &correlation = {});
    void fail(const QString &code, const QString &message);
    void finish(bool ok, const QJsonObject &result, const QString &code, const QString &message);
    QJsonObject sanitized(const QJsonObject &value) const;
    void announce();
    QProcess m_process;
    QTimer m_startDeadline, m_jobDeadline, m_cancelDeadline;
    QString m_python, m_script, m_jobId, m_secret, m_state = "STOPPED", m_error;
    QJsonObject m_pending, m_progress;
    QByteArray m_buffer;
    QSet<QString> m_pendingTools;
    qsizetype m_outputBytes = 0, m_stderrBytes = 0;
    bool m_ready = false, m_stopping = false, m_failing = false, m_timedOut = false;
};
