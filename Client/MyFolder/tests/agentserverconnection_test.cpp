#include <QtTest>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QWebSocketServer>
#include <memory>

#include "../apps/agent-service/agentserverconnection.h"

namespace {
QByteArray readBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
QString endpoint(const QWebSocketServer &server)
{
    return QString("http://127.0.0.1:%1").arg(server.serverPort());
}
}

class AgentServerConnectionTest : public QObject
{
    Q_OBJECT
private slots:
    void transientCredentialsNeverLoadOrChangeDisk_data();
    void transientCredentialsNeverLoadOrChangeDisk();
    void failedPersistenceDoesNotConnect();
    void switchingIdentityDropsOldQueuedMessages();
    void persistentCredentialsStillRestore();
};

void AgentServerConnectionTest::transientCredentialsNeverLoadOrChangeDisk_data()
{
    QTest::addColumn<QString>("diskState");
    QTest::newRow("missing") << "missing";
    QTest::newRow("different-account") << "valid";
    QTest::newRow("corrupt-store") << "corrupt";
}

void AgentServerConnectionTest::transientCredentialsNeverLoadOrChangeDisk()
{
    QFETCH(QString, diskState);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath("credentials.bin");
    if (diskState == "valid") {
        QVERIFY(SecureCredentialStore(path).save({{"baseUrl", "http://127.0.0.1:1"},
                                                  {"deviceId", "old-device"},
                                                  {"deviceToken", "old-test-token"}}));
    } else if (diskState == "corrupt") {
        QSaveFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("not-a-valid-credential-store");
        QVERIFY(file.commit());
    }
    const QByteArray diskBefore = readBytes(path);
    QWebSocketServer server("test", QWebSocketServer::NonSecureMode);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    QSignalSpy accepts(&server, &QWebSocketServer::newConnection);
    AgentServerConnection connection(path, SecureCredentialStore::Scope::CurrentUser, "ADMIN_SESSION");
    QSignalSpy identities(&connection, &AgentServerConnection::credentialsAvailable);
    QVERIFY(connection.configureTransient(endpoint(server), "session-device", "session-test-token"));
    // Invalid replacement must not erase the already supplied session identity.
    QVERIFY(!connection.configureTransient("file:///not-an-endpoint", "wrong", "wrong"));
    connection.start();
    QTRY_COMPARE_WITH_TIMEOUT(accepts.count(), 1, 5000);
    std::unique_ptr<QWebSocket> peer(server.nextPendingConnection());
    QVERIFY(peer);
    QTRY_VERIFY_WITH_TIMEOUT(connection.connected(), 5000);
    QCOMPARE(peer->request().rawHeader("X-Device-Token"), QByteArray("session-test-token"));
    const QUrlQuery query(peer->requestUrl());
    QCOMPARE(query.queryItemValue("deviceId"), QString("session-device"));
    QCOMPARE(query.queryItemValue("role"), QString("ADMIN_SESSION"));
    for (const auto &identity : identities) {
        QCOMPARE(identity.at(0).toString(), QString("session-device"));
        QCOMPARE(identity.at(1).toString(), QString("session-test-token"));
    }
    QVERIFY(connection.clearCredentials());
    QCOMPARE(readBytes(path), diskBefore);
    QCOMPARE(QFile::exists(path), diskState != "missing");
}

void AgentServerConnectionTest::failedPersistenceDoesNotConnect()
{
    QTemporaryDir directory;
    QWebSocketServer server("test", QWebSocketServer::NonSecureMode);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    QSignalSpy accepts(&server, &QWebSocketServer::newConnection);
    // A directory cannot be atomically replaced with a credentials file.
    AgentServerConnection connection(directory.path());
    QSignalSpy identities(&connection, &AgentServerConnection::credentialsAvailable);
    connection.start();
    QVERIFY(!connection.configure(endpoint(server), "device", "test-token"));
    QTest::qWait(100);
    QCOMPARE(accepts.count(), 0);
    QCOMPARE(identities.count(), 0);
    QVERIFY(!connection.connected());
}

void AgentServerConnectionTest::switchingIdentityDropsOldQueuedMessages()
{
    QTemporaryDir directory;
    QWebSocketServer server("test", QWebSocketServer::NonSecureMode);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    QStringList actions;
    connect(&server, &QWebSocketServer::newConnection, &server, [&] {
        auto peer = server.nextPendingConnection();
        peer->setParent(&server);
        connect(peer, &QWebSocket::textMessageReceived, &server, [&](const QString &frame) {
            actions << QJsonDocument::fromJson(frame.toUtf8()).object().value("action").toString();
        });
    });
    AgentServerConnection connection(directory.filePath("unused.bin"));
    QVERIFY(connection.configureTransient(endpoint(server), "old-device", "old-test-token"));
    QVERIFY(connection.send("test.old-account-message"));
    QVERIFY(connection.configureTransient(endpoint(server), "new-device", "new-test-token"));
    QVERIFY(connection.send("test.new-account-message"));
    connection.start();
    QTRY_COMPARE_WITH_TIMEOUT(actions.size(), 1, 5000);
    QCOMPARE(actions.first(), QString("test.new-account-message"));
    QVERIFY(connection.clearCredentials());
}

void AgentServerConnectionTest::persistentCredentialsStillRestore()
{
    QTemporaryDir directory;
    QWebSocketServer server("test", QWebSocketServer::NonSecureMode);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    const QString path = directory.filePath("persistent.bin");
    {
        AgentServerConnection writer(path);
        QVERIFY(writer.configure(endpoint(server), "saved-device", "saved-test-token"));
    }
    QSignalSpy accepts(&server, &QWebSocketServer::newConnection);
    AgentServerConnection restored(path);
    restored.start();
    QTRY_COMPARE_WITH_TIMEOUT(accepts.count(), 1, 5000);
    std::unique_ptr<QWebSocket> peer(server.nextPendingConnection());
    QCOMPARE(peer->request().rawHeader("X-Device-Token"), QByteArray("saved-test-token"));
    QVERIFY(restored.clearCredentials());
    QVERIFY(!QFile::exists(path));
}

QTEST_GUILESS_MAIN(AgentServerConnectionTest)
#include "agentserverconnection_test.moc"
