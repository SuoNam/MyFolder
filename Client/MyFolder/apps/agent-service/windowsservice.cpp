#include "windowsservice.h"

#ifdef Q_OS_WIN

#include "agentservicehost.h"
#include "../../libs/secure-ipc/localagentpaths.h"
#include "../../libs/secure-ipc/machinecredentialpackage.h"
#include "../../libs/secure-ipc/securecredentialstore.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTimer>

#include <windows.h>
#include <sddl.h>

#include <array>
#include <atomic>
#include <mutex>
#include <vector>

namespace {
SERVICE_STATUS_HANDLE serviceStatusHandle = nullptr;
SERVICE_STATUS serviceStatus{};
DWORD serviceExitCode = ERROR_SUCCESS;
std::vector<QByteArray> processArguments;
std::atomic_bool stopRequested{false};
std::atomic<DWORD> currentServiceState{SERVICE_STOPPED};
std::mutex serviceStatusMutex;

bool isElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const bool elevated = GetTokenInformation(token, TokenElevation, &elevation,
                                               sizeof(elevation), &size)
            && elevation.TokenIsElevated;
    CloseHandle(token);
    return elevated;
}

bool applyMachineCredentialAcl(const QString &path)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:P(A;;FA;;;SY)(A;;FA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr))
        return false;
    const bool ok = SetFileSecurityW(reinterpret_cast<LPCWSTR>(path.utf16()),
            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, descriptor);
    LocalFree(descriptor);
    return ok;
}

void reportStatus(DWORD state, DWORD win32ExitCode = NO_ERROR, DWORD waitHint = 0,
                  DWORD serviceSpecificExitCode = 0)
{
    const std::lock_guard<std::mutex> lock(serviceStatusMutex);
    serviceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    serviceStatus.dwCurrentState = state;
    serviceStatus.dwWin32ExitCode = win32ExitCode;
    serviceStatus.dwServiceSpecificExitCode = serviceSpecificExitCode;
    serviceStatus.dwWaitHint = waitHint;
    serviceStatus.dwControlsAccepted = state == SERVICE_RUNNING
            ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    static DWORD checkpoint = 1;
    serviceStatus.dwCheckPoint = (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING)
            ? checkpoint++ : 0;
    currentServiceState.store(state, std::memory_order_release);
    if (serviceStatusHandle) SetServiceStatus(serviceStatusHandle, &serviceStatus);
}

DWORD WINAPI controlHandler(DWORD control, DWORD, LPVOID, LPVOID)
{
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        const DWORD state = currentServiceState.load(std::memory_order_acquire);
        if (state == SERVICE_STOPPED || state == SERVICE_STOP_PENDING) return NO_ERROR;
        stopRequested.store(true, std::memory_order_release);
        reportStatus(SERVICE_STOP_PENDING, NO_ERROR, 15000);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_INTERROGATE) {
        const std::lock_guard<std::mutex> lock(serviceStatusMutex);
        if (serviceStatusHandle) SetServiceStatus(serviceStatusHandle, &serviceStatus);
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI serviceMain(DWORD, LPWSTR *)
{
    stopRequested.store(false, std::memory_order_release);
    currentServiceState.store(SERVICE_START_PENDING, std::memory_order_release);
    serviceExitCode = ERROR_SUCCESS;
    {
        const std::lock_guard<std::mutex> lock(serviceStatusMutex);
        serviceStatusHandle = RegisterServiceCtrlHandlerExW(
                WindowsAgentService::ServiceName, controlHandler, nullptr);
    }
    if (!serviceStatusHandle) {
        serviceExitCode = GetLastError();
        return;
    }
    reportStatus(SERVICE_START_PENDING, NO_ERROR, 10000);

    std::vector<char *> arguments;
    arguments.reserve(processArguments.size() + 1);
    for (QByteArray &argument : processArguments) arguments.push_back(argument.data());
    arguments.push_back(nullptr);
    int argc = static_cast<int>(processArguments.size());
    QCoreApplication application(argc, arguments.data());
    QCoreApplication::setOrganizationName("MyFolder");
    QCoreApplication::setApplicationName("MyFolderAgentService");
    QCoreApplication::setApplicationVersion("2.0.0");

    // The SCM control handler runs on a different thread. It only flips the
    // atomic stop flag; this timer performs the Qt shutdown on the application
    // thread and therefore cannot race QCoreApplication destruction.
    QTimer stopPoll;
    stopPoll.setInterval(50);
    QObject::connect(&stopPoll, &QTimer::timeout, &application, [&application] {
        if (stopRequested.load(std::memory_order_acquire)) application.quit();
    });
    stopPoll.start();

    DWORD runtimeExitCode = ERROR_SUCCESS;
    {
        AgentServiceHostOptions options;
        // Session 0 must never start a Desktop Agent directly. A later
        // user-session broker will create one in the selected logon session.
        options.enableLocalIpc = false;
        options.superviseDesktopAgent = false;
        options.credentialPath = LocalAgentPaths::machineCredentialFilePath();
        options.credentialScope = SecureCredentialStore::Scope::LocalMachine;
        options.connectionRole = "SYSTEM_SERVICE";
        options.fixedOsExecutor = "SYSTEM_SERVICE";
        AgentServiceHost host(options);
        if (!host.start(QString(), QByteArray())) {
            runtimeExitCode = ERROR_SERVICE_SPECIFIC_ERROR;
        } else {
            if (stopRequested.load(std::memory_order_acquire)) {
                reportStatus(SERVICE_STOP_PENDING, NO_ERROR, 15000);
                QTimer::singleShot(0, &application, &QCoreApplication::quit);
            } else {
                reportStatus(SERVICE_RUNNING);
            }
            runtimeExitCode = static_cast<DWORD>(application.exec());
            if (currentServiceState.load(std::memory_order_acquire) != SERVICE_STOP_PENDING)
                reportStatus(SERVICE_STOP_PENDING, NO_ERROR, 15000);
        }
        // AgentServiceHost is destroyed here, while the QCoreApplication still
        // exists. Only after sockets/timers are closed may SCM see STOPPED.
    }
    serviceExitCode = runtimeExitCode;
    if (runtimeExitCode == ERROR_SUCCESS)
        reportStatus(SERVICE_STOPPED);
    else
        reportStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 0, runtimeExitCode);
}

SC_HANDLE openServiceManager(DWORD access)
{
    return OpenSCManagerW(nullptr, nullptr, access);
}

int configureInstalledService(SC_HANDLE service)
{
    SERVICE_DESCRIPTIONW description{};
    description.lpDescription = const_cast<LPWSTR>(
            L"MyFolder SYSTEM Mode background Agent. Interactive desktop work is delegated to a user-session Desktop Agent.");
    if (!ChangeServiceConfig2W(service, SERVICE_CONFIG_DESCRIPTION, &description))
        return static_cast<int>(GetLastError());

    SERVICE_DELAYED_AUTO_START_INFO delayed{TRUE};
    if (!ChangeServiceConfig2W(service, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed))
        return static_cast<int>(GetLastError());

    std::array<SC_ACTION, 3> actions{{
        {SC_ACTION_RESTART, 5000},
        {SC_ACTION_RESTART, 30000},
        {SC_ACTION_RESTART, 60000}
    }};
    SERVICE_FAILURE_ACTIONSW failure{};
    failure.dwResetPeriod = 24 * 60 * 60;
    failure.cActions = static_cast<DWORD>(actions.size());
    failure.lpsaActions = actions.data();
    if (!ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS, &failure))
        return static_cast<int>(GetLastError());

    SERVICE_FAILURE_ACTIONS_FLAG failureFlag{TRUE};
    if (!ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &failureFlag))
        return static_cast<int>(GetLastError());
    return ERROR_SUCCESS;
}

bool waitForState(SC_HANDLE service, DWORD desired, DWORD timeoutMs)
{
    const ULONGLONG started = GetTickCount64();
    SERVICE_STATUS_PROCESS status{};
    DWORD bytesNeeded = 0;
    while (GetTickCount64() - started < timeoutMs) {
        if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                                  reinterpret_cast<LPBYTE>(&status), sizeof(status), &bytesNeeded))
            return false;
        if (status.dwCurrentState == desired) return true;
        if (status.dwCurrentState == SERVICE_STOPPED && desired != SERVICE_STOPPED) return false;
        Sleep(100);
    }
    SetLastError(ERROR_TIMEOUT);
    return false;
}
}

bool WindowsAgentService::isDispatcherMode(int argc, char *argv[])
{
    for (int index = 1; index < argc; ++index)
        if (QString::fromLocal8Bit(argv[index]).compare("--windows-service",
                                                          Qt::CaseInsensitive) == 0) return true;
    return false;
}

int WindowsAgentService::runDispatcher(int argc, char *argv[])
{
    processArguments.clear();
    for (int index = 0; index < argc; ++index)
        processArguments.push_back(QByteArray(argv[index]));
    SERVICE_TABLE_ENTRYW table[] = {
        {const_cast<LPWSTR>(ServiceName), serviceMain},
        {nullptr, nullptr}
    };
    if (!StartServiceCtrlDispatcherW(table)) return static_cast<int>(GetLastError());
    return static_cast<int>(serviceExitCode);
}

int WindowsAgentService::install(const QString &executablePath)
{
    SC_HANDLE manager = openServiceManager(SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT);
    if (!manager) return static_cast<int>(GetLastError());
    const QString command = serviceCommand(executablePath);
    SC_HANDLE service = CreateServiceW(manager, ServiceName, L"MyFolder Agent Service",
            SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS | SERVICE_START,
            SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
            reinterpret_cast<LPCWSTR>(command.utf16()), nullptr, nullptr, nullptr, nullptr, nullptr);
    if (!service && GetLastError() == ERROR_SERVICE_EXISTS) {
        service = OpenServiceW(manager, ServiceName,
                               SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS | SERVICE_START);
        if (service && !ChangeServiceConfigW(service, SERVICE_NO_CHANGE, SERVICE_AUTO_START,
                SERVICE_NO_CHANGE, reinterpret_cast<LPCWSTR>(command.utf16()), nullptr, nullptr,
                nullptr, nullptr, nullptr, L"MyFolder Agent Service")) {
            const int error = static_cast<int>(GetLastError());
            CloseServiceHandle(service);
            CloseServiceHandle(manager);
            return error;
        }
    }
    if (!service) {
        const int error = static_cast<int>(GetLastError());
        CloseServiceHandle(manager);
        return error;
    }
    const int result = configureInstalledService(service);
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return result;
}

int WindowsAgentService::provisionCredentials(const QString &sourcePath)
{
    if (!isElevated()) return ERROR_ELEVATION_REQUIRED;
    if (!MachineCredentialPackage::isAllowedTemporaryPath(sourcePath))
        return ERROR_INVALID_PARAMETER;

    QString loadError;
    const QJsonObject package = SecureCredentialStore(
            sourcePath, SecureCredentialStore::Scope::CurrentUser).load(&loadError);
    QFile::remove(sourcePath);
    QJsonObject credentials;
    if (!loadError.isEmpty() || !MachineCredentialPackage::validate(
                package, &credentials, &loadError)) return ERROR_INVALID_DATA;

    const QString target = LocalAgentPaths::machineCredentialFilePath();
    const QString directory = QFileInfo(target).absolutePath();
    if (!QDir().mkpath(directory)) return ERROR_PATH_NOT_FOUND;
    if (!applyMachineCredentialAcl(directory)) {
        const int error = static_cast<int>(GetLastError());
        return error == ERROR_SUCCESS ? ERROR_ACCESS_DENIED : error;
    }
    QString saveError;
    if (!SecureCredentialStore(target, SecureCredentialStore::Scope::LocalMachine)
                 .save(credentials, &saveError)) return ERROR_WRITE_FAULT;
    if (!applyMachineCredentialAcl(target)) {
        const int error = static_cast<int>(GetLastError());
        QFile::remove(target);
        return error == ERROR_SUCCESS ? ERROR_ACCESS_DENIED : error;
    }
    // The one UAC-approved helper completes the whole SYSTEM activation: keep
    // the service binary current, then restart it so the new machine-scoped
    // credential is loaded by the LocalSystem process immediately.
    int result = install(QCoreApplication::applicationFilePath());
    if (result != ERROR_SUCCESS) return result;
    const int stopResult = stop();
    if (stopResult != ERROR_SUCCESS && stopResult != ERROR_SERVICE_NOT_ACTIVE)
        return stopResult;
    return start();
}

int WindowsAgentService::clearMachineCredentials()
{
    if (!isElevated()) return ERROR_ELEVATION_REQUIRED;
    QString error;
    return SecureCredentialStore(LocalAgentPaths::machineCredentialFilePath(),
                                 SecureCredentialStore::Scope::LocalMachine).remove(&error)
            ? ERROR_SUCCESS : ERROR_ACCESS_DENIED;
}

QString WindowsAgentService::serviceCommand(const QString &executablePath)
{
    QString nativePath = QDir::toNativeSeparators(executablePath.trimmed());
    nativePath.replace('"', QStringLiteral("\\\""));
    return QStringLiteral("\"") + nativePath + QStringLiteral("\" --windows-service");
}

int WindowsAgentService::start()
{
    SC_HANDLE manager = openServiceManager(SC_MANAGER_CONNECT);
    if (!manager) return static_cast<int>(GetLastError());
    SC_HANDLE service = OpenServiceW(manager, ServiceName, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!service) {
        const int error = static_cast<int>(GetLastError());
        CloseServiceHandle(manager);
        return error;
    }
    int result = ERROR_SUCCESS;
    if (!StartServiceW(service, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
        result = static_cast<int>(GetLastError());
    else if (!waitForState(service, SERVICE_RUNNING, 15000))
        result = static_cast<int>(GetLastError());
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return result;
}

int WindowsAgentService::stop()
{
    SC_HANDLE manager = openServiceManager(SC_MANAGER_CONNECT);
    if (!manager) return static_cast<int>(GetLastError());
    SC_HANDLE service = OpenServiceW(manager, ServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!service) {
        const int error = static_cast<int>(GetLastError());
        CloseServiceHandle(manager);
        return error;
    }
    SERVICE_STATUS status{};
    int result = ERROR_SUCCESS;
    if (!ControlService(service, SERVICE_CONTROL_STOP, &status)
            && GetLastError() != ERROR_SERVICE_NOT_ACTIVE)
        result = static_cast<int>(GetLastError());
    else if (status.dwCurrentState != SERVICE_STOPPED
             && !waitForState(service, SERVICE_STOPPED, 15000))
        result = static_cast<int>(GetLastError());
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return result;
}

int WindowsAgentService::uninstall()
{
    SC_HANDLE manager = openServiceManager(SC_MANAGER_CONNECT);
    if (!manager) return static_cast<int>(GetLastError());
    SC_HANDLE service = OpenServiceW(manager, ServiceName,
            DELETE | SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!service) {
        const int error = static_cast<int>(GetLastError());
        CloseServiceHandle(manager);
        return error == ERROR_SERVICE_DOES_NOT_EXIST ? ERROR_SUCCESS : error;
    }
    SERVICE_STATUS status{};
    if (ControlService(service, SERVICE_CONTROL_STOP, &status))
        waitForState(service, SERVICE_STOPPED, 15000);
    const int result = DeleteService(service) ? ERROR_SUCCESS : static_cast<int>(GetLastError());
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return result;
}

#endif
