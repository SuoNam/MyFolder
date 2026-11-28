#ifndef WINDOWSSERVICE_H
#define WINDOWSSERVICE_H

#include <QString>

namespace WindowsAgentService {

constexpr const wchar_t *ServiceName = L"MyFolderAgentService";

bool isDispatcherMode(int argc, char *argv[]);
QString serviceCommand(const QString &executablePath);
int runDispatcher(int argc, char *argv[]);
int provisionCredentials(const QString &sourcePath);
int clearMachineCredentials();
int install(const QString &executablePath);
int uninstall();
int start();
int stop();

}

#endif
