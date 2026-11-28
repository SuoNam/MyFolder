#include "taskprocess.h"
#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#elif defined(Q_OS_UNIX)
#include <signal.h>
#include <unistd.h>
#endif

TaskProcess::TaskProcess(bool contained, QObject *parent) : QProcess(parent), m_contained(contained) {
    if (!contained) return;
#ifdef Q_OS_WIN
    // Start suspended: no program code can create children before job assignment.
    setCreateProcessArgumentsModifier([](CreateProcessArguments *args) { args->flags |= CREATE_SUSPENDED | CREATE_NO_WINDOW; });
#elif defined(Q_OS_UNIX)
    setUnixProcessParameters(UnixProcessFlag::CreateNewSession | UnixProcessFlag::CloseFileDescriptors);
#endif
    connect(this, &QProcess::started, this, [this] { attach(); }, Qt::DirectConnection);
}
TaskProcess::~TaskProcess() { releaseTree(); }
void TaskProcess::attach() {
    m_group = processId();
#ifdef Q_OS_WIN
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    const HANDLE process = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(m_group));
    bool assigned = job && process && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))
        && AssignProcessToJobObject(job, process);
    if (process) CloseHandle(process);
    bool resumed = false;
    if (assigned) {
        m_job = quintptr(job);
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot != INVALID_HANDLE_VALUE) {
            THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
            if (Thread32First(snapshot, &entry)) do {
                if (entry.th32OwnerProcessID != DWORD(m_group)) continue;
                const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
                if (thread) { resumed = ResumeThread(thread) != DWORD(-1) || resumed; CloseHandle(thread); }
            } while (Thread32Next(snapshot, &entry));
            CloseHandle(snapshot);
        }
    } else if (job) CloseHandle(job);
    if (!assigned || !resumed) { m_error = QStringLiteral("无法建立任务进程树容器，已停止启动"); killTree(); }
#endif
}
void TaskProcess::terminateTree() {
#if defined(Q_OS_UNIX)
    if (m_contained && m_group > 1) { ::kill(-pid_t(m_group), SIGTERM); return; }
#endif
    // Windows console programs do not reliably handle WM_CLOSE; give the main
    // process a grace period and close/terminate the job on hard cancellation.
    terminate();
}
void TaskProcess::killTree() {
#ifdef Q_OS_WIN
    if (m_job) TerminateJobObject(reinterpret_cast<HANDLE>(m_job), 1);
#elif defined(Q_OS_UNIX)
    if (m_contained && m_group > 1) ::kill(-pid_t(m_group), SIGKILL);
#endif
    if (state() != QProcess::NotRunning) kill();
}
void TaskProcess::releaseTree() {
    if (!m_contained) return;
#ifdef Q_OS_WIN
    if (m_job) { CloseHandle(reinterpret_cast<HANDLE>(m_job)); m_job = 0; }
#elif defined(Q_OS_UNIX)
    // A program can deliberately escape with setsid; process groups are not a
    // Linux cgroup sandbox. Keep that limitation explicit in the support matrix.
    if (m_group > 1) ::kill(-pid_t(m_group), SIGKILL);
#endif
    m_group = 0;
}
QString TaskProcess::containmentKind() const {
    if (!m_contained) return "EXTERNAL_LIFECYCLE";
#ifdef Q_OS_WIN
    return "WINDOWS_JOB";
#elif defined(Q_OS_UNIX)
    return "POSIX_PROCESS_GROUP";
#else
    return "UNSUPPORTED";
#endif
}
