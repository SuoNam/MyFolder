#include <QtTest>
#include <QFile>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QJsonDocument>
#include <QJsonArray>
#include "../libs/ai/aiworkerbridge.h"

class AiWorkerBridgeTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void realWorkerAndMockModelCompleteWithoutLeakingKey();
    void handlesSplitFramesAndCoalescedMessages();
    void rejectsPollutionAndOversize_data();
    void rejectsPollutionAndOversize();
    void cancelsUnresponsiveWorker();
    void softwareJobDoesNotArmLegacyDeadline();
};
void AiWorkerBridgeTest::init() {
    if (!QFileInfo::exists(AI_TEST_PYTHON)) QSKIP("Install isolated AI requirements or pass MYFOLDER_TEST_PYTHON");
    if (!AiWorkerBridge::ordinaryProcess()) QSKIP("Worker must run at ordinary user integrity; elevated worker launch is intentionally refused");
}
static QJsonObject job() {
    return {{"kind", "IDENTIFY"}, {"software", QJsonObject{{"softwareId", "software-test"}, {"name", "Example"}}},
        {"model", QJsonObject{{"baseUrl", "http://127.0.0.1:1/v1"}, {"model", "mock"}, {"apiKey", "qt-test-secret"}}},
        {"budget", QJsonObject{{"maxDurationMs", 10000}}}};
}
static QString fixture(const QTemporaryDir &directory, const QByteArray &body) {
    const auto path = directory.filePath("worker.py"); QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return {};
    file.write(body); file.close(); return path;
}
void AiWorkerBridgeTest::realWorkerAndMockModelCompleteWithoutLeakingKey() {
    QTcpServer server; QVERIFY(server.listen(QHostAddress::LocalHost)); bool receivedCredential = false;
    connect(&server, &QTcpServer::newConnection, this, [&] {
        auto socket = server.nextPendingConnection(); socket->setParent(&server);
        connect(socket, &QTcpSocket::readyRead, this, [socket, &receivedCredential] {
            auto buffer = socket->property("requestBuffer").toByteArray() + socket->readAll();
            socket->setProperty("requestBuffer", buffer);
            const int end = buffer.indexOf("\r\n\r\n"); if (end < 0 || socket->property("responded").toBool()) return;
            int length = 0; for (const auto &line : buffer.left(end).split('\n')) if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
            if (buffer.size() - end - 4 < length) return;
            socket->setProperty("responded", true); receivedCredential = buffer.left(end).contains("qt-test-secret");
            const QJsonObject description{{"action", "finish"}, {"description", "Software test"},
                {"identifiedAs", QJsonObject{{"name", "Example"}, {"category", "SOFTWARE"}, {"purpose", "Tests"}, {"confidence", "INFERRED"}}}, {"capabilities", QJsonArray()}};
            const auto response = QJsonDocument(QJsonObject{{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", QString::fromUtf8(QJsonDocument(description).toJson(QJsonDocument::Compact))}}}}}},
                {"usage", QJsonObject{{"total_tokens", 100}}}}).toJson(QJsonDocument::Compact);
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(response.size()) + "\r\nConnection: close\r\n\r\n" + response);
            socket->disconnectFromHost();
        });
    });
    AiWorkerBridge bridge; QString error; QVERIFY2(bridge.setRuntime(AI_TEST_PYTHON, AI_WORKER_SCRIPT, &error), qPrintable(error));
    QSignalSpy finished(&bridge, &AiWorkerBridge::jobFinished);
    auto payload = job(); auto config = payload.value("model").toObject(); config.insert("baseUrl", QString("http://127.0.0.1:%1/v1").arg(server.serverPort())); payload.insert("model", config);
    QVERIFY2(bridge.startJob("job-real", payload, &error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 20000);
    QVERIFY2(finished[0][1].toBool(), qPrintable(finished[0][4].toString())); QVERIFY(receivedCredential);
    QVERIFY(!QJsonDocument(bridge.status()).toJson().contains("qt-test-secret"));
    QVERIFY(!QJsonDocument(finished[0][2].toJsonObject()).toJson().contains("qt-test-secret"));
}
void AiWorkerBridgeTest::handlesSplitFramesAndCoalescedMessages() {
    QTemporaryDir temporary; QVERIFY(temporary.isValid());
    const auto script = fixture(temporary,
        "import sys,json,time\nready=json.dumps({'protocolVersion':1,'type':'worker.ready','jobId':'','payload':{}}).encode()+b'\\n'\n"
        "sys.stdout.buffer.write(ready[:12]);sys.stdout.buffer.flush();time.sleep(.05);sys.stdout.buffer.write(ready[12:]);sys.stdout.buffer.flush()\n"
        "job=json.loads(sys.stdin.buffer.readline())\n"
        "for kind in ['job.progress','job.result']:\n sys.stdout.buffer.write((json.dumps({'protocolVersion':1,'type':kind,'jobId':job['jobId'],'payload':{'safe':True}})+'\\n').encode())\n"
        "sys.stdout.buffer.flush();sys.stdin.buffer.readline()\n");
    AiWorkerBridge bridge; QString error; QVERIFY(bridge.setRuntime(AI_TEST_PYTHON, script, &error));
    QSignalSpy finished(&bridge, &AiWorkerBridge::jobFinished), progress(&bridge, &AiWorkerBridge::progress);
    QVERIFY(bridge.startJob("fragmented", job(), &error)); QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 10000);
    QVERIFY(finished[0][1].toBool()); QCOMPARE(progress.count(), 1);
}
void AiWorkerBridgeTest::rejectsPollutionAndOversize_data() {
    QTest::addColumn<QByteArray>("body"); QTest::addColumn<QString>("code");
    QTest::newRow("pollution") << QByteArray("print('DEBUG qt-test-secret',flush=True)\n") << QString("WORKER_INVALID_OUTPUT");
    QTest::newRow("oversize") << QByteArray("print('x'*270000,flush=True)\n") << QString("WORKER_FRAME_TOO_LARGE");
}
void AiWorkerBridgeTest::rejectsPollutionAndOversize() {
    QFETCH(QByteArray, body); QFETCH(QString, code); QTemporaryDir temporary; QVERIFY(temporary.isValid());
    AiWorkerBridge bridge; QString error; QVERIFY(bridge.setRuntime(AI_TEST_PYTHON, fixture(temporary, body), &error));
    QSignalSpy finished(&bridge, &AiWorkerBridge::jobFinished);
    QVERIFY(bridge.startJob("invalid", job(), &error)); QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 10000);
    QVERIFY(!finished[0][1].toBool()); QCOMPARE(finished[0][3].toString(), code);
    QVERIFY(!QJsonDocument(bridge.status()).toJson().contains("qt-test-secret"));
}
void AiWorkerBridgeTest::cancelsUnresponsiveWorker() {
    QTemporaryDir temporary; QVERIFY(temporary.isValid());
    const auto script = fixture(temporary, "import sys,json,time\nprint(json.dumps({'protocolVersion':1,'type':'worker.ready','jobId':'','payload':{}}),flush=True)\nsys.stdin.buffer.readline();time.sleep(60)\n");
    AiWorkerBridge bridge; QString error; QVERIFY(bridge.setRuntime(AI_TEST_PYTHON, script, &error));
    QSignalSpy finished(&bridge, &AiWorkerBridge::jobFinished);
    QVERIFY(bridge.startJob("cancel", job(), &error)); QTRY_COMPARE_WITH_TIMEOUT(bridge.status().value("state").toString(), QString("RUNNING"), 5000);
    bridge.cancel(); QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
    QVERIFY(!finished[0][1].toBool()); QCOMPARE(finished[0][3].toString(), QString("JOB_CANCELLED"));
}
void AiWorkerBridgeTest::softwareJobDoesNotArmLegacyDeadline() {
    QTemporaryDir temporary; QVERIFY(temporary.isValid());
    const auto script = fixture(temporary,
        "import sys,json,time\nprint(json.dumps({'protocolVersion':1,'type':'worker.ready','jobId':'','payload':{}}),flush=True)\n"
        "for line in sys.stdin:\n job=json.loads(line)\n time.sleep(1.6)\n"
        " print(json.dumps({'protocolVersion':1,'type':'job.result','jobId':job['jobId'],'payload':{'safe':True}}),flush=True)\n");
    AiWorkerBridge bridge; QString error; QVERIFY(bridge.setRuntime(AI_TEST_PYTHON, script, &error));
    QSignalSpy finished(&bridge, &AiWorkerBridge::jobFinished), cancelled(&bridge, &AiWorkerBridge::cancellationRequested);
    auto payload = job(); payload.insert("budget", QJsonObject{{"maxDurationMs", 1000}});
    // Covers both a newly launched and a reused worker.
    for (int i = 0; i < 2; ++i) {
        QVERIFY(bridge.startJob(QString("unbounded-%1").arg(i), payload, &error));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), i + 1, 6000);
        QVERIFY(finished[i][1].toBool());
    }
    QCOMPARE(cancelled.count(), 0);
}
QTEST_GUILESS_MAIN(AiWorkerBridgeTest)
#include "aiworkerbridge_test.moc"
