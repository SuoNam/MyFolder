#include <QtTest>

#include "../apps/agent-service/windowsservice.h"

class WindowsServiceTest : public QObject
{
    Q_OBJECT

private slots:
    void detectsDispatcherArgumentCaseInsensitively();
    void quotesInstalledExecutablePath();
};

void WindowsServiceTest::detectsDispatcherArgumentCaseInsensitively()
{
    QByteArray executable("MyFolderAgentService.exe");
    QByteArray unrelated("--start-windows-service");
    QByteArray dispatcher("--WINDOWS-SERVICE");
    char *withoutDispatcher[] = {executable.data(), unrelated.data()};
    char *withDispatcher[] = {executable.data(), dispatcher.data()};

    QVERIFY(!WindowsAgentService::isDispatcherMode(2, withoutDispatcher));
    QVERIFY(WindowsAgentService::isDispatcherMode(2, withDispatcher));
}

void WindowsServiceTest::quotesInstalledExecutablePath()
{
    QCOMPARE(WindowsAgentService::serviceCommand(
                     QStringLiteral("C:/Program Files/MyFolder/MyFolderAgentService.exe")),
             QStringLiteral("\"C:\\Program Files\\MyFolder\\MyFolderAgentService.exe\" --windows-service"));
}

QTEST_GUILESS_MAIN(WindowsServiceTest)
#include "windowsservice_test.moc"
