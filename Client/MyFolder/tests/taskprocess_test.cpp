#include <QtTest>
#include "../libs/execution/taskprocess.h"
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <signal.h>
#include <errno.h>
#endif
static bool alive(qint64 pid) {
#ifdef Q_OS_WIN
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!process) return false;
    const bool running = WaitForSingleObject(process, 0) == WAIT_TIMEOUT; CloseHandle(process); return running;
#else
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
#endif
}
class TaskProcessTest : public QObject {
    Q_OBJECT
private slots:
    void killsDescendantsOnCancellation() {
        TaskProcess process(true); process.start(PROCESS_FIXTURE, {});
        QVERIFY(process.waitForStarted(5000)); QVERIFY2(process.containmentError().isEmpty(), qPrintable(process.containmentError()));
        QVERIFY(process.waitForReadyRead(5000)); const auto child = process.readLine().trimmed().toLongLong();
        QVERIFY(child > 1); QVERIFY(alive(child));
        process.killTree(); QVERIFY(process.waitForFinished(5000)); process.releaseTree();
        QTRY_VERIFY_WITH_TIMEOUT(!alive(child), 5000);
    }
    void reapsDescendantsAfterParentExits() {
        TaskProcess process(true); process.start(PROCESS_FIXTURE, {"--exit"});
        QVERIFY(process.waitForStarted(5000)); QVERIFY(process.waitForReadyRead(5000));
        const auto child = process.readLine().trimmed().toLongLong(); QVERIFY(child > 1);
        QVERIFY(process.waitForFinished(5000)); process.releaseTree(); QTRY_VERIFY_WITH_TIMEOUT(!alive(child), 5000);
    }
};
QTEST_GUILESS_MAIN(TaskProcessTest)
#include "taskprocess_test.moc"
