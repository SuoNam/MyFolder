#pragma once
#include <QProcess>

// Lifetime containment, not a security sandbox. Detached user requests and OS
// installers deliberately use their existing, separate lifecycle policy.
class TaskProcess : public QProcess {
public:
    explicit TaskProcess(bool contained, QObject *parent = nullptr);
    ~TaskProcess() override;
    void terminateTree();
    void killTree();
    void releaseTree();
    QString containmentError() const { return m_error; }
    QString containmentKind() const;
private:
    void attach();
    bool m_contained;
    quintptr m_job = 0;
    qint64 m_group = 0;
    QString m_error;
};
