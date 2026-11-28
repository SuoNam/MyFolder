#include <QtTest>
#include <QDir>
#include <QFile>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>

#include <algorithm>

#include "../agentruntime.h"

class AgentRuntimeTest : public QObject
{
    Q_OBJECT

private slots:
    void verifiesSharedCanonicalEnvelope();
    void executesEchoAndDoesNotExecuteDuplicateTaskTwice();
    void restoresPendingApprovalAndAcceptsServerRedispatch();
    void executesTerminalAndStreamsOutput();
    void enforcesFullAccessHarnessForShellAndUnscopedFileAccess();
    void reportsTerminalFailureAndTimeout();
    void cancelsRunningTerminalTask();
    void listsProcessesAndFindsAgentProcess();
    void startsStructuredProcessWithArguments();
    void forceTerminatesExternalProcessButProtectsAgent();
    void listsSystemServicesAndProtectsAgentService();
    void routesDesktopOpenThroughInteractiveAgentAndEnforcesApplicationPolicy();
    void routesDesktopObservationAndRejectsUnavailableOrUnapprovedActivation();
    void snapshotsBuildEnvironmentAndRunsApprovedBuildTool();
    void createsArtifactManifestWithHashAndSignatureStatus();
    void dispatchesVerifiedArtifactsAndTracksTransferCompletion();
    void enforcesHighRiskApplicationApprovalAndImmutablePackage();
    void authorizesWorkspaceAndRunsReadOnlyFileTools();
    void mutatesAuthorizedFilesWithExplicitApprovalAndPreconditions();
    void locksAuthorizedWorkspaceMutationsUntilReleased();
    void readsGitStatusDiffAndLogFromAuthorizedRepository();
    void localToolsUseSessionScopeAndNeverReportToRemoteBroker();
    void isolatesWorkspaceTrustAcrossServerAndCredentialChanges();
};

static QByteArray quoted(const QString &value)
{
    QByteArray json = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return json.mid(1, json.size() - 2);
}

static QByteArray canonicalJson(const QJsonValue &value)
{
    if (value.isNull() || value.isUndefined()) return "null";
    if (value.isBool()) return value.toBool() ? "true" : "false";
    if (value.isString()) return quoted(value.toString());
    if (value.isDouble()) return QByteArray::number(value.toDouble(), 'g', 17);
    if (value.isArray()) {
        QByteArray result("[");
        const QJsonArray array = value.toArray();
        for (qsizetype index = 0; index < array.size(); ++index) {
            if (index) result.append(',');
            result.append(canonicalJson(array.at(index)));
        }
        return result.append(']');
    }
    const QJsonObject object = value.toObject();
    QStringList keys = object.keys();
    std::sort(keys.begin(), keys.end());
    QByteArray result("{");
    for (qsizetype index = 0; index < keys.size(); ++index) {
        if (index) result.append(',');
        result.append(quoted(keys.at(index))).append(':').append(canonicalJson(object.value(keys.at(index))));
    }
    return result.append('}');
}

static QByteArray hmacSha256(const QByteArray &key, const QByteArray &message)
{
    constexpr int blockSize = 64;
    QByteArray normalized = key;
    if (normalized.size() > blockSize)
        normalized = QCryptographicHash::hash(normalized, QCryptographicHash::Sha256);
    normalized = normalized.leftJustified(blockSize, '\0', true);
    QByteArray outer(blockSize, char(0x5c));
    QByteArray inner(blockSize, char(0x36));
    for (int index = 0; index < blockSize; ++index) {
        outer[index] = outer.at(index) ^ normalized.at(index);
        inner[index] = inner.at(index) ^ normalized.at(index);
    }
    const QByteArray innerHash = QCryptographicHash::hash(inner + message, QCryptographicHash::Sha256);
    return QCryptographicHash::hash(outer + innerHash, QCryptographicHash::Sha256);
}

static QJsonObject signedEnvelope(QString taskId, QString nonce, QString capability,
                                  QJsonObject payload, QString approvalPolicy = "AUTO")
{
    QJsonObject result{
        {"protocolVersion", 2}, {"taskId", taskId}, {"idempotencyKey", taskId + "-key"},
        {"traceId", nonce}, {"accountId", "alice"}, {"deviceId", "device-1"},
        {"capability", capability}, {"capabilityVersion", "1.0"},
        {"riskLevel", capability == "terminal.execute" || capability == "service.control"
                ? "HIGH" : capability == "desktop.open" ? "MEDIUM" : "LOW"},
        {"approvalPolicy", approvalPolicy},
        {"createdBy", QJsonObject{{"type", "USER"}, {"id", "alice"}}},
        {"createdAt", "2026-08-26T00:00:00Z"}, {"deadline", "2030-01-01T00:00:00Z"},
        {"payload", payload}, {"nonce", nonce},
        {"signatureKeyId", "device-token:device-1:v1"}
    };
    result.insert("signature", QString::fromLatin1(hmacSha256("device-secret", canonicalJson(result))
                  .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)));
    return result;
}

static QJsonObject envelope()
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

static QJsonObject manualApprovalEnvelope()
{
    return QJsonObject{
        {"protocolVersion", 2},
        {"taskId", "5d6bd9e9-bc60-486d-b700-f35d74e03d39"},
        {"idempotencyKey", "echo-manual-1"},
        {"traceId", "0123456789abcdef0123456789abcdea"},
        {"accountId", "alice"},
        {"deviceId", "device-1"},
        {"capability", "task.echo"},
        {"capabilityVersion", "1.0"},
        {"riskLevel", "LOW"},
        {"approvalPolicy", "OWNER_CONFIRMATION"},
        {"createdBy", QJsonObject{{"type", "USER"}, {"id", "alice"}}},
        {"createdAt", "2026-08-26T00:00:00Z"},
        {"deadline", "2030-01-01T00:00:00Z"},
        {"payload", QJsonObject{{"message", "manual hello"}}},
        {"nonce", "0123456789abcdef0123456789abcdea"},
        {"signatureKeyId", "device-token:device-1:v1"},
        {"signature", "lwQ1eLdmwW1mkqLfIZDedzrZpqv25QzyAGCNRJD1ljY"}
    };
}

void AgentRuntimeTest::verifiesSharedCanonicalEnvelope()
{
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QVERIFY(runtime.verifyEnvelope(envelope()));
    QJsonObject modified = envelope();
    modified.insert("payload", QJsonObject{{"message", "changed"}});
    QVERIFY(!runtime.verifyEnvelope(modified));
}

void AgentRuntimeTest::executesEchoAndDoesNotExecuteDuplicateTaskTwice()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);

    runtime.handleEnvelope(envelope());

    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QCOMPARE(messages.count(), 4); // RECEIVED, ACCEPTED, RUNNING, SUCCEEDED
    const QJsonObject running = messages.at(2).at(1).toJsonValue().toObject();
    const QJsonObject completed = messages.at(3).at(1).toJsonValue().toObject();
    QVERIFY(!running.value("leaseOwner").toString().isEmpty());
    QCOMPARE(completed.value("leaseOwner").toString(), running.value("leaseOwner").toString());
    QCOMPARE(completed.value("data").toObject().value("echo").toString(), QString("hello"));

    runtime.handleEnvelope(envelope());
    QCOMPARE(messages.count(), 5); // cached final event is replayed, execution is not repeated
    QCOMPARE(messages.at(4).at(1).toJsonValue().toObject().value("eventType").toString(),
             QString("SUCCEEDED"));
}

void AgentRuntimeTest::restoresPendingApprovalAndAcceptsServerRedispatch()
{
    QStandardPaths::setTestModeEnabled(true);
    const QString stateFile = QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
            .filePath("agent-runtime-v2.json");
    QFile::remove(stateFile);

    {
        AgentRuntime firstRuntime;
        firstRuntime.configure("device-1", "device-secret");
        QVERIFY(firstRuntime.verifyEnvelope(manualApprovalEnvelope()));
        QVERIFY(firstRuntime.handleEnvelope(manualApprovalEnvelope()));
        QCOMPARE(firstRuntime.activeTaskCount(), 1);
        QCOMPARE(firstRuntime.lastTaskState(), QString("WAITING_APPROVAL"));
    }

    AgentRuntime restoredRuntime;
    restoredRuntime.configure("device-1", "device-secret");
    QCOMPARE(restoredRuntime.activeTaskCount(), 1);
    QSignalSpy rejected(&restoredRuntime, &AgentRuntime::protocolRejected);
    QSignalSpy messages(&restoredRuntime, &AgentRuntime::sendAgentMessage);

    QVERIFY(restoredRuntime.handleEnvelope(manualApprovalEnvelope()));
    QCOMPARE(rejected.count(), 0);
    QCOMPARE(restoredRuntime.activeTaskCount(), 1);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("state").toString(),
             QString("WAITING_APPROVAL"));

    restoredRuntime.approveTask(manualApprovalEnvelope().value("taskId").toString());
    QCOMPARE(restoredRuntime.activeTaskCount(), 0);
    QCOMPARE(restoredRuntime.lastTaskState(), QString("SUCCEEDED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("data").toObject()
             .value("echo").toString(), QString("manual hello"));
}

void AgentRuntimeTest::executesTerminalAndStreamsOutput()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QJsonObject task = signedEnvelope("terminal-success", "terminal-success-nonce",
                                      "terminal.execute", QJsonObject{{"shell", "AUTO"},
                                      {"command", "echo myfolder-terminal-ok"},
                                      {"timeoutMs", 10000}, {"maxOutputBytes", 65536}});
    QVERIFY(runtime.handleEnvelope(task));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    bool sawProgress = false;
    QJsonObject completed;
    for (const QList<QVariant> &arguments : messages) {
        const QJsonObject event = arguments.at(1).toJsonValue().toObject();
        if (event.value("eventType") == "PROGRESS") sawProgress = true;
        if (event.value("eventType") == "SUCCEEDED") completed = event;
    }
    QVERIFY(sawProgress);
    QVERIFY(completed.value("data").toObject().value("stdout").toString()
            .contains("myfolder-terminal-ok"));
    QCOMPARE(completed.value("data").toObject().value("exitCode").toInt(), 0);
    QCOMPARE(runtime.activeTaskCount(), 0);
}

void AgentRuntimeTest::enforcesFullAccessHarnessForShellAndUnscopedFileAccess()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir outsideWorkspace;
    QVERIFY(outsideWorkspace.isValid());
    QFile sample(QDir(outsideWorkspace.path()).filePath("visible.txt"));
    QVERIFY(sample.open(QIODevice::WriteOnly));
    sample.write("full-access-visible\n");
    sample.close();

    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("standard-shell-denied",
            "standard-shell-denied-nonce", "terminal.execute",
            QJsonObject{{"command", "echo must-not-run"}, {"timeoutMs", 10000},
                        {"maxOutputBytes", 65536}})));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("HARNESS_POLICY_DENIED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("standard-program-denied",
            "standard-program-denied-nonce", "process.start",
            QJsonObject{{"program", "must-not-run"}, {"arguments", QJsonArray()},
                        {"waitForExit", true}, {"timeoutMs", 10000},
                        {"maxOutputBytes", 65536}})));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("HARNESS_POLICY_DENIED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("standard-volume-denied",
            "standard-volume-denied-nonce", "file.list",
            QJsonObject{{"path", outsideWorkspace.path()}, {"limit", 20}})));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PATH_NOT_AUTHORIZED"));

    runtime.setAuthorityState("FULL_TRUST", "FULL_ACCESS", "USER", "ACTIVATION_REQUIRED");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("unactivated-full-trust-shell",
            "unactivated-full-trust-shell-nonce", "terminal.execute",
            QJsonObject{{"command", "echo must-not-run"}, {"timeoutMs", 10000},
                        {"maxOutputBytes", 65536}})));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("HARNESS_POLICY_DENIED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("unactivated-full-trust-volume",
            "unactivated-full-trust-volume-nonce", "file.list",
            QJsonObject{{"path", outsideWorkspace.path()}, {"limit", 20}})));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PATH_NOT_AUTHORIZED"));

    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("full-access-volume",
            "full-access-volume-nonce", "file.list",
            QJsonObject{{"path", outsideWorkspace.path()}, {"limit", 20}})));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QJsonObject result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("entries").toArray().size(), 1);
    QCOMPARE(result.value("entries").toArray().first().toObject().value("name").toString(),
             QString("visible.txt"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("full-access-shell",
            "full-access-shell-nonce", "terminal.execute",
            QJsonObject{{"command", "echo full-access-shell-ok"},
                        {"workingDirectory", outsideWorkspace.path()}, {"timeoutMs", 10000},
                        {"maxOutputBytes", 65536}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QVERIFY(result.value("stdout").toString().contains("full-access-shell-ok"));
    QCOMPARE(QDir::cleanPath(result.value("workingDirectory").toString()),
             QDir::cleanPath(QFileInfo(outsideWorkspace.path()).canonicalFilePath()));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("full-access-profile",
            "full-access-profile-nonce", "device.get_profile", QJsonObject())));
    result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("authorityHarnessPolicy").toString(), QString("FULL_ACCESS"));
    QCOMPARE(result.value("authorityOsExecutor").toString(), QString("USER"));
    QCOMPARE(result.value("authorityActivationState").toString(), QString("ACTIVE"));
}

void AgentRuntimeTest::reportsTerminalFailureAndTimeout()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("terminal-failure", "terminal-failure-nonce",
            "terminal.execute", QJsonObject{{"command", "exit 7"}, {"timeoutMs", 10000},
                                             {"maxOutputBytes", 65536}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("FAILED"), 10000);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PROCESS_EXIT_NONZERO"));

#ifdef Q_OS_WIN
    const QString slowCommand = "Start-Sleep -Seconds 5";
#else
    const QString slowCommand = "sleep 5";
#endif
    QVERIFY(runtime.handleEnvelope(signedEnvelope("terminal-timeout", "terminal-timeout-nonce",
            "terminal.execute", QJsonObject{{"command", slowCommand}, {"timeoutMs", 1000},
                                             {"maxOutputBytes", 65536}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("TIMED_OUT"), 7000);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PROCESS_TIMEOUT"));
}

void AgentRuntimeTest::cancelsRunningTerminalTask()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
#ifdef Q_OS_WIN
    const QString slowCommand = "Start-Sleep -Seconds 5";
#else
    const QString slowCommand = "sleep 5";
#endif
    QVERIFY(runtime.handleEnvelope(signedEnvelope("terminal-cancel", "terminal-cancel-nonce",
            "terminal.execute", QJsonObject{{"command", slowCommand}, {"timeoutMs", 10000},
                                             {"maxOutputBytes", 65536}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("RUNNING"), 5000);
    runtime.cancelTask("terminal-cancel");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("CANCELLED"), 5000);
    QCOMPARE(runtime.activeTaskCount(), 0);
}

void AgentRuntimeTest::listsProcessesAndFindsAgentProcess()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("process-list", "process-list-nonce",
            "process.list", QJsonObject{{"limit", 1024}})));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    const QJsonArray processes = messages.last().at(1).toJsonValue().toObject()
            .value("data").toObject().value("processes").toArray();
    QVERIFY(!processes.isEmpty());
    bool foundCurrent = false;
    for (const QJsonValue &value : processes) {
        if (value.toObject().value("current").toBool()) foundCurrent = true;
    }
    QVERIFY(foundCurrent);
}

void AgentRuntimeTest::startsStructuredProcessWithArguments()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
#ifdef Q_OS_WIN
    const QString program = "cmd.exe";
    const QJsonArray arguments{"/D", "/S", "/C", "echo structured-process-ok"};
#else
    const QString program = "/bin/echo";
    const QJsonArray arguments{"structured-process-ok"};
#endif
    QVERIFY(runtime.handleEnvelope(signedEnvelope("process-start", "process-start-nonce",
            "process.start", QJsonObject{{"program", program}, {"arguments", arguments},
                                          {"waitForExit", true}, {"timeoutMs", 10000},
                                          {"maxOutputBytes", 65536}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    const QJsonObject result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QVERIFY(result.value("output").toString().contains("structured-process-ok"));
    QCOMPARE(result.value("arguments").toArray(), arguments);
}

void AgentRuntimeTest::forceTerminatesExternalProcessButProtectsAgent()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QProcess sleeper;
#ifdef Q_OS_WIN
    sleeper.start("powershell.exe", {"-NoProfile", "-NonInteractive", "-Command", "Start-Sleep -Seconds 30"});
#else
    sleeper.start("/bin/sleep", {"30"});
#endif
    QVERIFY(sleeper.waitForStarted(5000));
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("process-terminate", "process-terminate-nonce",
            "process.terminate", QJsonObject{{"pid", static_cast<double>(sleeper.processId())},
                                              {"force", true}})));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QTRY_COMPARE_WITH_TIMEOUT(sleeper.state(), QProcess::NotRunning, 5000);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("process-protected", "process-protected-nonce",
            "process.terminate", QJsonObject{{"pid", static_cast<double>(QCoreApplication::applicationPid())},
                                              {"force", true}})));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PROTECTED_PROCESS"));
}

void AgentRuntimeTest::listsSystemServicesAndProtectsAgentService()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("service-list", "service-list-nonce",
            "service.list", QJsonObject{{"query", ""}, {"state", "ALL"},
                                         {"scope", "SYSTEM"}, {"limit", 1024}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 15000);
    QJsonObject result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
#ifdef Q_OS_WIN
    QCOMPARE(result.value("platform").toString(), QString("WINDOWS"));
#else
    QCOMPARE(result.value("platform").toString(), QString("LINUX"));
#endif
    const QJsonArray services = result.value("services").toArray();
    QVERIFY(!services.isEmpty());
    QVERIFY(result.value("count").toInt() >= services.size());
    QVERIFY(!services.first().toObject().value("name").toString().isEmpty());
    QVERIFY(!services.first().toObject().value("state").toString().isEmpty());
    QVERIFY(!services.first().toObject().value("platform").toString().isEmpty());

#ifdef Q_OS_WIN
    const QString protectedName = "MyFolderAgentService";
#else
    const QString protectedName = "myfolder-agent.service";
#endif
    QVERIFY(runtime.handleEnvelope(signedEnvelope("service-protected", "service-protected-nonce",
            "service.control", QJsonObject{{"name", protectedName}, {"action", "STOP"},
                                            {"scope", "SYSTEM"}, {"waitTimeoutMs", 1000}},
            "ASK_EVERY_TIME")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("service-protected");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("FAILED"), 5000);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PROTECTED_SERVICE"));
    QCOMPARE(runtime.activeTaskCount(), 0);
}

void AgentRuntimeTest::routesDesktopOpenThroughInteractiveAgentAndEnforcesApplicationPolicy()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir workspace;
    QTemporaryDir outside;
    QVERIFY(workspace.isValid());
    QVERIFY(outside.isValid());
    const QString filePath = QDir(workspace.path()).filePath("open-me.txt");
    const QString executableLikePath = QDir(workspace.path()).filePath("do-not-run.cmd");
    const QString outsidePath = QDir(outside.path()).filePath("outside.txt");
    QFile file(filePath);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("desktop open test");
    file.close();
    QFile executableLike(executableLikePath);
    QVERIFY(executableLike.open(QIODevice::WriteOnly));
    executableLike.write("echo should-not-run");
    executableLike.close();
    QFile outsideFile(outsidePath);
    QVERIFY(outsideFile.open(QIODevice::WriteOnly));
    outsideFile.write("outside");
    outsideFile.close();

    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QSignalSpy desktopRequests(&runtime, &AgentRuntime::desktopActionRequested);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("open-authorize", "open-authorize-nonce",
            "workspace.authorize", QJsonObject{{"path", workspace.path()}, {"label", "open"}},
            "ASK_ONCE")));
    runtime.approveTask("open-authorize");
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("open-file", "open-file-nonce", "desktop.open",
            QJsonObject{{"targetType", "FILE"}, {"target", filePath}}, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("open-file");
    QTRY_COMPARE_WITH_TIMEOUT(desktopRequests.count(), 1, 1000);
    QCOMPARE(desktopRequests.last().at(1).toString(), QString("desktop.open"));
    QJsonObject request = desktopRequests.last().at(2).value<QJsonObject>();
    QCOMPARE(request.value("targetType").toString(), QString("FILE"));
    QCOMPARE(request.value("target").toString(), QFileInfo(filePath).canonicalFilePath());
    QCOMPARE(request.value("application").toString(), QString());
    runtime.completeDesktopAction("open-file", true, "OK", "opened",
                                  QJsonObject{{"launched", true}});
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QCOMPARE(runtime.activeTaskCount(), 0);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("open-custom-denied", "open-custom-denied-nonce",
            "desktop.open", QJsonObject{{"targetType", "FILE"}, {"target", filePath},
                                         {"application", "editor"}}, "ASK_ONCE")));
    runtime.approveTask("open-custom-denied");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("APPLICATION_POLICY_DENIED"));
    QCOMPARE(desktopRequests.count(), 1);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("open-script-denied", "open-script-denied-nonce",
            "desktop.open", QJsonObject{{"targetType", "FILE"},
                                         {"target", executableLikePath}}, "ASK_ONCE")));
    runtime.approveTask("open-script-denied");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("FILE_TYPE_POLICY_DENIED"));
    QCOMPARE(desktopRequests.count(), 1);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("open-outside-denied", "open-outside-denied-nonce",
            "desktop.open", QJsonObject{{"targetType", "FILE"}, {"target", outsidePath}},
            "ASK_ONCE")));
    runtime.approveTask("open-outside-denied");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PATH_NOT_AUTHORIZED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("open-url-denied", "open-url-denied-nonce",
            "desktop.open", QJsonObject{{"targetType", "URL"},
                                         {"target", "file:///C:/Windows/System32"}},
            "ASK_ONCE")));
    runtime.approveTask("open-url-denied");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("URL_POLICY_DENIED"));

    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("open-custom", "open-custom-nonce", "desktop.open",
            QJsonObject{{"targetType", "FILE"}, {"target", outsidePath},
                        {"application", "editor"}, {"arguments", QJsonArray{"--new-window"}},
                        {"workingDirectory", outside.path()}}, "ASK_ONCE")));
    runtime.approveTask("open-custom");
    QTRY_COMPARE_WITH_TIMEOUT(desktopRequests.count(), 2, 1000);
    request = desktopRequests.last().at(2).value<QJsonObject>();
    QCOMPARE(request.value("application").toString(), QString("editor"));
    QCOMPARE(request.value("arguments").toArray(), QJsonArray{"--new-window"});
    QCOMPARE(request.value("workingDirectory").toString(),
             QFileInfo(outside.path()).canonicalFilePath());
    runtime.completeDesktopAction("open-custom", true, "OK", "launched",
                                  QJsonObject{{"launched", true}, {"processId", 1234}});
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QCOMPARE(runtime.activeTaskCount(), 0);
}

void AgentRuntimeTest::snapshotsBuildEnvironmentAndRunsApprovedBuildTool()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("build-authorize", "build-authorize-nonce",
            "workspace.authorize", QJsonObject{{"path", workspace.path()}, {"label", "build"}},
            "ASK_ONCE")));
    runtime.approveTask("build-authorize");
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("build-snapshot", "build-snapshot-nonce",
            "build.environment.snapshot",
            QJsonObject{{"workingDirectory", workspace.path()},
                        {"tools", QJsonArray{"CMAKE", "GIT"}}, {"probeTimeoutMs", 3000}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 15000);
    QJsonObject result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("workingDirectory").toString(),
             QFileInfo(workspace.path()).canonicalFilePath());
    QCOMPARE(result.value("tools").toArray().size(), 2);
    QVERIFY(result.value("tools").toArray().first().toObject().contains("available"));
    QVERIFY(!result.value("environment").toObject().contains("API_KEY"));

    if (QStandardPaths::findExecutable("cmake").isEmpty()
#ifdef Q_OS_WIN
            && QStandardPaths::findExecutable("cmake.exe").isEmpty()
#endif
            ) QSKIP("cmake is not available on the test PATH");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("build-execute", "build-execute-nonce",
            "build.execute", QJsonObject{{"buildSystem", "CMAKE"},
                                           {"workingDirectory", workspace.path()},
                                           {"arguments", QJsonArray{"-E", "echo", "build-task-ok"}},
                                           {"timeoutMs", 10000}, {"maxOutputBytes", 65536}},
            "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("build-execute");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 15000);
    result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("buildSystem").toString(), QString("CMAKE"));
    QVERIFY(result.value("output").toString().contains("build-task-ok"));
    QCOMPARE(runtime.activeTaskCount(), 0);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("build-custom-denied", "build-custom-denied-nonce",
            "build.execute", QJsonObject{{"buildSystem", "CUSTOM"}, {"program", "cmake"},
                                           {"workingDirectory", workspace.path()}}, "ASK_ONCE")));
    runtime.approveTask("build-custom-denied");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("BUILD_POLICY_DENIED"));
}

void AgentRuntimeTest::createsArtifactManifestWithHashAndSignatureStatus()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    QVERIFY(QDir(workspace.path()).mkpath("release"));
    const QString artifactPath = QDir(workspace.path()).filePath("release/MyFolder.exe");
    const QByteArray contents("unsigned-test-artifact\n");
    QFile artifact(artifactPath);
    QVERIFY(artifact.open(QIODevice::WriteOnly));
    QCOMPARE(artifact.write(contents), contents.size());
    artifact.close();

    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("artifact-authorize", "artifact-authorize-nonce",
            "workspace.authorize", QJsonObject{{"path", workspace.path()}, {"label", "artifact"}},
            "ASK_ONCE")));
    runtime.approveTask("artifact-authorize");
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("artifact-manifest", "artifact-manifest-nonce",
            "artifact.manifest", QJsonObject{{"rootDirectory", workspace.path()},
                                               {"paths", QJsonArray{"release/MyFolder.exe"}},
                                               {"includeSignature", true},
                                               {"maximumTotalBytes", 1024 * 1024}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    QJsonObject result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("artifactCount").toInt(), 1);
    QCOMPARE(static_cast<qint64>(result.value("totalBytes").toDouble()), contents.size());
    QVERIFY(QRegularExpression("^[0-9a-f]{64}$")
            .match(result.value("manifestSha256").toString()).hasMatch());
    const QJsonObject entry = result.value("artifacts").toArray().first().toObject();
    QCOMPARE(entry.value("relativePath").toString(), QString("release/MyFolder.exe"));
    QCOMPARE(entry.value("sha256").toString(), QString::fromLatin1(
            QCryptographicHash::hash(contents, QCryptographicHash::Sha256).toHex()));
    QVERIFY(!entry.value("signature").toObject().value("status").toString().isEmpty());

    QVERIFY(runtime.handleEnvelope(signedEnvelope("artifact-signature-required",
            "artifact-signature-required-nonce", "artifact.manifest",
            QJsonObject{{"rootDirectory", workspace.path()},
                        {"paths", QJsonArray{"release/MyFolder.exe"}},
                        {"includeSignature", true}, {"requireValidSignature", true}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("FAILED"), 10000);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("ARTIFACT_SIGNATURE_REQUIRED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("artifact-traversal", "artifact-traversal-nonce",
            "artifact.manifest", QJsonObject{{"rootDirectory", workspace.path()},
                                               {"paths", QJsonArray{"../outside.bin"}}})));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("ARTIFACT_PATH_INVALID"));

    const QString largePath = QDir(workspace.path()).filePath("release/large.bin");
    QFile large(largePath);
    QVERIFY(large.open(QIODevice::WriteOnly));
    QVERIFY(large.resize(64LL * 1024 * 1024));
    large.close();
    const QJsonObject cancelEnvelope = signedEnvelope("artifact-cancel", "artifact-cancel-nonce",
            "artifact.manifest", QJsonObject{{"rootDirectory", workspace.path()},
                                               {"paths", QJsonArray{"release/large.bin"}},
                                               {"includeSignature", false}});
    QVERIFY(runtime.handleEnvelope(cancelEnvelope));
    QVERIFY(runtime.handleEnvelope(cancelEnvelope));
    QCOMPARE(runtime.activeTaskCount(), 1);
    runtime.cancelTask("artifact-cancel");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("CANCELLED"), 10000);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("CANCELLED_BY_CONTROLLER"));
    QCOMPARE(runtime.activeTaskCount(), 0);
}

void AgentRuntimeTest::dispatchesVerifiedArtifactsAndTracksTransferCompletion()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    QVERIFY(QDir(workspace.path()).mkpath("dist"));
    const QByteArray contents("verified-transfer-artifact\n");
    QFile artifact(QDir(workspace.path()).filePath("dist/app.bin"));
    QVERIFY(artifact.open(QIODevice::WriteOnly));
    QCOMPARE(artifact.write(contents), contents.size());
    artifact.close();

    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy requests(&runtime, &AgentRuntime::artifactTransferRequested);
    QSignalSpy cancellations(&runtime, &AgentRuntime::artifactTransferCancellationRequested);
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("send-authorize", "send-authorize-nonce",
            "workspace.authorize", QJsonObject{{"path", workspace.path()}}, "ASK_ONCE")));
    runtime.approveTask("send-authorize");
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));

    const QJsonObject payload{{"rootDirectory", workspace.path()},
                              {"paths", QJsonArray{"dist/app.bin"}},
                              {"targetDeviceId", "device-2"},
                              {"destinationPath", "inbox/releases"},
                              {"includeSignature", false},
                              {"maximumTotalBytes", 1024 * 1024}};
    const QJsonObject sendEnvelope = signedEnvelope("artifact-send", "artifact-send-nonce",
            "artifact.send", payload, "ASK_ONCE");
    QVERIFY(runtime.handleEnvelope(sendEnvelope));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("artifact-send");
    QTRY_COMPARE_WITH_TIMEOUT(requests.size(), 1, 10000);
    QCOMPARE(runtime.lastTaskState(), QString("RUNNING"));
    QCOMPARE(runtime.activeTaskCount(), 1);
    const QJsonObject request = requests.first().at(1).toJsonObject();
    QCOMPARE(request.value("targetDeviceId").toString(), QString("device-2"));
    QCOMPARE(request.value("destinationPath").toString(), QString("inbox/releases"));
    const QJsonObject sentArtifact = request.value("artifacts").toArray().first().toObject();
    QCOMPARE(sentArtifact.value("sha256").toString(), QString::fromLatin1(
            QCryptographicHash::hash(contents, QCryptographicHash::Sha256).toHex()));

    QVERIFY(runtime.handleEnvelope(sendEnvelope));
    QCOMPARE(requests.size(), 1);
    runtime.completeArtifactTransfer("artifact-send", "PROGRESS", QString(), "half",
                                     QJsonObject{{"transferredBytes", 12}});
    QCOMPARE(runtime.lastTaskState(), QString("RUNNING"));
    runtime.completeArtifactTransfer("artifact-send", "SUCCEEDED", "OK", "done",
                                     QJsonObject{{"receiverSha256Verified", true}});
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QCOMPARE(runtime.activeTaskCount(), 0);

    QJsonObject unsafeDestinationPayload = payload;
    unsafeDestinationPayload.insert("destinationPath", ".");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("artifact-send-unsafe-destination",
            "send-unsafe-destination-nonce", "artifact.send", unsafeDestinationPayload,
            "ASK_ONCE")));
    runtime.approveTask("artifact-send-unsafe-destination");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("FAILED"), 10000);
    QCOMPARE(requests.size(), 1);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("VALIDATION_FAILED"));

    QJsonObject mismatchPayload = payload;
    mismatchPayload.insert("expectedManifestSha256", QString(64, '0'));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("artifact-send-mismatch", "send-mismatch-nonce",
            "artifact.send", mismatchPayload, "ASK_ONCE")));
    runtime.approveTask("artifact-send-mismatch");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("FAILED"), 10000);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("ARTIFACT_MANIFEST_MISMATCH"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("artifact-send-cancel", "send-cancel-nonce",
            "artifact.send", payload, "ASK_ONCE")));
    runtime.approveTask("artifact-send-cancel");
    QTRY_COMPARE_WITH_TIMEOUT(requests.size(), 2, 10000);
    runtime.cancelTask("artifact-send-cancel");
    QCOMPARE(cancellations.size(), 1);
    QCOMPARE(runtime.lastTaskState(), QString("CANCELLED"));
    QCOMPARE(runtime.activeTaskCount(), 0);
}

void AgentRuntimeTest::enforcesHighRiskApplicationApprovalAndImmutablePackage()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
#ifdef Q_OS_WIN
    const QString packagePath = QDir(workspace.path()).filePath("fixture.msi");
#else
    const QString packagePath = QDir(workspace.path()).filePath("fixture.deb");
#endif
    const QByteArray packageContents("not-a-real-installer\n");
    QFile package(packagePath);
    QVERIFY(package.open(QIODevice::WriteOnly));
    QCOMPARE(package.write(packageContents), packageContents.size());
    package.close();
    const QString actualSha = QString::fromLatin1(
            QCryptographicHash::hash(packageContents, QCryptographicHash::Sha256).toHex());

    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("app-authorize", "app-authorize-nonce",
            "workspace.authorize", QJsonObject{{"path", workspace.path()}}, "ASK_ONCE")));
    runtime.approveTask("app-authorize");
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));

    const QJsonObject basePayload{{"packagePath", packagePath},
                                  {"expectedSha256", actualSha},
                                  {"requireValidSignature", false},
                                  {"waitWarningMs", 30000}};
    QVERIFY(runtime.handleEnvelope(signedEnvelope("app-policy", "app-policy-nonce",
            "app.install", basePayload, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("app-policy");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("APPROVAL_POLICY_REQUIRED"));

    QJsonObject mismatchPayload = basePayload;
    mismatchPayload.insert("expectedSha256", QString(64, '0'));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("app-hash", "app-hash-nonce",
            "app.install", mismatchPayload, "ASK_EVERY_TIME")));
    runtime.approveTask("app-hash");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("FAILED"), 10000);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PACKAGE_HASH_MISMATCH"));

    QJsonObject signaturePayload = basePayload;
    signaturePayload.insert("requireValidSignature", true);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("app-signature", "app-signature-nonce",
            "app.repair", signaturePayload, "ASK_EVERY_TIME")));
    runtime.approveTask("app-signature");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("FAILED"), 10000);
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PACKAGE_SIGNATURE_REQUIRED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("app-uninstall-invalid",
            "app-uninstall-invalid-nonce", "app.uninstall",
            QJsonObject{{"packageId", "invalid package id!"}, {"waitWarningMs", 30000}},
            "ASK_EVERY_TIME")));
    runtime.approveTask("app-uninstall-invalid");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("VALIDATION_FAILED"));
    QCOMPARE(runtime.activeTaskCount(), 0);
}

void AgentRuntimeTest::authorizesWorkspaceAndRunsReadOnlyFileTools()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir workspace;
    QTemporaryDir outside;
    QVERIFY(workspace.isValid());
    QVERIFY(outside.isValid());
    const QString filePath = QDir(workspace.path()).filePath("sample.txt");
    QFile sample(filePath);
    QVERIFY(sample.open(QIODevice::WriteOnly));
    const QByteArray content("alpha\nmyfolder searchable content\nomega\n");
    QCOMPARE(sample.write(content), content.size());
    sample.close();
    const QString outsidePath = QDir(outside.path()).filePath("outside.txt");
    QFile outsideFile(outsidePath);
    QVERIFY(outsideFile.open(QIODevice::WriteOnly));
    outsideFile.write("not authorized");
    outsideFile.close();

    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("workspace-authorize", "workspace-authorize-nonce",
            "workspace.authorize", QJsonObject{{"path", workspace.path()}, {"label", "test"}})));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));

    AgentRuntime restored;
    restored.configure("device-1", "device-secret");
    QSignalSpy restoredMessages(&restored, &AgentRuntime::sendAgentMessage);
    QVERIFY(restored.handleEnvelope(signedEnvelope("workspace-list", "workspace-list-nonce",
            "workspace.list", QJsonObject())));
    QJsonObject result = restoredMessages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("count").toInt(), 1);
    QCOMPARE(result.value("workspaces").toArray().first().toObject().value("label").toString(),
             QString("test"));

    QVERIFY(restored.handleEnvelope(signedEnvelope("file-list", "file-list-nonce", "file.list",
            QJsonObject{{"path", workspace.path()}, {"maxEntries", 20}})));
    result = restoredMessages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("count").toInt(), 1);
    QCOMPARE(result.value("entries").toArray().first().toObject().value("name").toString(),
             QString("sample.txt"));

    QVERIFY(restored.handleEnvelope(signedEnvelope("file-read", "file-read-nonce", "file.read",
            QJsonObject{{"path", filePath}, {"encoding", "TEXT"}, {"maxBytes", 65536}})));
    result = restoredMessages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("content").toString(), QString::fromUtf8(content));

    QVERIFY(restored.handleEnvelope(signedEnvelope("file-hash", "file-hash-nonce", "file.hash",
            QJsonObject{{"path", filePath}, {"algorithm", "SHA256"}})));
    result = restoredMessages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("sha256").toString(), QString::fromLatin1(
            QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex()));

    QVERIFY(restored.handleEnvelope(signedEnvelope("file-search", "file-search-nonce", "file.search",
            QJsonObject{{"root", workspace.path()}, {"query", "searchable"}, {"mode", "CONTENT"},
                        {"recursive", true}, {"maxResults", 20}, {"maxFiles", 100}, {"maxDepth", 4}})));
    result = restoredMessages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("count").toInt(), 1);
    QCOMPARE(result.value("results").toArray().first().toObject().value("line").toInt(), 2);

    QVERIFY(restored.handleEnvelope(signedEnvelope("file-denied", "file-denied-nonce", "file.read",
            QJsonObject{{"path", outsidePath}, {"encoding", "TEXT"}, {"maxBytes", 1024}})));
    QCOMPARE(restored.lastTaskState(), QString("FAILED"));
    QCOMPARE(restoredMessages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PATH_NOT_AUTHORIZED"));
}

void AgentRuntimeTest::mutatesAuthorizedFilesWithExplicitApprovalAndPreconditions()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);

    auto runApproved = [&](const QString &id, const QString &capability,
                           const QJsonObject &payload,
                           const QString &approval = QStringLiteral("ASK_ONCE")) {
        if (!runtime.handleEnvelope(signedEnvelope(id, id + "-nonce", capability,
                                                   payload, approval))) return false;
        if (runtime.lastTaskState() != "WAITING_APPROVAL") return false;
        runtime.approveTask(id);
        return true;
    };

    QVERIFY(runApproved("mutate-authorize", "workspace.authorize",
                        QJsonObject{{"path", workspace.path()}, {"label", "mutable"}}));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));

    const QString directoryPath = QDir(workspace.path()).filePath("sub");
    QVERIFY(runApproved("mutate-mkdir", "file.mkdir", QJsonObject{{"path", directoryPath}}));
    QVERIFY(QFileInfo(directoryPath).isDir());

    const QString sourcePath = QDir(directoryPath).filePath("source.txt");
    const QByteArray firstContent("first version\n");
    QVERIFY(runApproved("mutate-write-create", "file.write",
                        QJsonObject{{"path", sourcePath}, {"content", QString::fromUtf8(firstContent)},
                                    {"encoding", "TEXT"}, {"overwrite", false}}));
    QFile source(sourcePath);
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(source.readAll(), firstContent);
    source.close();

    QVERIFY(runApproved("mutate-write-no-condition", "file.write",
                        QJsonObject{{"path", sourcePath}, {"content", "unsafe"},
                                    {"encoding", "TEXT"}, {"overwrite", true}}));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PRECONDITION_REQUIRED"));

    const QString firstHash = QString::fromLatin1(
            QCryptographicHash::hash(firstContent, QCryptographicHash::Sha256).toHex());
    const QByteArray secondContent("second version\n");
    QVERIFY(runApproved("mutate-write-replace", "file.write",
                        QJsonObject{{"path", sourcePath}, {"content", QString::fromUtf8(secondContent)},
                                    {"encoding", "TEXT"}, {"overwrite", true},
                                    {"expectedSha256", firstHash}}));
    source.setFileName(sourcePath);
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(source.readAll(), secondContent);
    source.close();

    const QString secondHash = QString::fromLatin1(
            QCryptographicHash::hash(secondContent, QCryptographicHash::Sha256).toHex());
    const QString patch = QStringLiteral(
            "--- a/source.txt\n"
            "+++ b/source.txt\n"
            "@@ -1,1 +1,2 @@\n"
            "-second version\n"
            "+patched version\n"
            "+added line\n");
    QVERIFY(runApproved("mutate-apply-patch", "file.apply_patch",
                        QJsonObject{{"path", sourcePath}, {"patch", patch},
                                    {"expectedSha256", secondHash}}));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QJsonObject patchResult = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(patchResult.value("hunks").toInt(), 1);
    QCOMPARE(patchResult.value("linesAdded").toInt(), 2);
    QCOMPARE(patchResult.value("linesRemoved").toInt(), 1);
    const QByteArray patchedContent("patched version\nadded line\n");
    source.setFileName(sourcePath);
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(source.readAll(), patchedContent);
    source.close();

    const QString patchedHash = QString::fromLatin1(
            QCryptographicHash::hash(patchedContent, QCryptographicHash::Sha256).toHex());
    const QString conflictingPatch = QStringLiteral(
            "@@ -1,1 +1,1 @@\n"
            "-not the current first line\n"
            "+should not be written\n");
    QVERIFY(runApproved("mutate-patch-conflict", "file.apply_patch",
                        QJsonObject{{"path", sourcePath}, {"patch", conflictingPatch},
                                    {"expectedSha256", patchedHash}}));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PATCH_CONFLICT"));
    source.setFileName(sourcePath);
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(source.readAll(), patchedContent);
    source.close();

    const QString copiedPath = QDir(directoryPath).filePath("copied.txt");
    QVERIFY(runApproved("mutate-copy", "file.copy",
                        QJsonObject{{"source", sourcePath}, {"destination", copiedPath},
                                    {"overwrite", false}}));
    QVERIFY(QFileInfo::exists(copiedPath));

    const QString movedPath = QDir(directoryPath).filePath("moved.txt");
    QVERIFY(runApproved("mutate-move", "file.move",
                        QJsonObject{{"source", copiedPath}, {"destination", movedPath}}));
    QVERIFY(!QFileInfo::exists(copiedPath));
    QVERIFY(QFileInfo::exists(movedPath));

    QVERIFY(runApproved("mutate-delete-file", "file.delete",
                        QJsonObject{{"path", movedPath}, {"recursive", false}},
                        "ASK_EVERY_TIME"));
    QVERIFY(!QFileInfo::exists(movedPath));

    QVERIFY(runApproved("mutate-protect-root", "file.delete",
                        QJsonObject{{"path", workspace.path()}, {"recursive", true}},
                        "ASK_EVERY_TIME"));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PROTECTED_PATH"));

    QVERIFY(runApproved("mutate-delete-directory", "file.delete",
                        QJsonObject{{"path", directoryPath}, {"recursive", true}},
                        "ASK_EVERY_TIME"));
    QVERIFY(!QFileInfo::exists(directoryPath));

    QVERIFY(runApproved("mutate-revoke", "workspace.revoke",
                        QJsonObject{{"path", workspace.path()}}));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("mutate-after-revoke", "mutate-after-revoke-nonce",
            "file.list", QJsonObject{{"path", workspace.path()}, {"maxEntries", 20}})));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PATH_NOT_AUTHORIZED"));
}

void AgentRuntimeTest::locksAuthorizedWorkspaceMutationsUntilReleased()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);

    auto runApproved = [&](const QString &id, const QString &capability,
                           const QJsonObject &payload) {
        if (!runtime.handleEnvelope(signedEnvelope(id, id + "-nonce", capability,
                                                   payload, "ASK_ONCE"))) return false;
        if (runtime.lastTaskState() != "WAITING_APPROVAL") return false;
        runtime.approveTask(id);
        return true;
    };

    QVERIFY(runApproved("lock-authorize", "workspace.authorize",
                        QJsonObject{{"path", workspace.path()}, {"label", "locked"}}));
    QVERIFY(runApproved("lock-acquire", "workspace.lock.acquire",
                        QJsonObject{{"paths", QJsonArray{workspace.path()}},
                                    {"ttlSeconds", 300}}));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    const QJsonObject lock = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    const QString lockId = lock.value("lockId").toString();
    QVERIFY(!lockId.isEmpty());
    QCOMPARE(lock.value("paths").toArray().size(), 1);

    const QString blockedPath = QDir(workspace.path()).filePath("blocked");
    QVERIFY(runApproved("lock-blocked-mkdir", "file.mkdir",
                        QJsonObject{{"path", blockedPath}}));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("WORKSPACE_LOCKED"));
    QVERIFY(!QFileInfo::exists(blockedPath));

    QVERIFY(runApproved("lock-second-acquire", "workspace.lock.acquire",
                        QJsonObject{{"paths", QJsonArray{workspace.path()}},
                                    {"ttlSeconds", 300}}));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("WORKSPACE_LOCKED"));

    const QString allowedPath = QDir(workspace.path()).filePath("allowed");
    QVERIFY(runApproved("lock-allowed-mkdir", "file.mkdir",
                        QJsonObject{{"path", allowedPath}, {"workspaceLockId", lockId}}));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QVERIFY(QFileInfo(allowedPath).isDir());

    QVERIFY(runtime.handleEnvelope(signedEnvelope("lock-list", "lock-list-nonce",
            "workspace.lock.list", QJsonObject())));
    QJsonObject result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("count").toInt(), 1);
    QCOMPARE(result.value("locks").toArray().first().toObject().value("lockId").toString(), lockId);

    QVERIFY(runApproved("lock-revoke-blocked", "workspace.revoke",
                        QJsonObject{{"path", workspace.path()}}));
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("WORKSPACE_LOCKED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("lock-release", "lock-release-nonce",
            "workspace.lock.release", QJsonObject{{"lockId", lockId}})));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("lock-list-empty", "lock-list-empty-nonce",
            "workspace.lock.list", QJsonObject())));
    result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("count").toInt(), 0);

    const QString afterReleasePath = QDir(workspace.path()).filePath("after-release");
    QVERIFY(runApproved("lock-after-release", "file.mkdir",
                        QJsonObject{{"path", afterReleasePath}}));
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QVERIFY(QFileInfo(afterReleasePath).isDir());
}

void AgentRuntimeTest::readsGitStatusDiffAndLogFromAuthorizedRepository()
{
    QStandardPaths::setTestModeEnabled(true);
    QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                  .filePath("agent-runtime-v2.json"));
    QTemporaryDir repository;
    QVERIFY(repository.isValid());

    auto runGit = [&](const QStringList &arguments) {
        QProcess process;
        process.setWorkingDirectory(repository.path());
        process.start("git", arguments);
        if (!process.waitForStarted(5000) || !process.waitForFinished(10000)) return false;
        return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    };
    QVERIFY(runGit({"init", "-b", "main"}));
    QVERIFY(runGit({"config", "user.name", "MyFolder Test"}));
    QVERIFY(runGit({"config", "user.email", "test@myfolder.local"}));
    const QString trackedPath = QDir(repository.path()).filePath("tracked.txt");
    QFile tracked(trackedPath);
    QVERIFY(tracked.open(QIODevice::WriteOnly));
    QCOMPARE(tracked.write("first\n"), qint64(6));
    tracked.close();
    QVERIFY(runGit({"add", "--", "tracked.txt"}));
    QVERIFY(runGit({"commit", "-m", "initial commit"}));
    QVERIFY(tracked.open(QIODevice::WriteOnly | QIODevice::Append));
    QCOMPARE(tracked.write("second\n"), qint64(7));
    tracked.close();

    AgentRuntime runtime;
    runtime.configure("device-1", "device-secret");
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("git-authorize", "git-authorize-nonce",
            "workspace.authorize", QJsonObject{{"path", repository.path()}, {"label", "git"}},
            "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("git-authorize");
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("git-status", "git-status-nonce", "git.status",
            QJsonObject{{"repository", repository.path()}, {"includeUntracked", true},
                        {"maxEntries", 20}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    QJsonObject result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("branch").toString(), QString("main"));
    QCOMPARE(result.value("count").toInt(), 1);
    QCOMPARE(result.value("entries").toArray().first().toObject().value("path").toString(),
             QString("tracked.txt"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("git-diff", "git-diff-nonce", "git.diff",
            QJsonObject{{"repository", repository.path()}, {"staged", false},
                        {"paths", QJsonArray{"tracked.txt"}}, {"contextLines", 3},
                        {"maxOutputBytes", 65536}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QVERIFY(result.value("diff").toString().contains("+second"));
    QCOMPARE(result.value("staged").toBool(), false);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("git-log", "git-log-nonce", "git.log",
            QJsonObject{{"repository", repository.path()}, {"maxCount", 10}})));
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("count").toInt(), 1);
    QCOMPARE(result.value("commits").toArray().first().toObject().value("subject").toString(),
             QString("initial commit"));
    const QString initialHead = result.value("commits").toArray().first().toObject()
            .value("hash").toString();
    QCOMPARE(initialHead.size(), 40);

    QVERIFY(runtime.handleEnvelope(signedEnvelope("git-lock", "git-lock-nonce",
            "workspace.lock.acquire",
            QJsonObject{{"paths", QJsonArray{repository.path()}}, {"ttlSeconds", 300}},
            "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("git-lock");
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    const QString lockId = result.value("lockId").toString();
    QVERIFY(!lockId.isEmpty());

    QVERIFY(runtime.handleEnvelope(signedEnvelope("git-branch", "git-branch-nonce",
            "git.branch.create",
            QJsonObject{{"repository", repository.path()}, {"branch", "feature/agent"},
                        {"expectedHead", initialHead}, {"workspaceLockId", lockId}},
            "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("git-branch");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    QVERIFY(runGit({"show-ref", "--verify", "refs/heads/feature/agent"}));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("git-commit-stale", "git-commit-stale-nonce",
            "git.commit",
            QJsonObject{{"repository", repository.path()}, {"message", "must not commit"},
                        {"paths", QJsonArray{"tracked.txt"}},
                        {"expectedHead", QString(40, '0')}, {"workspaceLockId", lockId}},
            "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("git-commit-stale");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(messages.last().at(1).toJsonValue().toObject().value("code").toString(),
             QString("PRECONDITION_FAILED"));

    QVERIFY(runtime.handleEnvelope(signedEnvelope("git-commit", "git-commit-nonce",
            "git.commit",
            QJsonObject{{"repository", repository.path()}, {"message", "agent commit"},
                        {"paths", QJsonArray{"tracked.txt"}},
                        {"expectedHead", initialHead}, {"workspaceLockId", lockId}},
            "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("git-commit");
    QTRY_COMPARE_WITH_TIMEOUT(runtime.lastTaskState(), QString("SUCCEEDED"), 10000);
    result = messages.last().at(1).toJsonValue().toObject().value("data").toObject();
    QCOMPARE(result.value("headBefore").toString(), initialHead);
    QVERIFY(!result.value("headAfter").toString().isEmpty());
    QVERIFY(result.value("headAfter").toString() != initialHead);
    QVERIFY(runGit({"diff", "--quiet", "HEAD", "--", "tracked.txt"}));
}

void AgentRuntimeTest::routesDesktopObservationAndRejectsUnavailableOrUnapprovedActivation()
{
    AgentRuntime runtime;
    runtime.clearCredentials();
    runtime.configure("device-1", "device-secret");
    QSignalSpy requests(&runtime, &AgentRuntime::desktopActionRequested);
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    auto lastCode = [&] { return messages.last().at(1).toJsonValue().toObject().value("code").toString(); };
    QVERIFY(runtime.handleEnvelope(signedEnvelope("windows-invalid", "windows-invalid-nonce",
        "desktop.list_windows", {{"limit", 1.5}})));
    QCOMPARE(lastCode(), QString("VALIDATION_FAILED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("windows-offline", "windows-offline-nonce",
        "desktop.list_windows", {})));
#ifdef Q_OS_WIN
    QCOMPARE(lastCode(), QString("DESKTOP_CAPABILITY_UNAVAILABLE"));
    QCOMPARE(requests.count(), 0);
    runtime.setDesktopSessionStatus({{"state", "ONLINE"},
        {"capabilities", QJsonArray{"desktop.list_displays", "desktop.capture_display", "desktop.list_windows", "desktop.activate_window",
                                     "desktop.set_window_state", "desktop.click_window", "desktop.mouse_action",
                                     "desktop.type_text", "desktop.press_key"}}});
    const auto listEnvelope = signedEnvelope("windows-list", "windows-list-nonce", "desktop.list_windows", {{"limit", 12}});
    QVERIFY(runtime.handleEnvelope(listEnvelope));
    QCOMPARE(requests.count(), 1);
    QCOMPARE(requests.first().at(1).toString(), QString("desktop.list_windows"));
    QCOMPARE(runtime.lastTaskState(), QString("RUNNING"));
    runtime.completeDesktopAction("windows-list", true, "OK", "observed", {{"windows", QJsonArray{}}});
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    QVERIFY(runtime.handleEnvelope(listEnvelope));
    QCOMPARE(requests.count(), 1);
    const QJsonObject target{{"windowId", "12345678-1234-1234-1234-123456789abc"}};
    QVERIFY(runtime.handleEnvelope(signedEnvelope("window-unapproved", "window-unapproved-nonce", "desktop.activate_window", target)));
    QCOMPARE(lastCode(), QString("APPROVAL_POLICY_REQUIRED"));
    QCOMPARE(requests.count(), 1);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("window-approved", "window-approved-nonce", "desktop.activate_window", target, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("window-approved");
    QCOMPARE(requests.count(), 2);
    runtime.completeDesktopAction("window-approved", false, "WINDOW_ACTIVATION_DENIED", "Windows refused foreground");
    QCOMPARE(runtime.lastTaskState(), QString("FAILED"));
    QCOMPARE(lastCode(), QString("WINDOW_ACTIVATION_DENIED"));
    QCOMPARE(runtime.activeTaskCount(), 0);
    const QJsonObject stateTarget{{"windowId", "12345678-1234-1234-1234-123456789abc"},
                                  {"state", "MINIMIZE"}};
    QVERIFY(runtime.handleEnvelope(signedEnvelope("state-unapproved", "state-unapproved-nonce",
        "desktop.set_window_state", stateTarget)));
    QCOMPARE(lastCode(), QString("APPROVAL_POLICY_REQUIRED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("state-approved", "state-approved-nonce",
        "desktop.set_window_state", stateTarget, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("state-approved");
    QCOMPARE(requests.count(), 3);
    QCOMPARE(requests.last().at(1).toString(), QString("desktop.set_window_state"));
    runtime.completeDesktopAction("state-approved", true, "OK", "minimized", {{"state", "MINIMIZE"}});
    QCOMPARE(runtime.lastTaskState(), QString("SUCCEEDED"));
    const QJsonObject captureTarget{{"displayId", "\\\\.\\DISPLAY1"}, {"maxWidth", 960}};
    QVERIFY(runtime.handleEnvelope(signedEnvelope("capture-unapproved", "capture-unapproved-nonce",
        "desktop.capture_display", captureTarget)));
    QCOMPARE(lastCode(), QString("APPROVAL_POLICY_REQUIRED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("capture-approved", "capture-approved-nonce",
        "desktop.capture_display", captureTarget, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("capture-approved");
    QCOMPARE(requests.count(), 4);
    QCOMPARE(requests.last().at(1).toString(), QString("desktop.capture_display"));
    runtime.completeDesktopAction("capture-approved", false, "DISPLAY_CHANGED", "display changed");
    QCOMPARE(lastCode(), QString("DISPLAY_CHANGED"));
    const QJsonObject clickTarget{{"windowId", "12345678-1234-1234-1234-123456789abc"},
                                  {"x", 10}, {"y", 20}};
    QVERIFY(runtime.handleEnvelope(signedEnvelope("click-unapproved", "click-unapproved-nonce",
        "desktop.click_window", clickTarget)));
    QCOMPARE(lastCode(), QString("APPROVAL_POLICY_REQUIRED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("click-approved", "click-approved-nonce",
        "desktop.click_window", clickTarget, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("click-approved");
    QCOMPARE(requests.last().at(1).toString(), QString("desktop.click_window"));
    runtime.completeDesktopAction("click-approved", false, "WINDOW_NOT_FOREGROUND", "not foreground");
    QCOMPARE(lastCode(), QString("WINDOW_NOT_FOREGROUND"));
    const QJsonObject mouseTarget{{"windowId", "12345678-1234-1234-1234-123456789abc"},
                                  {"kind", "SCROLL"}, {"x", 10}, {"y", 20}, {"steps", -1}};
    QVERIFY(runtime.handleEnvelope(signedEnvelope("mouse-unapproved", "mouse-unapproved-nonce",
        "desktop.mouse_action", mouseTarget)));
    QCOMPARE(lastCode(), QString("APPROVAL_POLICY_REQUIRED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("mouse-approved", "mouse-approved-nonce",
        "desktop.mouse_action", mouseTarget, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("mouse-approved");
    QCOMPARE(requests.last().at(1).toString(), QString("desktop.mouse_action"));
    runtime.completeDesktopAction("mouse-approved", false, "CLICK_TARGET_OCCLUDED", "occluded");
    QCOMPARE(lastCode(), QString("CLICK_TARGET_OCCLUDED"));
    const QJsonObject textTarget{{"windowId", "12345678-1234-1234-1234-123456789abc"},
                                 {"text", QStringLiteral("Hello 中文")}};
    QVERIFY(runtime.handleEnvelope(signedEnvelope("text-unapproved", "text-unapproved-nonce",
        "desktop.type_text", textTarget)));
    QCOMPARE(lastCode(), QString("APPROVAL_POLICY_REQUIRED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("text-approved", "text-approved-nonce",
        "desktop.type_text", textTarget, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("text-approved");
    QCOMPARE(requests.last().at(1).toString(), QString("desktop.type_text"));
    runtime.completeDesktopAction("text-approved", false, "WINDOW_FOCUS_UNAVAILABLE", "no focus");
    QCOMPARE(lastCode(), QString("WINDOW_FOCUS_UNAVAILABLE"));
    const QJsonObject keyTarget{{"windowId", "12345678-1234-1234-1234-123456789abc"}, {"key", "ENTER"}};
    QVERIFY(runtime.handleEnvelope(signedEnvelope("key-unapproved", "key-unapproved-nonce",
        "desktop.press_key", keyTarget)));
    QCOMPARE(lastCode(), QString("APPROVAL_POLICY_REQUIRED"));
    QVERIFY(runtime.handleEnvelope(signedEnvelope("key-approved", "key-approved-nonce",
        "desktop.press_key", keyTarget, "ASK_ONCE")));
    QCOMPARE(runtime.lastTaskState(), QString("WAITING_APPROVAL"));
    runtime.approveTask("key-approved");
    QCOMPARE(requests.last().at(1).toString(), QString("desktop.press_key"));
    runtime.completeDesktopAction("key-approved", false, "KEYBOARD_MODIFIER_ACTIVE", "modifier active");
    QCOMPARE(lastCode(), QString("KEYBOARD_MODIFIER_ACTIVE"));
#else
    QCOMPARE(lastCode(), QString("PLATFORM_UNSUPPORTED"));
    QCOMPARE(requests.count(), 0);
#endif
    runtime.setDesktopSessionStatus({{"state", "OFFLINE"}});
    runtime.reportPresence();
    const auto capabilities = messages.last().at(1).toJsonValue().toArray();
    int unavailable = 0;
    for (const auto &value : capabilities) {
        const auto item = value.toObject();
        if (item.value("capability").toString().startsWith("desktop.")
                && item.value("capability") != "desktop.open") {
            QVERIFY(!item.value("available").toBool());
            ++unavailable;
        }
    }
    QCOMPARE(unavailable, 9);
    runtime.clearCredentials();
}

void AgentRuntimeTest::localToolsUseSessionScopeAndNeverReportToRemoteBroker()
{
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir allowed, outside;
    QVERIFY(allowed.isValid() && outside.isValid());
    const auto path = allowed.filePath("README.txt"), other = outside.filePath("private.txt");
    QFile content(path); QVERIFY(content.open(QIODevice::WriteOnly)); content.write("LOCAL-TOOL-PRIVATE-CONTENT"); content.close();
    QFile hidden(other); QVERIFY(hidden.open(QIODevice::WriteOnly)); hidden.write("outside"); hidden.close();
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("device-local", "local-test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    QSignalSpy local(&runtime, &AgentRuntime::localToolEvent), remote(&runtime, &AgentRuntime::sendAgentMessage);
    auto id = [] { return QUuid::createUuid().toString(QUuid::WithoutBraces); };
    const auto readId = id();
    QVERIFY(runtime.submitLocalTool(readId, "file.read", {{"path", path}, {"maxBytes", 1024}, {"encoding", "TEXT"}}, {allowed.path()}, "local-trace"));
    QCOMPARE(local.last()[1].toJsonObject().value("state").toString(), QString("SUCCEEDED"));
    QCOMPARE(local.last()[1].toJsonObject().value("data").toObject().value("content").toString(), QString("LOCAL-TOOL-PRIVATE-CONTENT"));
    QCOMPARE(remote.count(), 0);
    QVERIFY(!runtime.submitLocalTool(readId, "file.read", {{"path", path}}, {allowed.path()}, "local-trace"));
    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
    QVERIFY(runtime.submitLocalTool(id(), "file.read", {{"path", other}}, {allowed.path()}, "local-trace"));
    QCOMPARE(local.last()[1].toJsonObject().value("state").toString(), QString("FAILED"));
    QCOMPARE(remote.count(), 0);
    const auto approval = id();
    QVERIFY(runtime.submitLocalTool(approval, "file.read", {{"path", path}}, {allowed.path()}, "local-trace", 30000, true));
    QCOMPARE(local.last()[1].toJsonObject().value("state").toString(), QString("WAITING_APPROVAL"));
    runtime.approveTask(approval);
    QCOMPARE(local.last()[1].toJsonObject().value("state").toString(), QString("SUCCEEDED"));
    QFile state(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath("agent-runtime-v2.json"));
    QVERIFY(state.open(QIODevice::ReadOnly)); const auto bytes = state.readAll();
    QVERIFY(!bytes.contains("LOCAL-TOOL-PRIVATE-CONTENT")); QVERIFY(!bytes.contains(readId.toUtf8()));
    runtime.clearCredentials();
    QCOMPARE(remote.count(), 0);
}

void AgentRuntimeTest::isolatesWorkspaceTrustAcrossServerAndCredentialChanges()
{
    QStandardPaths::setTestModeEnabled(true); QTemporaryDir root; QVERIFY(root.isValid());
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configureForServer("https://server-a", "device-1", "device-secret");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("realm-authorize", "realm-authorize-nonce", "workspace.authorize", {{"path", root.path()}})));
    QSignalSpy messages(&runtime, &AgentRuntime::sendAgentMessage);
    runtime.configureForServer("https://server-a", "device-1", "device-secret");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("realm-list1", "realm-list1-nonce", "workspace.list", {})));
    QCOMPARE(messages.last()[1].toJsonValue().toObject().value("data").toObject().value("count").toInt(), 1);
    runtime.configureForServer("https://server-b", "device-1", "device-secret");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("realm-list2", "realm-list2-nonce", "workspace.list", {})));
    QCOMPARE(messages.last()[1].toJsonValue().toObject().value("data").toObject().value("count").toInt(), 0);
    QVERIFY(runtime.handleEnvelope(signedEnvelope("realm-authorize2", "realm-authorize2-nonce", "workspace.authorize", {{"path", root.path()}})));
    runtime.configureForServer("https://server-b", "device-1", "rotated-token");
    // Return to old token in the same realm: neither trust nor cached finals may resurrect.
    runtime.configureForServer("https://server-b", "device-1", "device-secret");
    QVERIFY(runtime.handleEnvelope(signedEnvelope("realm-list3", "realm-list3-nonce", "workspace.list", {})));
    QCOMPARE(messages.last()[1].toJsonValue().toObject().value("data").toObject().value("count").toInt(), 0);
    runtime.clearCredentials();
}

QTEST_GUILESS_MAIN(AgentRuntimeTest)
#include "agentruntime_test.moc"
