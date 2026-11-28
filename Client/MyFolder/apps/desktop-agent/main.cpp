#include "desktopagenthost.h"
#include "../../libs/secure-ipc/localagentpaths.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>

int main(int argc, char *argv[])
{
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName("MyFolder");
    QCoreApplication::setApplicationName("MyFolderDesktopAgent");
    QCoreApplication::setApplicationVersion("2.0.0");

    QCommandLineParser parser;
    parser.setApplicationDescription("MyFolder v2 user-session Desktop Agent PoC");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"server-name", "Local Desktop IPC server name", "name",
                      LocalAgentPaths::desktopServerName()});
    parser.addOption({"secret-file", "Desktop IPC session secret file", "path"});
    parser.process(application);

    QString secretPath = parser.value("secret-file");
    if (secretPath.isEmpty()) secretPath = LocalAgentPaths::desktopSecretFilePath();
    QByteArray secret;
    QFile file(secretPath);
    if (file.open(QIODevice::ReadOnly)) secret = file.readAll().trimmed();
    if (secret.size() < 32) return 2;

    DesktopAgentHost host;
    if (!host.start(parser.value("server-name"), secret)) return 3;
    return application.exec();
}
