#include <QtTest>
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#include <windows.h>

#include "../apps/agent-service/windowssessionlifetime.h"

namespace {
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value) CloseHandle(value); }
};

struct StopEvent {
    QString name = "Local\\MyFolder.Test.Stop." + QUuid::createUuid().toString(QUuid::WithoutBraces);
    HANDLE value = CreateEventW(nullptr, TRUE, FALSE, reinterpret_cast<LPCWSTR>(name.utf16()));
    ~StopEvent() { if (value) { SetEvent(value); CloseHandle(value); } }
};

void configureChild(QProcess &process, const QStringList &args)
{
    process.setProgram(QCoreApplication::applicationFilePath());
    process.setArguments(args);
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
}

int fixture(QCoreApplication &application, const QStringList &args)
{
    // All fixtures self-expire as a second safeguard for failing tests.
    if (args.at(1) == "--fixture-hold") {
        QTimer::singleShot(60000, &application, &QCoreApplication::quit);
        return application.exec();
    }
    if (args.at(1) == "--fixture-child") {
        QProcess leaf;
        configureChild(leaf, {"--fixture-hold"});
        qint64 leafPid = 0;
        if (!leaf.startDetached(&leafPid)) return 81;
        QSaveFile pids(args.at(2) + "/pids.json");
        if (!pids.open(QIODevice::WriteOnly)) return 82;
        pids.write(QJsonDocument(QJsonObject{
            {"child", QCoreApplication::applicationPid()}, {"leaf", leafPid}
        }).toJson());
        if (!pids.commit()) return 83;
        QTimer::singleShot(60000, &application, &QCoreApplication::quit);
        return application.exec();
    }
    if (args.at(1) != "--fixture-root" || args.size() != 6) return 84;
    WindowsSessionLifetime lifetime;
    if (!(args.at(3) == "-" ? lifetime.initializeForParent(args.at(2).toUInt())
                            : lifetime.initialize(args.at(2).toUInt(), args.at(3)))) return 85;
    QProcess child;
    configureChild(child, {"--fixture-child", args.at(4)});
    if (!child.startDetached()) return 86;
    QObject::connect(&application, &QCoreApplication::aboutToQuit, &application,
                     [&lifetime] { lifetime.terminate(); });
    if (args.at(5) == "blocked") {
        Sleep(60000); // The native watcher must not depend on the Qt event loop.
        return 87;
    }
    QTimer quitWatch;
    QObject::connect(&quitWatch, &QTimer::timeout, &application, [&application, args] {
        if (QFile::exists(args.at(4) + "/quit")) application.quit();
    });
    quitWatch.start(20);
    QTimer::singleShot(60000, &application, &QCoreApplication::quit);
    return application.exec();
}
}

class WindowsSessionLifetimeTest : public QObject
{
    Q_OBJECT
private slots:
    void rejectsInvalidLifecycleBeforeAssigningJob();
    void terminatesRealDescendants_data();
    void terminatesRealDescendants();
};

void WindowsSessionLifetimeTest::rejectsInvalidLifecycleBeforeAssigningJob()
{
    WindowsSessionLifetime invalid;
    QVERIFY(!invalid.initialize(0, "missing"));
    QCOMPARE(invalid.lastError(), quint32(ERROR_INVALID_PARAMETER));
    QProcess parent;
    configureChild(parent, {"--fixture-hold"});
    parent.start();
    QVERIFY(parent.waitForStarted());
    WindowsSessionLifetime missingEvent;
    QVERIFY(!missingEvent.initialize(quint32(parent.processId()), "Local\\MyFolder.NoSuchEvent." +
                                    QUuid::createUuid().toString(QUuid::WithoutBraces)));
    StopEvent stop;
    QVERIFY(stop.value);
    SetEvent(stop.value);
    WindowsSessionLifetime cancelled;
    QVERIFY(!cancelled.initialize(quint32(parent.processId()), stop.name));
    QCOMPARE(cancelled.lastError(), quint32(ERROR_CANCELLED));
    parent.kill();
    QVERIFY(parent.waitForFinished());
}

void WindowsSessionLifetimeTest::terminatesRealDescendants_data()
{
    QTest::addColumn<QString>("cause");
    QTest::addColumn<QString>("mode");
    QTest::newRow("downgrade-with-blocked-event-loop") << "stop" << "blocked";
    QTest::newRow("executor-crash") << "crash" << "normal";
    QTest::newRow("client-exit-with-blocked-event-loop") << "parent" << "blocked";
    QTest::newRow("regular-client-exit-without-stop-event") << "regular-parent" << "blocked";
    QTest::newRow("remote-revoke-graceful-quit") << "quit" << "normal";
}

void WindowsSessionLifetimeTest::terminatesRealDescendants()
{
    QFETCH(QString, cause);
    QFETCH(QString, mode);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    StopEvent stop;
    QVERIFY(stop.value);
    QProcess parent;
    configureChild(parent, {"--fixture-hold"});
    parent.start();
    QVERIFY(parent.waitForStarted());
    QProcess root;
    configureChild(root, {"--fixture-root", QString::number(parent.processId()),
                         cause == "regular-parent" ? QStringLiteral("-") : stop.name, directory.path(), mode});
    root.start();
    QVERIFY(root.waitForStarted());
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(directory.filePath("pids.json")), 10000);
    QFile pids(directory.filePath("pids.json"));
    QVERIFY(pids.open(QIODevice::ReadOnly));
    const QJsonObject values = QJsonDocument::fromJson(pids.readAll()).object();
    Handle child{OpenProcess(SYNCHRONIZE, FALSE, DWORD(values.value("child").toInteger()))};
    Handle leaf{OpenProcess(SYNCHRONIZE, FALSE, DWORD(values.value("leaf").toInteger()))};
    QVERIFY(child.value);
    QVERIFY(leaf.value);
    QCOMPARE(WaitForSingleObject(child.value, 0), DWORD(WAIT_TIMEOUT));
    QCOMPARE(WaitForSingleObject(leaf.value, 0), DWORD(WAIT_TIMEOUT));
    if (cause == "stop") {
        QVERIFY(SetEvent(stop.value));
    } else if (cause == "crash") {
        root.kill();
    } else if (cause == "parent" || cause == "regular-parent") {
        parent.kill();
        QVERIFY(parent.waitForFinished());
    } else {
        QFile quit(directory.filePath("quit"));
        QVERIFY(quit.open(QIODevice::WriteOnly));
        quit.close();
    }
    QTRY_COMPARE_WITH_TIMEOUT(root.state(), QProcess::NotRunning, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(WaitForSingleObject(child.value, 0), DWORD(WAIT_OBJECT_0), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(WaitForSingleObject(leaf.value, 0), DWORD(WAIT_OBJECT_0), 5000);
    if (parent.state() != QProcess::NotRunning) {
        parent.kill();
        QVERIFY(parent.waitForFinished());
    }
}

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    const auto args = application.arguments();
    if (args.size() > 1 && args.at(1).startsWith("--fixture-")) return fixture(application, args);
    WindowsSessionLifetimeTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "windowssessionlifetime_test.moc"
