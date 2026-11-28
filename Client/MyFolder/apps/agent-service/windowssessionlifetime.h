#ifndef WINDOWSSESSIONLIFETIME_H
#define WINDOWSSESSIONLIFETIME_H

#include <QString>
#include <QtGlobal>

#ifdef Q_OS_WIN
#include <thread>
// Owned by the session executor, not the UI. The unnamed, non-inheritable
// job handle is closed by Windows even if the executor crashes.
class WindowsSessionLifetime final
{
public:
    WindowsSessionLifetime() = default;
    ~WindowsSessionLifetime();
    Q_DISABLE_COPY_MOVE(WindowsSessionLifetime)

    bool initialize(quint32 parentPid, const QString &stopEventName);
    bool initializeForParent(quint32 parentPid, const QString &stopEventName = {});
    void terminate();
    quint32 lastError() const { return m_lastError; }

private:
    quintptr m_parent = 0;
    quintptr m_stopEvent = 0;
    quintptr m_job = 0;
    quintptr m_watchShutdown = 0;
    std::thread m_watcher;
    quint32 m_lastError = 0;
};
#endif
#endif
