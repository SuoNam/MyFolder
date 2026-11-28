#include <QtTest>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocalSocket>
#include <QElapsedTimer>
#include <QFile>
#include <QDir>
#include <QUuid>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopedPointer>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QTcpServer>
#include <QTcpSocket>

#include "../libs/secure-ipc/agentipcserver.h"

class AgentIpcServerTest : public QObject
{
    Q_OBJECT

private slots:
    void rejectsWrongSecretAndAcceptsAuthenticatedHealthRequest();
    void communicatesAcrossRealProcessBoundary();
    void clientSessionShutsDownThroughAuthenticatedIpc();
    void acceptsSignedTaskAcrossRealProcessBoundary();
    void executesSignedTaskOverServerSocketWithoutUiProcess();
    void acceptsCoalescedFramesAndRejectsSingleOversizedFrame();
};

static QJsonObject exchange(QLocalSocket &socket, const QJsonObject &request)
{
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + "\n");
    socket.flush();
    const QString expectedRequestId = request.value("requestId").toString();
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (!socket.canReadLine()) socket.waitForReadyRead(10);
        while (socket.canReadLine()) {
            const QJsonObject frame = QJsonDocument::fromJson(socket.readLine()).object();
            if (frame.value("requestId").toString() == expectedRequestId) return frame;
        }
    }
    return {};
}
static QString serviceExecutable() {
    const auto overridePath = qEnvironmentVariable("MYFOLDER_TEST_SERVICE_PATH");
    if (!overridePath.isEmpty()) return overridePath;
    auto path = QCoreApplication::applicationDirPath() + "/MyFolderAgentService";
#ifdef Q_OS_WIN
    path += ".exe";
#endif
    return path;
}
static QProcessEnvironment serviceEnvironment() {
    auto environment = QProcessEnvironment::systemEnvironment();
    if (!qEnvironmentVariableIsEmpty("MYFOLDER_TEST_SERVICE_PATH")) {
        // Verify packaged dependencies without borrowing the development Qt or Python.
#ifdef Q_OS_WIN
        environment.insert("PATH", QFileInfo(serviceExecutable()).absolutePath() + ";" + qEnvironmentVariable("SystemRoot") + "/System32");
#else
        environment.insert("PATH", QFileInfo(serviceExecutable()).absolutePath() + ":/usr/bin:/bin");
#endif
        for (const auto &key : {"QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH", "QML_IMPORT_PATH", "QML2_IMPORT_PATH", "PYTHONPATH", "PYTHONHOME"}) environment.remove(key);
    }
    return environment;
}
void AgentIpcServerTest::clientSessionShutsDownThroughAuthenticatedIpc()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto secretPath = temporary.filePath("ipc.secret");
    QFile secret(secretPath); QVERIFY(secret.open(QIODevice::WriteOnly));
    const QString token = "abcdef0123456789abcdef0123456789";
    QVERIFY(secret.write(token.toUtf8()) == token.size()); secret.close();
    const auto name = "MyFolder.Test.ClientSession." + QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto environment = serviceEnvironment();
    environment.insert("APPDATA", temporary.path());
    environment.insert("LOCALAPPDATA", temporary.path());
    environment.insert("XDG_DATA_HOME", temporary.path());
    QStringList args{"--server-name", name, "--secret-file", secretPath, "--client-session"};
#ifdef Q_OS_WIN
    args.append({"--parent-pid", QString::number(QCoreApplication::applicationPid())});
#endif
    QProcess process;
    process.setProcessEnvironment(environment);
    process.start(serviceExecutable(), args);
    QVERIFY(process.waitForStarted(3000));
    QLocalSocket socket;
    QElapsedTimer timer; timer.start();
    while (socket.state() != QLocalSocket::ConnectedState && timer.elapsed() < 3000) {
        socket.abort(); socket.connectToServer(name); socket.waitForConnected(100);
    }
    QVERIFY2(socket.state() == QLocalSocket::ConnectedState, qPrintable(process.readAllStandardError()));
    QVERIFY(exchange(socket, {{"requestId", "open"}, {"action", "session.open"}, {"sessionSecret", token}}).value("ok").toBool());
    const auto stopped = exchange(socket, {{"requestId", "quit"}, {"action", "agent.session.shutdown"}});
    QVERIFY(stopped.value("ok").toBool());
    QTRY_COMPARE_WITH_TIMEOUT(process.state(), QProcess::NotRunning, 5000);
}

static QJsonObject signedEchoEnvelope()
{
    return QJsonObject{
        {"protocolVersion", 2},
        {"taskId", "5d6bd9e9-bc60-486d-b700-f35d74e03d38"},
        {"idempotencyKey", "echo-1"},
        {"traceId", "0123456789abcdef0123456789abcdef"},
        {"accountId", "alice"},
        {"deviceId", "device-1"},
        {"capability", "task.echo"},
        {"capabilityVersion", "1.0"},
        {"riskLevel", "LOW"},
        {"approvalPolicy", "AUTO"},
        {"createdBy", QJsonObject{{"type", "USER"}, {"id", "alice"}}},
        {"createdAt", "2026-08-26T00:00:00Z"},
        {"deadline", "2030-01-01T00:00:00Z"},
        {"payload", QJsonObject{{"message", "hello"}}},
        {"nonce", "0123456789abcdef0123456789abcdef"},
        {"signatureKeyId", "device-token:device-1:v1"},
        {"signature", "ZNEIdnZuVsk2KMJ2MnoR_sD1Mnhmj1YgL2REf2bDDMI"}
    };
}

void AgentIpcServerTest::rejectsWrongSecretAndAcceptsAuthenticatedHealthRequest()
{
    const QString name = "MyFolder.AgentService.Test."
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QByteArray secret = "0123456789abcdef0123456789abcdef";
    AgentIpcServer server;
    QVERIFY2(server.start(name, secret), qPrintable(server.lastError()));

    QLocalSocket rejected;
    rejected.connectToServer(name);
    QTRY_VERIFY_WITH_TIMEOUT(rejected.state() == QLocalSocket::ConnectedState, 2000);
    const QJsonObject denied = exchange(rejected, QJsonObject{
        {"requestId", "bad-1"}, {"action", "session.open"}, {"sessionSecret", "wrong"}});
    QCOMPARE(denied.value("ok").toBool(), false);
    QCOMPARE(denied.value("code").toString(), QString("IPC_UNAUTHORIZED"));

    QLocalSocket accepted;
    accepted.connectToServer(name);
    QTRY_VERIFY_WITH_TIMEOUT(accepted.state() == QLocalSocket::ConnectedState, 2000);
    const QJsonObject opened = exchange(accepted, QJsonObject{
        {"requestId", "open-1"}, {"action", "session.open"},
        {"sessionSecret", QString::fromUtf8(secret)}});
    QCOMPARE(opened.value("ok").toBool(), true);
    QCOMPARE(opened.value("data").toObject().value("osExecutor").toString(), QString("USER"));
    QCOMPARE(opened.value("data").toObject().value("peerPid").toInteger(),
             static_cast<qint64>(QCoreApplication::applicationPid()));

    const QJsonObject health = exchange(accepted, QJsonObject{
        {"requestId", "health-1"}, {"action", "agent.health"}});
    QCOMPARE(health.value("ok").toBool(), true);
    QCOMPARE(health.value("data").toObject().value("protocolVersion").toInt(), 2);
    QCOMPARE(health.value("data").toObject().value("osExecutor").toString(), QString("USER"));

    server.stop();
}

void AgentIpcServerTest::acceptsCoalescedFramesAndRejectsSingleOversizedFrame()
{
    AgentIpcServer server; const auto name = "MyFolder.IPC.Frames." + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QByteArray secret(32, 's'); QVERIFY(server.start(name, secret));
    QLocalSocket socket; socket.connectToServer(name); QTRY_COMPARE(socket.state(), QLocalSocket::ConnectedState);
    QVERIFY(exchange(socket, {{"requestId", "open"}, {"action", "session.open"}, {"sessionSecret", QString::fromUtf8(secret)}}).value("ok").toBool());
    QSignalSpy requests(&server, &AgentIpcServer::requestReceived), violations(&server, &AgentIpcServer::protocolViolation);
    QByteArray aggregate;
    for (const auto &id : {"one", "two"}) aggregate += QJsonDocument(QJsonObject{{"requestId", id}, {"action", "test.frame"},
        {"payload", QJsonObject{{"text", QString(600000, 'x')}}}}).toJson(QJsonDocument::Compact) + '\n';
    QVERIFY(aggregate.size() > 1024 * 1024); socket.write(aggregate); socket.flush();
    QTRY_COMPARE_WITH_TIMEOUT(requests.count(), 2, 5000); QCOMPARE(violations.count(), 0);
    socket.write(QByteArray(1024 * 1024 + 1, 'x') + '\n'); socket.flush();
    QTRY_VERIFY_WITH_TIMEOUT(violations.count() > 0, 5000);
    QCOMPARE(violations.last()[0].toString(), QString("IPC_FRAME_TOO_LARGE"));
}

void AgentIpcServerTest::communicatesAcrossRealProcessBoundary()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QByteArray secret = "abcdef0123456789abcdef0123456789";
    const QString secretPath = temporary.filePath("ipc.secret");
    QFile secretFile(secretPath);
    QVERIFY(secretFile.open(QIODevice::WriteOnly));
    QCOMPARE(secretFile.write(secret), secret.size());
    secretFile.close();

    const QString name = "MyFolder.AgentService.ProcessTest."
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString executable = serviceExecutable();
    QProcess process;
    QProcessEnvironment environment = serviceEnvironment();
    const QString isolatedData = temporary.filePath("application-data");
    QDir().mkpath(isolatedData);
    environment.insert("APPDATA", isolatedData);
    environment.insert("LOCALAPPDATA", isolatedData);
    environment.insert("XDG_DATA_HOME", isolatedData);
    process.setProcessEnvironment(environment);
    process.setProgram(executable);
    process.setArguments({"--server-name", name, "--secret-file", secretPath});
    process.start();
    QVERIFY2(process.waitForStarted(3000), qPrintable(process.errorString()));

    QLocalSocket socket;
    QElapsedTimer timer;
    timer.start();
    while (socket.state() != QLocalSocket::ConnectedState && timer.elapsed() < 3000) {
        socket.abort();
        socket.connectToServer(name);
        socket.waitForConnected(100);
    }
    QVERIFY2(socket.state() == QLocalSocket::ConnectedState, qPrintable(socket.errorString()));

    const QJsonObject opened = exchange(socket, QJsonObject{
        {"requestId", "process-open"}, {"action", "session.open"},
        {"sessionSecret", QString::fromUtf8(secret)}});
    QVERIFY(opened.value("ok").toBool());
    QCOMPARE(opened.value("data").toObject().value("peerPid").toInteger(),
             static_cast<qint64>(QCoreApplication::applicationPid()));
    const QJsonObject health = exchange(socket, QJsonObject{
        {"requestId", "process-health"}, {"action", "agent.health"}});
    QVERIFY(health.value("ok").toBool());
    QVERIFY(health.value("data").toObject().value("pid").toInteger() > 0);
    QCOMPARE(exchange(socket, {{"requestId", "refuse-quit"}, {"action", "agent.session.shutdown"}})
                 .value("code").toString(), QString("IPC_INVALID_REQUEST"));

#ifdef Q_OS_WIN
    const QJsonObject configured = exchange(socket, QJsonObject{
        {"requestId", "machine-configure"}, {"action", "agent.configure"},
        {"payload", QJsonObject{{"baseUrl", "https://127.0.0.1:1"},
                                {"deviceId", "device-machine-1"},
                                {"deviceToken", "0123456789abcdef0123456789abcdef"}}}});
    QVERIFY2(configured.value("ok").toBool(), qPrintable(configured.value("message").toString()));
    const QJsonObject prepared = exchange(socket, QJsonObject{
        {"requestId", "machine-prepare"}, {"action", "agent.windows_service.prepare"}});
    QVERIFY2(prepared.value("ok").toBool(), qPrintable(prepared.value("message").toString()));
    const QString packagePath = prepared.value("data").toObject().value("path").toString();
    QVERIFY(!packagePath.isEmpty());
    QFile packageFile(packagePath);
    QVERIFY(packageFile.open(QIODevice::ReadOnly));
    QVERIFY(packageFile.readAll().startsWith("MFCRED2U"));
    packageFile.close();
    QVERIFY(QFile::remove(packagePath));
#endif

    QJsonObject desktopStatus;
    QElapsedTimer desktopTimer;
    desktopTimer.start();
    int statusAttempt = 0;
    while (desktopTimer.elapsed() < 4000
            && desktopStatus.value("state").toString() != "ONLINE") {
        const QJsonObject response = exchange(socket, QJsonObject{
            {"requestId", QString("desktop-status-%1").arg(++statusAttempt)},
            {"action", "agent.desktop.status"}});
        QVERIFY(response.value("ok").toBool());
        desktopStatus = response.value("data").toObject();
        QTest::qWait(50);
    }
    QCOMPARE(desktopStatus.value("state").toString(), QString("ONLINE"));
    QVERIFY(desktopStatus.value("pid").toInteger() > 0);
    QVERIFY(!desktopStatus.value("sessionId").toString().isEmpty());

    const auto invalidInventory = exchange(socket, QJsonObject{
        {"requestId", "inventory-invalid"}, {"action", "agent.inventory.refresh"},
        {"payload", QJsonObject{{"command", "must-not-run"}}}});
    QCOMPARE(invalidInventory.value("code").toString(), QString("IPC_INVALID_REQUEST"));
    const auto inventoryStarted = exchange(socket, QJsonObject{
        {"requestId", "inventory-start"}, {"action", "agent.inventory.refresh"}});
    QVERIFY(inventoryStarted.value("ok").toBool());
    // A real background collection must not prevent health requests from completing.
    const auto responsive = exchange(socket, QJsonObject{
        {"requestId", "inventory-health"}, {"action", "agent.health"}});
    QVERIFY(responsive.value("ok").toBool());
    QJsonObject inventory;
    QElapsedTimer inventoryTimer;
    inventoryTimer.start();
    int inventoryAttempt = 0;
    do {
        const auto response = exchange(socket, QJsonObject{
            {"requestId", QString("inventory-poll-%1").arg(++inventoryAttempt)},
            {"action", "agent.inventory.status"}});
        QVERIFY(response.value("ok").toBool());
        inventory = response.value("data").toObject();
        if (!inventory.value("busy").toBool()) break;
        QTest::qWait(20);
    } while (inventoryTimer.elapsed() < 15000);
    QVERIFY(!inventory.value("busy").toBool());
    const auto snapshot = inventory.value("snapshot").toObject();
    QCOMPARE(snapshot.value("schemaVersion").toString(), QString("1.0"));
    QVERIFY(!snapshot.value("system").toObject().value("osName").toString().isEmpty());
    QVERIFY(snapshot.value("software").isArray());
    QJsonObject discovery;
    QElapsedTimer discoveryTimer; discoveryTimer.start();
    int discoveryAttempt = 0;
    do {
        const auto response = exchange(socket, {{"requestId", QString("discovery-state-%1").arg(++discoveryAttempt)},
            {"action", "agent.discovery.status"}});
        QVERIFY(response.value("ok").toBool()); discovery = response.value("data").toObject();
        if (!discovery.value("busy").toBool()) break;
        QTest::qWait(20);
    } while (discoveryTimer.elapsed() < 10000);
    QVERIFY(!discovery.value("busy").toBool());
    auto invalidDiscovery = exchange(socket, {{"requestId", "discovery-invalid"}, {"action", "agent.discovery.refresh"},
        {"payload", QJsonObject{{"roots", QJsonArray{"relative"}}}}});
    QVERIFY(!invalidDiscovery.value("ok").toBool());
    const auto startDiscovery = exchange(socket, {{"requestId", "discovery-start"}, {"action", "agent.discovery.refresh"}});
    QVERIFY(startDiscovery.value("ok").toBool());
    discoveryTimer.restart();
    do {
        const auto response = exchange(socket, {{"requestId", QString("discovery-result-%1").arg(++discoveryAttempt)},
            {"action", "agent.discovery.status"}});
        discovery = response.value("data").toObject();
        if (!discovery.value("busy").toBool()) break;
        QTest::qWait(20);
    } while (discoveryTimer.elapsed() < 15000);
    QVERIFY(discovery.value("revision").toInteger() > 0);
    const auto softwarePage = exchange(socket, {{"requestId", "discovery-page"}, {"action", "agent.discovery.page"},
        {"payload", QJsonObject{{"offset", 0}, {"limit", 2}}}});
    QVERIFY(softwarePage.value("ok").toBool());
    QVERIFY(softwarePage.value("data").toObject().value("rows").toArray().size() <= 2);
    if (!qEnvironmentVariableIsEmpty("MYFOLDER_TEST_SERVICE_PATH")) {
        QTcpServer model; QVERIFY(model.listen(QHostAddress::LocalHost));
        connect(&model, &QTcpServer::newConnection, this, [&model] {
            auto peer = model.nextPendingConnection(); peer->setParent(&model);
            connect(peer, &QTcpSocket::readyRead, peer, [peer] {
                auto bytes = peer->property("buffer").toByteArray() + peer->readAll(); peer->setProperty("buffer", bytes);
                const auto headerEnd = bytes.indexOf("\r\n\r\n"); if (headerEnd < 0 || peer->property("done").toBool()) return;
                int length = 0; for (const auto &line : bytes.left(headerEnd).split('\n')) if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
                if (bytes.size() - headerEnd - 4 < length) return;
                peer->setProperty("done", true);
                const QByteArray body = "{\"choices\":[{\"message\":{\"content\":\"{\\\"ok\\\":true}\"}}],\"usage\":{\"total_tokens\":10}}";
                peer->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body); peer->disconnectFromHost();
            });
        });
        auto configured = exchange(socket, {{"requestId", "packaged-ai-configure"}, {"action", "agent.ai.configure"}, {"payload", QJsonObject{
            {"baseUrl", QString("http://127.0.0.1:%1/v1").arg(model.serverPort())}, {"model", "local-package-test"}, {"storeKey", false}}}});
        QVERIFY2(configured.value("ok").toBool(), qPrintable(configured.value("message").toString()));
        QJsonObject ai; QElapsedTimer aiTimer; aiTimer.start(); int attempts = 0;
        do { ai = exchange(socket, {{"requestId", QString("packaged-ai-config-%1").arg(++attempts)}, {"action", "agent.ai.status"}}).value("data").toObject();
            if (!ai.value("busy").toBool()) break; QTest::qWait(20);
        } while (aiTimer.elapsed() < 10000);
        const auto started = exchange(socket, {{"requestId", "packaged-ai-start"}, {"action", "agent.ai.start"}, {"payload", QJsonObject{{"kind", "TEST_MODEL"}}}});
        QVERIFY2(started.value("ok").toBool(), qPrintable(started.value("message").toString())); aiTimer.restart();
        do { ai = exchange(socket, {{"requestId", QString("packaged-ai-result-%1").arg(++attempts)}, {"action", "agent.ai.status"}}).value("data").toObject();
            if (!ai.value("busy").toBool()) break; QTest::qWait(20);
        } while (aiTimer.elapsed() < 20000);
        QCOMPARE(ai.value("lastJob").toObject().value("state").toString(), QString("SUCCEEDED"));
        QVERIFY(ai.value("modelConfiguration").toObject().value("pythonExecutable").toString().isEmpty());
    }
    const auto cleared = exchange(socket, QJsonObject{
        {"requestId", "inventory-clear"}, {"action", "agent.clear_credentials"}});
    QVERIFY(cleared.value("ok").toBool());
    const auto emptyInventory = exchange(socket, QJsonObject{
        {"requestId", "inventory-after-clear"}, {"action", "agent.inventory.status"}});
    QVERIFY(emptyInventory.value("data").toObject().value("snapshot").toObject().isEmpty());
    const auto emptyCatalog = exchange(socket, {{"requestId", "catalog-after-clear"}, {"action", "agent.discovery.page"}});
    QVERIFY(emptyCatalog.value("data").toObject().value("rows").toArray().isEmpty());

    const QJsonObject shutdown = exchange(socket, QJsonObject{
        {"requestId", "process-stop"}, {"action", "agent.shutdown"}});
    QVERIFY(shutdown.value("ok").toBool());
    if (!process.waitForFinished(3000)) {
        process.kill();
        process.waitForFinished(1000);
        QFAIL("Agent Service did not exit after authenticated shutdown");
    }
    QCOMPARE(process.exitCode(), 0);
}

void AgentIpcServerTest::acceptsSignedTaskAcrossRealProcessBoundary()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QByteArray secret = "fedcba9876543210fedcba9876543210";
    const QString secretPath = temporary.filePath("ipc.secret");
    QFile secretFile(secretPath);
    QVERIFY(secretFile.open(QIODevice::WriteOnly));
    QCOMPARE(secretFile.write(secret), secret.size());
    secretFile.close();

    const QString name = "MyFolder.AgentService.TaskTest."
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString executable = serviceExecutable();
    QProcess process;
    QProcessEnvironment environment = serviceEnvironment();
    const QString isolatedData = temporary.filePath("application-data");
    QDir().mkpath(isolatedData);
    environment.insert("APPDATA", isolatedData);
    environment.insert("LOCALAPPDATA", isolatedData);
    environment.insert("XDG_DATA_HOME", isolatedData);
    process.setProcessEnvironment(environment);
    process.setProgram(executable);
    process.setArguments({"--server-name", name, "--secret-file", secretPath});
    process.start();
    QVERIFY2(process.waitForStarted(3000), qPrintable(process.errorString()));

    QLocalSocket socket;
    QElapsedTimer connectionTimer;
    connectionTimer.start();
    while (socket.state() != QLocalSocket::ConnectedState && connectionTimer.elapsed() < 3000) {
        socket.abort();
        socket.connectToServer(name);
        socket.waitForConnected(100);
    }
    QVERIFY2(socket.state() == QLocalSocket::ConnectedState, qPrintable(socket.errorString()));
    QVERIFY(exchange(socket, QJsonObject{
        {"requestId", "task-open"}, {"action", "session.open"},
        {"sessionSecret", QString::fromUtf8(secret)}}).value("ok").toBool());
    QVERIFY(exchange(socket, QJsonObject{
        {"requestId", "task-configure"}, {"action", "agent.configure"},
        {"payload", QJsonObject{{"deviceId", "device-1"},
                                {"deviceToken", "device-secret"}}}}).value("ok").toBool());

    socket.write(QJsonDocument(QJsonObject{
        {"requestId", "task-offer"}, {"action", "task.offer"},
        {"payload", QJsonObject{{"envelope", signedEchoEnvelope()}}}
    }).toJson(QJsonDocument::Compact) + "\n");
    socket.flush();

    bool accepted = false;
    QElapsedTimer taskTimer;
    taskTimer.start();
    while (!accepted && taskTimer.elapsed() < 3000) {
        if (!socket.canReadLine()) socket.waitForReadyRead(100);
        while (socket.canReadLine()) {
            const QJsonObject frame = QJsonDocument::fromJson(socket.readLine()).object();
            if (frame.value("requestId").toString() == "task-offer")
                accepted = frame.value("ok").toBool();
        }
    }
    QVERIFY2(accepted, "Agent Service did not acknowledge the signed task");

    const QJsonObject shutdown = exchange(socket, QJsonObject{
        {"requestId", "task-stop"}, {"action", "agent.shutdown"}});
    QVERIFY(shutdown.value("ok").toBool());
    if (!process.waitForFinished(3000)) {
        process.kill();
        process.waitForFinished(1000);
        QFAIL("Agent Service did not exit after task test");
    }
}

void AgentIpcServerTest::executesSignedTaskOverServerSocketWithoutUiProcess()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QWebSocketServer controlServer(QStringLiteral("MyFolder Agent control test"),
                                   QWebSocketServer::NonSecureMode);
    QVERIFY2(controlServer.listen(QHostAddress::LocalHost, 0),
             qPrintable(controlServer.errorString()));

    const QByteArray secret = "00112233445566778899aabbccddeeff";
    const QString secretPath = temporary.filePath("ipc.secret");
    QFile secretFile(secretPath);
    QVERIFY(secretFile.open(QIODevice::WriteOnly));
    QCOMPARE(secretFile.write(secret), secret.size());
    secretFile.close();

    const QString name = "MyFolder.AgentService.ServerSocketTest."
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString executable = serviceExecutable();
    QProcess process;
    QProcessEnvironment environment = serviceEnvironment();
    const QString isolatedData = temporary.filePath("application-data");
    QDir().mkpath(isolatedData);
    environment.insert("APPDATA", isolatedData);
    environment.insert("LOCALAPPDATA", isolatedData);
    environment.insert("XDG_DATA_HOME", isolatedData);
    process.setProcessEnvironment(environment);
    process.setProgram(executable);
    process.setArguments({"--server-name", name, "--secret-file", secretPath});
    process.start();
    QVERIFY2(process.waitForStarted(3000), qPrintable(process.errorString()));

    QLocalSocket socket;
    QElapsedTimer connectionTimer;
    connectionTimer.start();
    while (socket.state() != QLocalSocket::ConnectedState && connectionTimer.elapsed() < 3000) {
        socket.abort();
        socket.connectToServer(name);
        socket.waitForConnected(100);
    }
    QVERIFY2(socket.state() == QLocalSocket::ConnectedState, qPrintable(socket.errorString()));
    QVERIFY(exchange(socket, QJsonObject{
        {"requestId", "server-open"}, {"action", "session.open"},
        {"sessionSecret", QString::fromUtf8(secret)}}).value("ok").toBool());

    const QString baseUrl = QString("http://127.0.0.1:%1").arg(controlServer.serverPort());
    QVERIFY(exchange(socket, QJsonObject{
        {"requestId", "server-configure"}, {"action", "agent.configure"},
        {"payload", QJsonObject{{"baseUrl", baseUrl}, {"deviceId", "device-1"},
                                {"deviceToken", "device-secret"}}}}).value("ok").toBool());

    QElapsedTimer webSocketTimer;
    webSocketTimer.start();
    while (!controlServer.hasPendingConnections() && webSocketTimer.elapsed() < 4000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QTest::qWait(10);
    }
    QVERIFY2(controlServer.hasPendingConnections(),
             "Agent Service did not establish its independent server WebSocket");
    QScopedPointer<QWebSocket> agentSocket(controlServer.nextPendingConnection());
    QVERIFY(agentSocket);
    QCOMPARE(agentSocket->requestUrl().path(), QString("/api/v2/agent/connect"));
    QCOMPARE(QUrlQuery(agentSocket->requestUrl()).queryItemValue("deviceId"),
             QString("device-1"));
    QCOMPARE(agentSocket->request().rawHeader("X-Device-Token"), QByteArray("device-secret"));

    bool succeeded = false;
    QJsonObject completed;
    connect(agentSocket.data(), &QWebSocket::textMessageReceived, this,
            [&succeeded, &completed](const QString &text) {
        const QJsonObject frame = QJsonDocument::fromJson(text.toUtf8()).object();
        if (frame.value("action").toString() != "agent.task.event") return;
        const QJsonObject payload = frame.value("payload").toObject();
        if (payload.value("state").toString() != "SUCCEEDED") return;
        succeeded = true;
        completed = payload;
    });

    const QJsonObject offer{
        {"action", "agent.task.offer"},
        {"timestamp", "2026-08-26T00:00:00Z"},
        {"msgId", "server-task-offer"},
        {"payload", signedEchoEnvelope()}
    };
    agentSocket->sendTextMessage(QString::fromUtf8(
            QJsonDocument(offer).toJson(QJsonDocument::Compact)));

    QElapsedTimer taskTimer;
    taskTimer.start();
    while (!succeeded && taskTimer.elapsed() < 4000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (agentSocket->state() != QAbstractSocket::ConnectedState) break;
        agentSocket->flush();
        QTest::qWait(10);
    }
    QVERIFY2(succeeded, "Headless Agent Service did not complete the WebSocket task");
    QCOMPARE(completed.value("data").toObject().value("echo").toString(), QString("hello"));
    QCOMPARE(completed.value("data").toObject().value("deviceId").toString(),
             QString("device-1"));

    int reportFrames = 0; QJsonObject published;
    connect(agentSocket.data(), &QWebSocket::textMessageReceived, this, [&](const QString &text) {
        const auto message = QJsonDocument::fromJson(text.toUtf8()).object();
        if (message.value("action").toString() != "agent.device.report") return;
        ++reportFrames; published = message.value("payload").toObject();
        const QJsonObject ack{{"reportId", published.value("reportId")}, {"streamId", published.value("streamId")},
            {"revision", published.value("revision")}, {"accepted", true}};
        agentSocket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
            {"action", "agent.device.report.ack"}, {"payload", ack}}).toJson(QJsonDocument::Compact)));
    });
    agentSocket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{{"action", "agent.hello.ack"},
        {"payload", QJsonObject{{"features", QJsonArray{"device.report.v1"}}}}}).toJson(QJsonDocument::Compact)));
    QJsonObject reportStatus; QElapsedTimer reportTimer; reportTimer.start(); int poll = 0;
    do {
        reportStatus = exchange(socket, {{"requestId", QString("report-ready-%1").arg(++poll)}, {"action", "agent.reports.status"}}).value("data").toObject();
        if (!reportStatus.value("busy").toBool() && reportStatus.value("serverSupported").toBool()) break;
        QTest::qWait(10);
    } while (reportTimer.elapsed() < 5000);
    QVERIFY(reportStatus.value("serverSupported").toBool());
    QVERIFY(reportStatus.value("policy").toObject().value("enabled").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(reportFrames > 0, 20000);
    QVERIFY(exchange(socket, {{"requestId", "report-enable"}, {"action", "agent.reports.configure"},
        {"payload", QJsonObject{{"enabled", true}, {"includeSoftwareNames", false}}}}).value("ok").toBool());
    reportTimer.restart();
    do {
        reportStatus = exchange(socket, {{"requestId", QString("report-save-%1").arg(++poll)}, {"action", "agent.reports.status"}}).value("data").toObject();
        if (!reportStatus.value("busy").toBool()) break;
        QTest::qWait(10);
    } while (reportTimer.elapsed() < 5000);
    QVERIFY(exchange(socket, {{"requestId", "report-flush"}, {"action", "agent.reports.flush"}}).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(reportFrames > 1 &&
        !published.value("data").toObject().value("privacy").toObject().value("includeSoftwareNames").toBool(), 10000);
    QCOMPARE(published.value("mode").toString(), QString("FULL"));
    QVERIFY(!published.value("data").toObject().value("privacy").toObject().value("includeSoftwareNames").toBool());
    reportTimer.restart();
    do {
        reportStatus = exchange(socket, {{"requestId", QString("report-ack-%1").arg(++poll)}, {"action", "agent.reports.status"}}).value("data").toObject();
        if (reportStatus.value("ackRevision").toInteger() > 0) break;
        QTest::qWait(10);
    } while (reportTimer.elapsed() < 5000);
    QVERIFY(reportStatus.value("ackRevision").toInteger() > 0);
    QVERIFY(exchange(socket, {{"requestId", "report-disable"}, {"action", "agent.reports.configure"},
        {"payload", QJsonObject{{"enabled", false}}}}).value("ok").toBool());

    const QJsonObject shutdown = exchange(socket, QJsonObject{
        {"requestId", "server-stop"}, {"action", "agent.shutdown"}});
    QVERIFY(shutdown.value("ok").toBool());
    if (!process.waitForFinished(3000)) {
        process.kill();
        process.waitForFinished(1000);
        QFAIL("Agent Service did not exit after headless server task test");
    }
}

QTEST_GUILESS_MAIN(AgentIpcServerTest)
#include "agentipcserver_test.moc"
