#pragma once
#include "../../agentruntime.h"
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QStringList>
#include <atomic>
#include <memory>

class LocalExecutionGateway : public QObject {
    Q_OBJECT
public:
    explicit LocalExecutionGateway(AgentRuntime *runtime, QObject *parent = nullptr);
    bool begin(const QString &jobId, const QJsonObject &software, const QString &root,
                bool allowExecution, QString *error = nullptr, bool metadataOnly = false, bool healthProbe = false,
                bool softwareResearch = false, const QJsonObject &researchConfiguration = {});
    void dispatch(const QString &jobId, const QString &correlationId, const QJsonObject &request);
    void cancel();
    void end();
    bool busy() const { return !m_tasks.isEmpty(); }
    QJsonObject evidence(const QString &jobId) const;
    QJsonArray researchScopes() const;
    QJsonObject status() const;
    bool approve(const QString &taskId);
signals:
    void toolResult(const QString &jobId, const QString &correlationId, const QJsonObject &result);
    void statusChanged(const QJsonObject &status);
private:
    struct Task { QString jobId, correlationId, evidenceId, tool, taskId; QJsonObject request; };
    struct ResearchPage {
        QJsonObject query;
        QJsonObject snapshot;
        qsizetype offset = 0;
        int page = 1;
    };
    void complete(const Task &task, const QJsonObject &event);
    void completeResearchPage(const Task &task, ResearchPage state);
    QString resolve(const QString &relative, bool directory, QString *error, const QString &rootOverride = {}) const;
    QString evidenceRoot(const QString &scope) const;
    QString researchRoot(const QString &scope) const;
    bool researchPathExcluded(const QString &path) const;
    QJsonObject inspectHealthFile(const QString &path, bool registered) const;
    AgentRuntime *m_runtime;
    QString m_jobId, m_root, m_entry;
    bool m_allowExecution = false, m_cancelling = false;
    bool m_metadataOnly = false;
    bool m_healthProbe = false;
    bool m_softwareResearch = false;
    bool m_launchBlocked = false;
    QString m_healthFile;
    bool m_hadInstallLocation = false;
    QString m_softwareName;
    QHash<QString, QString> m_researchRoots;
    QStringList m_researchExclusions;
    QHash<QString, Task> m_tasks;
    std::shared_ptr<std::atomic_bool> m_researchCancel;
    QHash<QString, ResearchPage> m_researchPages;
    QStringList m_researchPageOrder;
    QSet<QString> m_seenCorrelations;
    QJsonObject m_evidence;
    QJsonObject m_approval;
    int m_toolCount = 0;
};
