#include "windowssessionlifetime.h"

#ifdef Q_OS_WIN
#include <system_error>
#include <windows.h>

WindowsSessionLifetime::~WindowsSessionLifetime()
{
    if (m_watchShutdown) SetEvent(reinterpret_cast<HANDLE>(m_watchShutdown));
    if (m_watcher.joinable()) m_watcher.join();
    if (m_watchShutdown) CloseHandle(reinterpret_cast<HANDLE>(m_watchShutdown));
    if (m_parent) CloseHandle(reinterpret_cast<HANDLE>(m_parent));
    if (m_stopEvent) CloseHandle(reinterpret_cast<HANDLE>(m_stopEvent));
    // Close last: this also terminates this process if it is still running.
    if (m_job) CloseHandle(reinterpret_cast<HANDLE>(m_job));
}

bool WindowsSessionLifetime::initialize(quint32 parentPid, const QString &stopEventName)
{
    if (stopEventName.isEmpty()) { m_lastError = ERROR_INVALID_PARAMETER; return false; }
    return initializeForParent(parentPid, stopEventName);
}

bool WindowsSessionLifetime::initializeForParent(quint32 parentPid, const QString &stopEventName)
{
    if (m_parent || m_stopEvent || m_job || !parentPid
            || parentPid == GetCurrentProcessId()) {
        m_lastError = ERROR_INVALID_PARAMETER;
        return false;
    }
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    if (!parent) { m_lastError = GetLastError(); return false; }
    HANDLE stop = stopEventName.isEmpty() ? nullptr : OpenEventW(SYNCHRONIZE, FALSE,
                            reinterpret_cast<LPCWSTR>(stopEventName.utf16()));
    if (!stop && !stopEventName.isEmpty()) {
        m_lastError = GetLastError();
        CloseHandle(parent);
        return false;
    }
    if (WaitForSingleObject(parent, 0) != WAIT_TIMEOUT
            || (stop && WaitForSingleObject(stop, 0) != WAIT_TIMEOUT)) {
        m_lastError = ERROR_CANCELLED;
        if (stop) CloseHandle(stop);
        CloseHandle(parent);
        return false;
    }
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        m_lastError = GetLastError();
        if (stop) CloseHandle(stop);
        CloseHandle(parent);
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    // No BREAKAWAY_OK/SILENT_BREAKAWAY_OK: normal/detached descendants remain
    // in the session. This is lifecycle ownership, not a command whitelist.
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))
            || !AssignProcessToJobObject(job, GetCurrentProcess())) {
        m_lastError = GetLastError();
        CloseHandle(job);
        if (stop) CloseHandle(stop);
        CloseHandle(parent);
        return false; // Never accept work without process-tree containment.
    }
    m_parent = reinterpret_cast<quintptr>(parent);
    m_stopEvent = reinterpret_cast<quintptr>(stop);
    m_job = reinterpret_cast<quintptr>(job);
    HANDLE shutdown = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!shutdown) { m_lastError = GetLastError(); return false; }
    m_watchShutdown = reinterpret_cast<quintptr>(shutdown);
    try {
        m_watcher = std::thread([parent, stop, shutdown, job] {
            const HANDLE waits[] = {parent, shutdown, stop};
            const DWORD result = WaitForMultipleObjects(stop ? 3 : 2, waits, FALSE, INFINITE);
            if (result != WAIT_OBJECT_0 + 1)
                TerminateJobObject(job, ERROR_SUCCESS);
        });
    } catch (const std::system_error &) {
        m_lastError = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    return true;
}

void WindowsSessionLifetime::terminate()
{
    if (m_job) TerminateJobObject(reinterpret_cast<HANDLE>(m_job), ERROR_SUCCESS);
}
#endif
