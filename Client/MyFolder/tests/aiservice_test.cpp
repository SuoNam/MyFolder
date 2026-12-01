#include <QtTest>
#include <QFile>
#include <QDir>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QJsonDocument>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QUuid>
#include <algorithm>
#include "../libs/ai/aiservice.h"
#include "../libs/ai/automaticresearchpolicy.h"
#include "../libs/ai/capabilitystore.h"

class AiServiceTest : public QObject {
    Q_OBJECT
private slots:
    void settingsNeverExposeKeyAndFollowIdentity();
    void automaticResearchRequiresACredibleLocalAnchor();
    void realExplorationUsesRuntimeAndPersistsUnknownCapability();
    void programHealthRequiresGrantAndDoesNotNeedModel();
};
static QJsonObject modelConfig(quint16 port) { return {{"baseUrl", QString("http://127.0.0.1:%1/v1").arg(port)}, {"model", "local-mock"},
    {"apiKey", "service-test-secret"}, {"storeKey", false}, {"pythonExecutable", QString(AI_TEST_PYTHON)}}; }
void AiServiceTest::settingsNeverExposeKeyAndFollowIdentity() {
    QStandardPaths::setTestModeEnabled(true); QTemporaryDir fixture; QVERIFY(fixture.isValid());
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("ai-settings", "test-token");
    SoftwareDiscovery discovery(fixture.filePath("discovery"));
    AiService service(&runtime, &discovery, fixture.filePath("ai"));
    service.configureIdentity("local", "A"); QTRY_VERIFY_WITH_TIMEOUT(service.status().value("ready").toBool(), 10000);
    auto legacyConfiguration = modelConfig(1);
    legacyConfiguration.insert("maxTokens", 512);
    legacyConfiguration.insert("maxOutputTokens", 128);
    legacyConfiguration.insert("maxDurationMs", 1000);
    QString error; QVERIFY2(service.configureModel(legacyConfiguration, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 10000);
    QVERIFY(service.status().value("modelConfiguration").toObject().value("hasKey").toBool());
    QVERIFY(!service.status().value("modelConfiguration").toObject().contains("maxTokens"));
    QVERIFY(!service.status().value("modelConfiguration").toObject().contains("maxOutputTokens"));
    QVERIFY(!service.status().value("modelConfiguration").toObject().contains("maxDurationMs"));
    QVERIFY(!QJsonDocument(service.status()).toJson().contains("service-test-secret"));
    service.configureIdentity("local", "B"); QTRY_VERIFY_WITH_TIMEOUT(service.status().value("ready").toBool(), 10000);
    QVERIFY(!service.status().value("modelConfiguration").toObject().value("hasKey").toBool());
    service.configureIdentity("local", "A"); QTRY_VERIFY_WITH_TIMEOUT(service.status().value("ready").toBool(), 10000);
    QVERIFY(!service.status().value("modelConfiguration").toObject().value("hasKey").toBool()); // session-only key was not persisted
    service.clearIdentity(); QVERIFY(!service.status().value("configured").toBool()); runtime.clearCredentials();
}
void AiServiceTest::automaticResearchRequiresACredibleLocalAnchor() {
    using namespace AutomaticResearchPolicy;
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto suite = QDir::cleanPath(fixture.filePath("actual-suite"));
    const auto stale = fixture.filePath("removed-install-location");
    QVERIFY(QDir().mkpath(suite));
    QFile entry(suite + "/fixture.exe"); QVERIFY(entry.open(QIODevice::WriteOnly)); entry.write("metadata fixture"); entry.close();

    const QJsonObject registryOnly{{"presence", "OBSERVED"}, {"discoveryState", "REGISTERED"}, {"source", "HKLM:32"}};
    QCOMPARE(softwareDirectory(registryOnly), QString());
    QCOMPARE(softwareDirectory(QJsonObject{{"installLocation", stale}, {"entryPath", suite + "/missing.exe"}}), QString());
    QCOMPARE(softwareDirectory(QJsonObject{{"installLocation", QDir::homePath()}}), QString());
    QCOMPARE(softwareDirectory(QJsonObject{{"installLocation", "//host/shared"}}), QString());
    QCOMPARE(softwareDirectory(QJsonObject{{"installLocation", suite}}), suite);
    QCOMPARE(softwareDirectory(QJsonObject{{"installLocation", stale}, {"entryPath", entry.fileName()}}), suite);

#ifdef Q_OS_WIN
    // Simulate an entry directly inside a shared root without touching real system folders.
    {
        const auto priorProgramData = qgetenv("ProgramData");
        const bool hadProgramData = qEnvironmentVariableIsSet("ProgramData");
        const auto restore = qScopeGuard([&] {
            if (hadProgramData) qputenv("ProgramData", priorProgramData);
            else qunsetenv("ProgramData");
        });
        QVERIFY(qputenv("ProgramData", suite.toUtf8()));
        QCOMPARE(softwareDirectory(QJsonObject{{"installLocation", suite}, {"entryPath", entry.fileName()}}), QString());
    }
#else
    QCOMPARE(softwareDirectory(QJsonObject{{"installLocation", "/usr/bin"}, {"entryPath", "/usr/bin/ls"}}), QString());
#endif

    QVERIFY(!hasApprovedLocalAnchor(QJsonArray{}));
    QVERIFY(!hasApprovedLocalAnchor(QJsonArray{"program_files", "program_files_x86", "usr_bin", "opt"}));
    QVERIFY(!hasApprovedLocalAnchor(QJsonArray{"scan_0", "scan_17"}));
    QVERIFY(hasApprovedLocalAnchor(QJsonArray{"software", "program_files"}));
    QVERIFY(hasApprovedLocalAnchor(QJsonArray{"program_files", "scan_1"}));
    QVERIFY(hasApprovedLocalAnchor(QJsonArray{"usr_bin", "scan_16"}));
}
void AiServiceTest::realExplorationUsesRuntimeAndPersistsUnknownCapability() {
    if (!QFileInfo::exists(AI_TEST_PYTHON)) QSKIP("Isolated Python AI dependencies not installed");
    if (!AiWorkerBridge::ordinaryProcess()) QSKIP("Worker intentionally refuses elevated process inheritance");
    QStandardPaths::setTestModeEnabled(true); QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto sourceRoot = fixture.filePath("software"); QVERIFY(QDir().mkpath(sourceRoot));
    QFile entry(sourceRoot + "/Example.exe"); QVERIFY(entry.open(QIODevice::WriteOnly)); entry.write("metadata fixture, never execute"); entry.close();
    QFile secondEntry(sourceRoot + "/Another.exe"); QVERIFY(secondEntry.open(QIODevice::WriteOnly)); secondEntry.write("other fixture, never execute"); secondEntry.close();
    QFile readme(sourceRoot + "/README.txt"); QVERIFY(readme.open(QIODevice::WriteOnly)); readme.write("Example toolkit contains a compiler interface."); readme.close();
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("ai-service", "test-token"); runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    QSignalSpy remote(&runtime, &AgentRuntime::sendAgentMessage);
    SoftwareDiscovery discovery(fixture.filePath("discovery")); discovery.configureIdentity("local", "ai-service");
    QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 10000);
    QString error; QVERIFY(discovery.refresh({{"roots", QJsonArray{sourceRoot}}}, &error));
    QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 15000);
    QString id, secondId;
    for (const auto &value : discovery.records()) {
        if (value.toObject().value("entryPath").toString() == sourceRoot + "/Example.exe") id = value.toObject().value("softwareId").toString();
        if (value.toObject().value("entryPath").toString() == sourceRoot + "/Another.exe") secondId = value.toObject().value("softwareId").toString();
    }
    QVERIFY(!id.isEmpty() && !secondId.isEmpty());
    QTcpServer server; QVERIFY(server.listen(QHostAddress::LocalHost)); int calls = 0, searches = 0;
    bool failNextSearch = false;
    bool deepFindReachedWorker = false;
    int automaticExplorationBudget = 0;
    QJsonValue firstResearchTimeMs(QJsonValue::Undefined);
    connect(&server, &QTcpServer::newConnection, this, [&] {
        auto socket = server.nextPendingConnection(); socket->setParent(&server);
        connect(socket, &QTcpSocket::readyRead, this, [socket, &calls, &searches, &firstResearchTimeMs, &failNextSearch,
                &deepFindReachedWorker, &automaticExplorationBudget] {
            auto buffer = socket->property("buffer").toByteArray() + socket->readAll(); socket->setProperty("buffer", buffer);
            const auto end = buffer.indexOf("\r\n\r\n"); if (end < 0 || socket->property("done").toBool()) return;
            int length = 0; for (const auto &line : buffer.left(end).split('\n')) if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
            if (buffer.size() - end - 4 < length) return;
            socket->setProperty("done", true);
            const auto send = [socket](const QJsonObject &response) {
                const auto body = QJsonDocument(response).toJson(QJsonDocument::Compact);
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            };
            if (buffer.startsWith("POST /v1/tools/search ")) {
                ++searches;
                if (failNextSearch) {
                    failNextSearch = false;
                    socket->write("HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    socket->disconnectFromHost();
                    return;
                }
                send({{"results", QJsonArray{QJsonObject{{"title", "Example documentation"},
                    {"url", "https://example.com/docs"}, {"snippet", "The toolkit exposes a compiler interface."}}}}});
                return;
            }
            ++calls;
            const auto messages = QJsonDocument::fromJson(buffer.mid(end + 4)).object().value("messages").toArray();
            const auto input = messages.size() > 1 ? QJsonDocument::fromJson(messages.at(1).toObject().value("content").toString().toUtf8()).object() : QJsonObject{};
            if (messages.first().toObject().value("content").toString().contains("只回复一个主题标识")) {
                send({{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", "ENVIRONMENTS"}}}}}}});
                return;
            }
            if (input.contains("webSources")) {
                if (firstResearchTimeMs.isUndefined())
                    firstResearchTimeMs = input.value("toolBudget").toObject().value("remainingTimeMs");
                const auto evidence = input.value("toolResults").toArray();
                const auto scopes = input.value("researchScopes").toArray();
                if (input.value("kind").toString() == "EXPLORE") {
                    automaticExplorationBudget = input.value("toolBudget").toObject().value("fixedStepLimit").toInt();
                    for (const auto &value : evidence) {
                        const auto fact = value.toObject();
                        const auto data = QJsonDocument::fromJson(fact.value("result").toString().toUtf8()).object();
                        deepFindReachedWorker |= fact.value("tool") == "find_files" && fact.value("ok").toBool()
                            && data.value("scope") == "scan_1" && data.value("matches").toArray().size() == 1
                            && data.value("matches").toArray().first().toObject().value("relativePath") == "Example.exe";
                    }
                }
                const bool explore = input.value("kind").toString() == "EXPLORE";
                const QString publicUsage = input.value("webResearchStatus").toString() == "UNAVAILABLE" ? QString()
                    : QStringLiteral("通用用途：提供编译器接口 [w1]\n通用用法：选择要编译的项目 [w1]\n");
                const QString answer = explore && evidence.isEmpty() ? scopes.contains("scan_1")
                        ? QStringLiteral("FIND: {\"scope\":\"scan_1\",\"path\":\".\",\"name\":\"Example\",\"suffix\":\"exe\",\"depth\":2}")
                      : scopes.contains("software") ? QStringLiteral("CHECK: [\"Example.exe\",\"Another.exe\"]")
                        : QStringLiteral("LIST: {\"scope\":\"program_files\",\"path\":\"Example\"}")
                    : explore ? publicUsage + QStringLiteral("本机发现：Example.exe [e1]\n发现项：ENTRY_POINT | Example.exe [e1]")
                    : publicUsage.trimmed();
                send({{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", answer}}}}}},
                    {"usage", QJsonObject{{"total_tokens", 100}}}});
                return;
            }
            QJsonObject decision;
            if (calls == 1) decision = {{"action", "tool"}, {"tool", "read_text"}, {"arguments", QJsonObject{{"relativePath", "README.txt"}}}, {"reason", "Read toolkit documentation"}};
            else decision = {{"action", "finish"}, {"description", "Example toolkit"},
                {"identifiedAs", QJsonObject{{"name", "Example"}, {"category", "SOFTWARE"}, {"purpose", "Development"}, {"confidence", "INFERRED"}}},
                {"capabilities", QJsonArray{QJsonObject{{"name", "Compiler interface"}, {"description", "Documentation mentions a compiler interface"},
                    {"contains", QJsonArray{"compiler interface"}}, {"inferredPurpose", "Development"}, {"evidenceIds", QJsonArray{"e1"}}, {"probeEvidenceId", "e1"}, {"confidence", "EVIDENCED"}, {"availability", "UNKNOWN"}}}}};
            if (calls >= 3) decision.insert("capabilities", QJsonArray()); // IDENTIFY batch does not reuse exploration proof IDs.
            if (calls >= 5) decision.insert("capabilities", QJsonArray{QJsonObject{{"name", "Fixture ability"},
                {"description", "Metadata-only result"}, {"contains", QJsonArray()}, {"inferredPurpose", "Development"},
                {"evidenceIds", QJsonArray()}, {"confidence", "INFERRED"}, {"availability", "UNKNOWN"}}});
            send({{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", QString::fromUtf8(QJsonDocument(decision).toJson(QJsonDocument::Compact))}}}}}},
                {"usage", QJsonObject{{"total_tokens", 100}}}});
        });
    });
    AiService service(&runtime, &discovery, fixture.filePath("ai")); service.configureIdentity("local", "ai-service");
    QTRY_VERIFY_WITH_TIMEOUT(service.status().value("ready").toBool(), 10000);
    auto manualConfig = modelConfig(server.serverPort()); manualConfig.remove("apiKey");
    QVERIFY2(service.configureModel(manualConfig, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 10000);
    QVERIFY2(service.start("EXPLORE", id, {{"rootPath", sourceRoot}, {"allowExecution", false}, {"shareToolOutput", true}}, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 20000);
    QVERIFY2(service.status().value("lastJob").toObject().value("state").toString() == "SUCCEEDED", qPrintable(service.status().value("lastError").toString()));
    QCOMPARE(calls, 2); const auto page = service.page(0, 50, id); QCOMPARE(page.value("rows").toArray().size(), 1);
    QCOMPARE(page.value("rows").toArray()[0].toObject().value("availability").toString(), QString("UNKNOWN"));
    QVERIFY(!QJsonDocument(service.reportData()).toJson().contains(sourceRoot.toUtf8()));
    QVERIFY(!QJsonDocument(service.status()).toJson().contains("service-test-secret"));
    const auto capability = page.value("rows").toArray()[0].toObject();
    QVERIFY(capability.value("probeSpec").isObject());
    QVERIFY2(service.inspectEvidence(capability.value("evidenceRefs").toArray()[0].toString(), &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 10000);
    QCOMPARE(service.status().value("lastEvidence").toObject().value("state").toString(), QString("RETAINED"));
    QVERIFY(QJsonDocument(service.status().value("lastEvidence").toObject()).toJson().contains("compiler interface"));
    QVERIFY2(service.checkCapability(capability.value("id").toString(), false, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 10000);
    const auto checked = service.page(0, 50, id).value("rows").toArray()[0].toObject();
    QCOMPARE(checked.value("availability").toString(), QString("UNKNOWN")); // Reading documentation is not executable health.
    QCOMPARE(checked.value("availabilityReason").toString(), QString("ARTIFACT_OBSERVED"));
    QVERIFY(service.inspectHistory(id, &error)); QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 10000);
    QCOMPARE(service.status().value("lastHistory").toObject().value("rows").toArray().size(), 1);
    QCOMPARE(calls, 2); // The deterministic recheck does not spend model tokens.
    QVERIFY(readme.open(QIODevice::WriteOnly | QIODevice::Append)); readme.write("\nEnvironment changed"); readme.close();
    QTRY_COMPARE_WITH_TIMEOUT(service.page(0, 50, id).value("rows").toArray()[0].toObject().value("availabilityReason").toString(), QString("ENVIRONMENT_CHANGED"), 5000);
    QVERIFY(!service.checkCapability(capability.value("id").toString(), false, &error));
    QVERIFY(discovery.refresh({{"roots", QJsonArray{sourceRoot}}}, &error));
    QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 15000);
    QCOMPARE(service.page(0, 50, id).value("rows").toArray()[0].toObject().value("availabilityReason").toString(), QString("ENVIRONMENT_CHANGED"));
    service.configureIdentity("local", "temporary-device"); QTRY_VERIFY_WITH_TIMEOUT(service.status().value("ready").toBool(), 10000);
    service.configureIdentity("local", "ai-service"); QTRY_VERIFY_WITH_TIMEOUT(service.status().value("ready").toBool(), 10000);
    QCOMPARE(service.page(0, 50, id).value("rows").toArray()[0].toObject().value("availabilityReason").toString(), QString("ENVIRONMENT_CHANGED"));
    QVERIFY(!service.startBatch("IDENTIFY", {id, id}, {}, &error));
    QVERIFY2(service.startBatch("IDENTIFY", {id, secondId}, {}, &error), qPrintable(error));
    QVERIFY(service.status().value("busy").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 20000);
    QCOMPARE(service.status().value("batch").toObject().value("completed").toInt(), 2);
    QCOMPARE(service.status().value("batch").toObject().value("failed").toInt(), 0);
    QCOMPARE(service.status().value("batch").toObject().value("state").toString(), QString("FINISHED"));
    QCOMPARE(calls, 4);
    // Saving the key is the only trigger: do not manually start any AI job.
    QVERIFY(!service.hasAutomaticModel());
    failNextSearch = true;
    QSignalSpy automaticUpdates(&service, &AiService::statusChanged);
    QVERIFY2(service.configureModel({{"apiKey", "service-test-secret"}}, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(calls > 4, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(searches > 0, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(firstResearchTimeMs.isNull(), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(deepFindReachedWorker, 20000);
    QCOMPARE(automaticExplorationBudget, 16); // Ordinary 8-step setting; complex topic can continue beyond it.
    QTRY_VERIFY_WITH_TIMEOUT(service.status().value("lastJob").toObject().value("state").toString() == "SUCCEEDED"
        && service.status().value("lastJob").toObject().value("jobId").toString() !=
           service.status().value("batch").toObject().value("results").toArray().last().toObject().value("jobId").toString(), 20000);
    bool parallelObserved = false;
    for (const auto &update : automaticUpdates)
        parallelObserved = parallelObserved || update[0].toJsonObject().value("automatic").toObject().value("active").toInt() >= 2;
    QVERIFY(parallelObserved);
    const auto autoJob = service.status().value("lastJob").toObject();
    QVERIFY(autoJob.value("kind").toString() == "IDENTIFY" || autoJob.value("kind").toString() == "EXPLORE");
    QCOMPARE(autoJob.value("state").toString(), QString("SUCCEEDED"));
    const auto failureLog = service.status().value("failureLog").toObject();
    const auto failures = failureLog.value("entries").toArray();
    QVERIFY(!failures.isEmpty());
    const auto failed = failures.first().toObject();
    QCOMPARE(failed.value("code").toString(), QString("WEB_SEARCH_HTTP_ERROR"));
    QCOMPARE(failed.value("phase").toString(), QString("联网搜索"));
    QVERIFY(failed.value("message").toString().contains("HTTP 503"));
    QVERIFY(!failed.value("softwareName").toString().isEmpty());
    QFile persistedLog(failureLog.value("path").toString());
    QVERIFY(persistedLog.open(QIODevice::ReadOnly));
    const auto firstLine = persistedLog.readLine(); persistedLog.close();
    QVERIFY(!firstLine.contains("service-test-secret"));
    QCOMPARE(QJsonDocument::fromJson(firstLine).object(), failed);
    QVERIFY(!QJsonDocument(service.reportData()).toJson().contains("WEB_SEARCH_HTTP_ERROR"));
    const auto inferred = service.page(0, 50, autoJob.value("softwareId").toString()).value("rows").toArray();
    QVERIFY(!inferred.isEmpty());
    QVERIFY(!inferred[0].toObject().value("researchSources").toArray().isEmpty()
            || inferred[0].toObject().value("researchWarning") == "WEB_SEARCH_HTTP_ERROR");
    const auto rowsWithWarnings = [&service] {
        const auto rows = service.page(0, 50).value("rows").toArray();
        return std::any_of(rows.begin(), rows.end(), [](const QJsonValue &value) {
            return value.toObject().value("researchWarning") == "WEB_SEARCH_HTTP_ERROR";
        });
    };
    QTRY_VERIFY_WITH_TIMEOUT(rowsWithWarnings(), 20000);
    const auto hasVerifiedFixturePath = [&service, &sourceRoot] {
        const auto rows = service.page(0, 50).value("rows").toArray();
        return std::any_of(rows.begin(), rows.end(), [&sourceRoot](const QJsonValue &value) {
            return value.toObject().value("keyFilePaths").toArray().contains(sourceRoot + "/Example.exe");
        });
    };
    QTRY_VERIFY_WITH_TIMEOUT(hasVerifiedFixturePath(), 20000);
    QVERIFY(!QJsonDocument(service.reportData()).toJson().contains("example.com/docs"));
    QVERIFY(!QJsonDocument(service.reportData()).toJson().contains(sourceRoot.toUtf8()));
    QCOMPARE(inferred[0].toObject().value("availability").toString(), QString("UNKNOWN"));
    service.cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 20000);
    QCOMPARE(remote.count(), 0);
    service.configureIdentity("local", "other-device"); QTRY_VERIFY_WITH_TIMEOUT(service.status().value("ready").toBool(), 10000);
    QCOMPARE(service.page(0, 50).value("total").toInt(), 0);
    QVERIFY(service.status().value("failureLog").toObject().value("entries").toArray().isEmpty());
    service.configureIdentity("local", "ai-service"); QTRY_VERIFY_WITH_TIMEOUT(service.status().value("ready").toBool(), 10000);
    QVERIFY(!service.page(0, 50, autoJob.value("softwareId").toString()).value("rows").toArray().isEmpty());
    QCOMPARE(service.status().value("failureLog").toObject().value("entries").toArray().first().toObject(), failed);
    service.clearIdentity(); runtime.clearCredentials();
}
void AiServiceTest::programHealthRequiresGrantAndDoesNotNeedModel() {
    QStandardPaths::setTestModeEnabled(true); QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto tools = fixture.filePath("tools"); QVERIFY(QDir().mkpath(tools));
#ifdef Q_OS_WIN
    const auto source = qEnvironmentVariable("SystemRoot") + "/System32/whoami.exe", executable = tools + "/health.exe";
#else
    const QString source = "/bin/echo", executable = tools + "/health";
#endif
    QVERIFY(QFile::copy(source, executable));
    SoftwareDiscovery discovery(fixture.filePath("discovery")); discovery.configureIdentity("test", "health"); QTRY_VERIFY(!discovery.status().value("busy").toBool());
    QString error; QVERIFY(discovery.refresh({{"roots", QJsonArray{tools}}}, &error)); QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 15000);
    QJsonObject software; for (const auto &value : discovery.records()) if (value.toObject().value("entryPath").toString() == executable) software = value.toObject();
    QVERIFY(!software.isEmpty());
    const auto owner = QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(QJsonArray{"test", "health"}).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    const auto request = QJsonObject{{"tool", "run_entry"}, {"arguments", QJsonObject{{"arguments", QJsonArray()}}}, {"reason", "Check native entry"}};
    const auto context = QJsonObject{{"jobId", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"kind", "EXPLORE"}, {"softwareId", software.value("softwareId")},
        {"rootPath", tools}, {"softwareFingerprint", CapabilityStore::softwareFingerprint(software)}, {"shareToolOutput", true}};
    const auto description = QJsonObject{{"softwareId", software.value("softwareId")}, {"description", "Fixture"},
        {"identifiedAs", QJsonObject{{"name", "Health"}, {"category", "SOFTWARE"}, {"confidence", "INFERRED"}}},
        {"capabilities", QJsonArray{QJsonObject{{"name", "Native entry"}, {"contains", QJsonArray()}, {"confidence", "EVIDENCED"}, {"availability", "UNKNOWN"}, {"evidenceIds", QJsonArray{"e1"}}, {"probeEvidenceId", "e1"}}}}};
    const auto saved = CapabilityStore::saveAnalysis(fixture.filePath("ai/" + owner + "/capabilities.sqlite"), context, description,
        {{"e1", QJsonObject{{"ok", true}, {"request", request}, {"tool", "run_entry"}}}}, std::make_shared<std::atomic_bool>(false));
    QVERIFY2(saved.value("ok").toBool(), qPrintable(saved.value("error").toString()));
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("health", "test-token"); runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    AiService service(&runtime, &discovery, fixture.filePath("ai")); service.configureIdentity("test", "health"); QTRY_VERIFY(service.status().value("ready").toBool());
    const auto id = saved.value("records").toArray()[0].toObject().value("id").toString();
    QVERIFY(!service.checkCapability(id, false, &error)); QVERIFY(!service.checkCapability(id, true, &error));
    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
    QVERIFY2(service.checkCapability(id, true, &error), qPrintable(error)); QTRY_VERIFY_WITH_TIMEOUT(!service.status().value("busy").toBool(), 10000);
    QCOMPARE(service.page(0, 50).value("rows").toArray()[0].toObject().value("availability").toString(), QString("AVAILABLE"));
    QVERIFY(!service.status().value("modelConfiguration").toObject().value("hasKey").toBool());
    runtime.clearCredentials();
}

QTEST_GUILESS_MAIN(AiServiceTest)
#include "aiservice_test.moc"
