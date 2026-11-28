#include "agentservicehost.h"
#include "../../libs/secure-ipc/localagentpaths.h"
#include "../../libs/secure-ipc/machinecredentialpackage.h"
#include "../../libs/secure-ipc/securecredentialstore.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>

#ifdef Q_OS_WIN
#include "windowsservice.h"
#include "windowssessionlifetime.h"
#include <windows.h>
#endif

#ifdef Q_OS_WIN
namespace {
bool processIsElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const bool elevated = GetTokenInformation(token, TokenElevation, &elevation,
            sizeof(elevation), &size) && elevation.TokenIsElevated;
    CloseHandle(token);
    return elevated;
}
}
#endif

int main(int argc, char *argv[])
{
#ifdef Q_OS_WIN
    if (WindowsAgentService::isDispatcherMode(argc, argv))
        return WindowsAgentService::runDispatcher(argc, argv);
#endif
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName("MyFolder");
    QCoreApplication::setApplicationName("MyFolderAgentService");
    QCoreApplication::setApplicationVersion("2.0.0");

    QCommandLineParser parser;
    parser.setApplicationDescription("MyFolder v2 local Agent Service PoC");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"server-name", "Local IPC server name", "name", LocalAgentPaths::serverName()});
    parser.addOption({"secret-file", "Session secret file", "path"});
    parser.addOption({"client-session", "Run only for the launching MyFolder client"});
#ifdef Q_OS_WIN
    parser.addOption({"install-windows-service", "Install or update the LocalSystem service"});
    parser.addOption({"uninstall-windows-service", "Stop and remove the LocalSystem service"});
    parser.addOption({"start-windows-service", "Start the installed LocalSystem service"});
    parser.addOption({"stop-windows-service", "Stop the installed LocalSystem service"});
    parser.addOption({"provision-windows-service-credentials",
                      "Import a one-time CurrentUser DPAPI package into the LocalSystem store",
                      "path"});
    parser.addOption({"clear-windows-service-credentials",
                      "Remove the LocalSystem Agent credential"});
    parser.addOption({"run-admin-session",
                      "Run a session-scoped High Integrity Agent from a one-time credential package",
                      "path"});
    parser.addOption({"parent-pid", "Exit the client or admin session when this process exits", "pid"});
    parser.addOption({"stop-event", "One-session cancellation event created by the requesting UI", "name"});
#endif
    parser.process(application);

#ifdef Q_OS_WIN
    if (parser.isSet("install-windows-service"))
        return WindowsAgentService::install(QCoreApplication::applicationFilePath());
    if (parser.isSet("uninstall-windows-service")) return WindowsAgentService::uninstall();
    if (parser.isSet("start-windows-service")) return WindowsAgentService::start();
    if (parser.isSet("stop-windows-service")) return WindowsAgentService::stop();
    if (parser.isSet("provision-windows-service-credentials"))
        return WindowsAgentService::provisionCredentials(
                parser.value("provision-windows-service-credentials"));
    if (parser.isSet("clear-windows-service-credentials"))
        return WindowsAgentService::clearMachineCredentials();
    if (parser.isSet("run-admin-session")) {
        if (!processIsElevated()) return ERROR_ELEVATION_REQUIRED;
        const QString packagePath = parser.value("run-admin-session");
        if (!MachineCredentialPackage::isAllowedTemporaryPath(packagePath))
            return ERROR_INVALID_PARAMETER;
        QString packageError;
        const QJsonObject package = SecureCredentialStore(
                packagePath, SecureCredentialStore::Scope::CurrentUser).load(&packageError);
        QFile::remove(packagePath);
        QJsonObject credentials;
        if (!packageError.isEmpty()
                || !MachineCredentialPackage::validate(package, &credentials, &packageError))
            return ERROR_INVALID_DATA;

        bool pidOk = false;
        const DWORD parentPid = parser.value("parent-pid").toULong(&pidOk);
        if (!pidOk || parentPid == 0) return ERROR_INVALID_PARAMETER;
        WindowsSessionLifetime lifetime;
        if (!lifetime.initialize(parentPid, parser.value("stop-event")))
            return static_cast<int>(lifetime.lastError());

        AgentServiceHostOptions options;
        options.enableLocalIpc = false;
        options.superviseDesktopAgent = false;
        options.connectionRole = "ADMIN_SESSION";
        options.fixedOsExecutor = "ADMIN_SESSION";
        AgentServiceHost host(options);
        if (!host.configureTransient(credentials.value("baseUrl").toString(),
                credentials.value("deviceId").toString(),
                credentials.value("deviceToken").toString())) {
            return ERROR_INVALID_DATA;
        }
        if (!host.start(QString(), QByteArray())) {
            return ERROR_SERVICE_SPECIFIC_ERROR;
        }
        // Cancel before Host destruction can wait for a running tool. The
        // native lifetime watcher also works while the Qt event loop is stuck.
        QObject::connect(&application, &QCoreApplication::aboutToQuit, &application,
                         [&lifetime] { lifetime.terminate(); });
        return application.exec();
    }
#endif

    QString secretPath = parser.value("secret-file");
    if (secretPath.isEmpty()) secretPath = LocalAgentPaths::secretFilePath();
    QString secretError;
    QByteArray secret;
    if (secretPath == LocalAgentPaths::secretFilePath()) {
        secret = LocalAgentPaths::loadOrCreateSecret(&secretError);
    } else {
        QFile file(secretPath);
        if (file.open(QIODevice::ReadOnly)) secret = file.readAll().trimmed();
    }
    if (secret.size() < 32) return 2;

    const QString serverName = parser.value("server-name");
    AgentServiceHostOptions options;
    options.clientSession = parser.isSet("client-session");
#ifdef Q_OS_WIN
    // Initialize before starting any helper. A vanished UI or crashed service
    // then cannot leave session-scoped Desktop Agent / AI workers running.
    WindowsSessionLifetime clientLifetime;
    if (options.clientSession) {
        bool pidOk = false;
        const auto parentPid = parser.value("parent-pid").toUInt(&pidOk);
        if (!pidOk || !clientLifetime.initializeForParent(parentPid))
            return pidOk ? static_cast<int>(clientLifetime.lastError()) : ERROR_INVALID_PARAMETER;
    }
#endif
    if (serverName != LocalAgentPaths::serverName()) {
        options.desktopServerName = serverName + ".Desktop";
        options.desktopSecret = secret;
        options.desktopSecretFilePath = secretPath;
    }
    AgentServiceHost server(options);
    if (!server.start(serverName, secret)) return 3;
    return application.exec();
}
