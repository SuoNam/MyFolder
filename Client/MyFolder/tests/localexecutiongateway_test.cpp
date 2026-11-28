#include <QtTest>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QFile>
#include <QSignalSpy>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QDir>
#include <QUuid>
#include "../libs/ai/localexecutiongateway.h"

class LocalExecutionGatewayTest : public QObject {
    Q_OBJECT
private slots:
    void readsMetadataAndRejectsEscapesSecretsAndUnknownTools();
    void programExecutionStillRequiresFullAccess();
    void healthProbeRunsDiagnosticWithoutFullAccess();
    void filesOnlySoftwareCannotStartPrograms();
    void healthFileChecksDoNotHaveTheLegacyToolCountCap();
    void checksRegisteredFileEvenWithoutDirectory();
    void followsExplicitSharedListingForUnscopedChecks();
    void researchFilesAreReadOnlyAndOnlyRelativeNamesReachWorker();
};
static QJsonObject request(const QString &tool, const QJsonObject &arguments) { return {{"tool", tool}, {"arguments", arguments}, {"reason", "test"}}; }
static void touch(const QString &path, const QByteArray &bytes = "plain text") { QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly)); file.write(bytes); }
void LocalExecutionGatewayTest::readsMetadataAndRejectsEscapesSecretsAndUnknownTools() {
    QStandardPaths::setTestModeEnabled(true); QTemporaryDir fixture; QVERIFY(fixture.isValid());
    touch(fixture.filePath("README.txt")); touch(fixture.filePath("password.txt")); touch(fixture.filePath("binary.dat"), QByteArray("\0\1\2", 3));
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("local-gateway-test", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime); QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult), remote(&runtime, &AgentRuntime::sendAgentMessage);
    QString error; QVERIFY2(gateway.begin("job-A", {{"name", "Test"}}, fixture.path(), false, &error), qPrintable(error));
    gateway.dispatch("job-A", "list", request("list_files", {{"relativePath", ""}}));
    QVERIFY(results.last()[2].toJsonObject().value("ok").toBool());
    const auto entries = results.last()[2].toJsonObject().value("data").toObject().value("entries").toArray();
    for (const auto &entry : entries) QVERIFY(entry.toObject().value("name").toString() != "password.txt");
    gateway.dispatch("job-A", "read", request("read_text", {{"relativePath", "README.txt"}}));
    QVERIFY(results.last()[2].toJsonObject().value("ok").toBool());
    QVERIFY(!results.last()[2].toJsonObject().value("taskId").toString().isEmpty());
    gateway.dispatch("job-A", "escape", request("read_text", {{"relativePath", "../outside.txt"}}));
    QVERIFY(!results.last()[2].toJsonObject().value("ok").toBool());
    gateway.dispatch("job-A", "secret", request("read_text", {{"relativePath", "password.txt"}}));
    QCOMPARE(results.last()[2].toJsonObject().value("code").toString(), QString("TOOL_PATH_DENIED"));
    gateway.dispatch("job-A", "unknown", request("delete_files", {}));
    QCOMPARE(results.last()[2].toJsonObject().value("code").toString(), QString("TOOL_UNSUPPORTED"));
    gateway.dispatch("job-A", "binary", request("read_text", {{"relativePath", "binary.dat"}}));
    QCOMPARE(results.last()[2].toJsonObject().value("code").toString(), QString("TEXT_ENCODING_UNSUPPORTED"));
    gateway.end();
    QVERIFY(gateway.begin("job-auto", {{"name", "Test"}}, fixture.path(), true, &error, true));
    gateway.dispatch("job-auto", "auto-list", request("list_files", {{"relativePath", ""}}));
    QVERIFY(results.last()[2].toJsonObject().value("ok").toBool());
    gateway.dispatch("job-auto", "auto-read", request("read_text", {{"relativePath", "README.txt"}}));
    QCOMPARE(results.last()[2].toJsonObject().value("code").toString(), QString("AUTOMATIC_METADATA_ONLY"));
    gateway.dispatch("job-auto", "auto-run", request("run_entry", {{"arguments", QJsonArray()}}));
    QCOMPARE(results.last()[2].toJsonObject().value("code").toString(), QString("AUTOMATIC_METADATA_ONLY"));
    QCOMPARE(remote.count(), 0); gateway.end(); runtime.clearCredentials();
}
void LocalExecutionGatewayTest::programExecutionStillRequiresFullAccess() {
    QStandardPaths::setTestModeEnabled(true); QTemporaryDir fixture; QVERIFY(fixture.isValid());
#ifdef Q_OS_WIN
    const QString source = qEnvironmentVariable("SystemRoot") + "/System32/whoami.exe", target = fixture.filePath("whoami.exe");
#else
    const QString source = "/bin/echo", target = fixture.filePath("echo");
#endif
    QVERIFY(QFile::copy(source, target));
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("local-gateway-run", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime); QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error; const QJsonObject software{{"entryPath", target}};
    QVERIFY(gateway.begin("job-B", software, fixture.path(), false, &error));
    gateway.dispatch("job-B", "not-granted", request("run_entry", {{"arguments", QJsonArray()}}));
    QCOMPARE(results.last()[2].toJsonObject().value("code").toString(), QString("EXECUTION_NOT_GRANTED"));
    QVERIFY(gateway.begin("job-C", software, fixture.path(), true, &error));
    gateway.dispatch("job-C", "standard-denied", request("run_entry", {{"arguments", QJsonArray()}}));
    QCOMPARE(results.last()[2].toJsonObject().value("code").toString(), QString("HARNESS_POLICY_DENIED"));
    runtime.setAuthorityState("FULL_ACCESS", "FULL_ACCESS", "USER", "ACTIVE");
    gateway.dispatch("job-C", "allowed", request("run_entry", {{"arguments", QJsonArray()}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 3, 10000);
    QVERIFY(results.last()[2].toJsonObject().value("ok").toBool());
    QCOMPARE(results.last()[2].toJsonObject().value("actualOsExecutor").toString(), QString("USER"));
    gateway.end(); runtime.clearCredentials();
}
void LocalExecutionGatewayTest::healthProbeRunsDiagnosticWithoutFullAccess() {
    const auto git = QStandardPaths::findExecutable("git");
    if (git.isEmpty() || QFileInfo(git).isSymLink()) QSKIP("Requires a native git executable");
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("local-health-probe", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult), remote(&runtime, &AgentRuntime::sendAgentMessage);
    QString error;
    QVERIFY2(gateway.begin("job-health", {{"name", "Git"}}, {}, true, &error, false, true), qPrintable(error));
    gateway.dispatch("job-health", "unrelated", request("run_program", {{"relativeExecutable", "hostname"}, {"arguments", QJsonArray{}}}));
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("HEALTH_PROGRAM_UNRESOLVED"));
    gateway.dispatch("job-health", "version", request("run_program", {{"relativeExecutable", "git"}, {"arguments", QJsonArray{"version", "--build-options"}}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 2, 12000);
    const auto result = results.last()[2].toJsonObject();
    QVERIFY2(result["ok"].toBool(), qPrintable(result["code"].toString()));
    const auto data = result["data"].toObject();
    QCOMPARE(data["exitCode"].toInt(-1), 0);
    QVERIFY(data["producedOutput"].toBool());
    QVERIFY(!data.contains("stdout")); QCOMPARE(remote.count(), 0);
    gateway.end();
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
#ifdef Q_OS_WIN
    const auto executable = QString("sample-tool.exe");
    const auto original = qEnvironmentVariable("SystemRoot") + "/System32/whoami.exe";
    const auto arguments = QJsonArray{"/?"};
#else
    const auto executable = QString("sample-tool");
    const auto original = QStandardPaths::findExecutable("echo");
    const auto arguments = QJsonArray{"arbitrary", "argument"};
#endif
    QVERIFY(QFile::copy(original, fixture.filePath(executable)));
    QVERIFY(gateway.begin("job-other", {{"name", "Sample Tool"}}, fixture.path(), true, &error, false, true));
    gateway.dispatch("job-other", "inspect-before-run", request("check_files", {{"paths", QJsonArray{executable}}}));
    QVERIFY(results.takeLast()[2].toJsonObject()["ok"].toBool());
    gateway.dispatch("job-other", "run-new-tool", request("run_program", {{"relativeExecutable", executable}, {"arguments", arguments}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 3, 12000);
    QVERIFY2(results.last()[2].toJsonObject()["ok"].toBool(), qPrintable(results.last()[2].toJsonObject()["code"].toString()));
    gateway.end(); runtime.clearCredentials();
}
void LocalExecutionGatewayTest::filesOnlySoftwareCannotStartPrograms() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    touch(fixture.filePath("plugin.json"), "{}");
    touch(fixture.filePath("empty.dat"), "");
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("local-files-probe", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime); QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QVERIFY(gateway.begin("plugin", {{"name", "Fixture Plugin"}, {"candidateKind", "PLUGIN"}}, fixture.path(), true, &error, false, true));
    gateway.dispatch("plugin", "files", request("check_files", {{"paths", QJsonArray{"plugin.json", "missing.dat", "empty.dat", "../escape.dat"}}}));
    const auto files = results.last()[2].toJsonObject()["data"].toObject()["files"].toArray();
    QCOMPARE(files.size(), 3);
    QCOMPARE(files[0].toObject()["state"].toString(), QString("PRESENT"));
    QCOMPARE(files[1].toObject()["state"].toString(), QString("MISSING"));
    QCOMPARE(files[2].toObject()["state"].toString(), QString("EMPTY"));
    gateway.dispatch("plugin", "run-rejected", request("run_program", {{"relativeExecutable", "plugin.json"}, {"arguments", QJsonArray{}}}));
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("HEALTH_FILES_ONLY"));
#ifdef Q_OS_WIN
    gateway.end();
    QByteArray pe(158, '\0');
    pe.replace(0, 2, "MZ"); pe[0x3c] = 64; pe.replace(64, 4, QByteArray("PE\0\0", 4));
    pe[84] = 70; pe[86] = 2; pe[88] = 0x0b; pe[89] = 1; pe[156] = 2; // Windows GUI subsystem.
    touch(fixture.filePath("gui-fixture.exe"), pe);
    QVERIFY(gateway.begin("gui", {{"name", "Fixture GUI"}}, fixture.path(), true, &error, false, true));
    gateway.dispatch("gui", "gui-refused", request("run_program", {{"relativeExecutable", "gui-fixture.exe"}, {"arguments", QJsonArray{}}}));
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("HEALTH_GUI_EXECUTABLE"));
#endif
    gateway.end(); runtime.clearCredentials();
}
void LocalExecutionGatewayTest::healthFileChecksDoNotHaveTheLegacyToolCountCap() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    touch(fixture.filePath("manifest.json"), "{}");
    AgentRuntime runtime;
    runtime.configure("health-no-step-cap", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QVERIFY(gateway.begin("checks", {{"name", "Fixture Plugin"}, {"candidateKind", "PLUGIN"}},
                          fixture.path(), true, &error, false, true));
    for (int i = 1; i <= 20; ++i) {
        gateway.dispatch("checks", QString("check-%1").arg(i), request("check_files", {{"paths", QJsonArray{"manifest.json"}}}));
        QCOMPARE(results.count(), i);
        const auto result = results.last()[2].toJsonObject();
        QVERIFY(result["ok"].toBool());
        QCOMPARE(result["evidenceId"].toString(), QString("e%1").arg(i));
    }
    gateway.dispatch("checks", "still-blocked", request("run_program", {{"relativeExecutable", "manifest.json"}, {"arguments", QJsonArray{}}}));
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("HEALTH_FILES_ONLY"));
    gateway.end();
    runtime.clearCredentials();
}
void LocalExecutionGatewayTest::checksRegisteredFileEvenWithoutDirectory() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto registered = fixture.filePath("manifest.json");
    touch(registered, "{}");
    AgentRuntime runtime; runtime.clearCredentials(); runtime.configure("local-entry-evidence", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime); QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QVERIFY(gateway.begin("registered", {{"name", "Registered App"}, {"entryPath", registered}}, {}, true, &error, false, true));
    const auto proof = gateway.evidence().value("registered-file-facts").toObject();
    QVERIFY(!QJsonDocument(proof).toJson().contains(fixture.path().toUtf8()));
    QCOMPARE(proof.value("data").toObject().value("files").toArray().first().toObject().value("state").toString(), QString("PRESENT"));
    gateway.dispatch("registered", "check", request("check_files", {{"paths", QJsonArray{"not-registered.json"}}}));
    const auto files = results.last()[2].toJsonObject().value("data").toObject().value("files").toArray();
    QCOMPARE(files.size(), 1);
    QCOMPARE(files.first().toObject().value("name").toString(), QString("manifest.json"));
    gateway.end();
    QVERIFY(gateway.begin("absent", {{"name", "App"}}, {}, true, &error, false, true));
    QCOMPARE(gateway.evidence().value("registered-file-facts").toObject().value("code").toString(), QString("HEALTH_NO_RECORDED_PATH"));
    gateway.end();
    QVERIFY(gateway.begin("unavailable", {{"name", "App"}, {"installLocation", fixture.filePath("missing")}}, {}, true, &error, false, true));
    QCOMPARE(gateway.evidence().value("registered-file-facts").toObject().value("code").toString(), QString("HEALTH_DIRECTORY_UNAVAILABLE"));
#ifdef Q_OS_WIN
    gateway.dispatch("unavailable", "shared", request("check_files", {{"scope", "system_native"}, {"paths", QJsonArray{"kernel32.dll"}}}));
    const auto shared = results.last()[2].toJsonObject().value("data").toObject().value("files").toArray();
    QCOMPARE(shared.first().toObject().value("state").toString(), QString("PRESENT"));
    QVERIFY(!shared.first().toObject().value("fileVersion").toString().isEmpty());
    gateway.dispatch("unavailable", "escape", request("check_files", {{"scope", "system_native"}, {"paths", QJsonArray{"../explorer.exe"}}}));
    QVERIFY(results.last()[2].toJsonObject().value("data").toObject().value("files").toArray().isEmpty());
#endif
    gateway.end(); runtime.clearCredentials();
}
void LocalExecutionGatewayTest::followsExplicitSharedListingForUnscopedChecks() {
#ifndef Q_OS_WIN
    QSKIP("Windows shared installation scopes");
#else
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    QVERIFY(QDir(fixture.path()).mkpath("Vendor/runtime/v1"));
    touch(fixture.filePath("Vendor/runtime/core.dat"));
    touch(fixture.filePath("Vendor/runtime/v1/plugin.dat"));
    touch(fixture.filePath("Vendor/outside.dat"));
    const auto oldProgramFiles = qgetenv("ProgramW6432");
    const auto reset = qScopeGuard([&] {
        if (oldProgramFiles.isNull()) qunsetenv("ProgramW6432"); else qputenv("ProgramW6432", oldProgramFiles);
    });
    QVERIFY(qputenv("ProgramW6432", fixture.path().toUtf8()));
    AgentRuntime runtime; runtime.configure("shared-scope-test", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime); QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QVERIFY(gateway.begin("shared", {{"name", "Runtime"}}, {}, true, &error, false, true));
    gateway.dispatch("shared", "list", request("list_files", {{"scope", "program_files"}, {"relativePath", "Vendor/runtime"}}));
    QTRY_VERIFY(!results.isEmpty());
    QVERIFY(results.last()[2].toJsonObject().value("ok").toBool());
    gateway.dispatch("shared", "files", request("check_files", {{"paths", QJsonArray{
        "core.dat", "Vendor/runtime/v1/plugin.dat", "speculative.dat", "../outside.dat"}}}));
    const auto check = results.last()[2].toJsonObject();
    QCOMPARE(check["request"].toObject()["arguments"].toObject()["scope"].toString(), QString("program_files"));
    const auto files = check["data"].toObject()["files"].toArray();
    QCOMPARE(files.size(), 3);
    QCOMPARE(files.at(0).toObject()["state"].toString(), QString("PRESENT"));
    QVERIFY(files.at(0).toObject()["previouslyObserved"].toBool());
    QCOMPARE(files.at(1).toObject()["state"].toString(), QString("PRESENT"));
    QCOMPARE(files.at(2).toObject()["state"].toString(), QString("MISSING"));
    QVERIFY(!files.at(2).toObject()["previouslyObserved"].toBool());
    gateway.dispatch("shared", "explicit", request("check_files", {{"scope", "software"}, {"paths", QJsonArray{"core.dat"}}}));
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("HEALTH_NO_RECORDED_PATH"));
    gateway.end(); runtime.clearCredentials();
#endif
}
void LocalExecutionGatewayTest::researchFilesAreReadOnlyAndOnlyRelativeNamesReachWorker() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    QVERIFY(QDir(fixture.path()).mkpath("Vendor/App"));
    const auto app = fixture.filePath("Vendor/App/app.exe");
    touch(app);
    touch(fixture.filePath("Vendor/App/password.txt"));
    AgentRuntime runtime;
    runtime.configure("research-scope-test", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime); QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QString scope = "software", prefix;
#ifdef Q_OS_WIN
    const auto old = qgetenv("ProgramW6432");
    const auto reset = qScopeGuard([&] {
        if (old.isNull()) qunsetenv("ProgramW6432"); else qputenv("ProgramW6432", old);
    });
    QVERIFY(qputenv("ProgramW6432", fixture.path().toUtf8()));
    scope = "program_files";
    prefix = "Vendor/App/";
    const QString root;
#else
    const auto root = fixture.filePath("Vendor/App");
#endif
    QVERIFY(gateway.begin("research", {{"name", "Example"}}, root, false, &error, true, false, true));
    QVERIFY(gateway.researchScopes().contains(scope));
    gateway.dispatch("research", "check", request("check_files", {{"scope", scope}, {"paths", QJsonArray{
        prefix + "app.exe", prefix + "missing.exe", prefix + "password.txt", "../app.exe", app}}}));
    const auto result = results.last()[2].toJsonObject();
    QVERIFY(result["ok"].toBool());
    QCOMPARE(result["code"].toString(), QString("RESEARCH_FILES_CHECKED"));
    const auto files = result["data"].toObject()["files"].toArray();
    QCOMPARE(files.size(), 3);
    QCOMPARE(files.at(0).toObject()["state"].toString(), QString("PRESENT"));
    QCOMPARE(files.at(1).toObject()["state"].toString(), QString("NOT_VERIFIED"));
    QCOMPARE(files.at(2).toObject()["state"].toString(), QString("NOT_VERIFIED"));
    QVERIFY(!result.contains("localVerifiedPaths"));
    QVERIFY(!QJsonDocument(result["data"].toObject()).toJson().contains(app.toUtf8()));
    const auto proof = gateway.evidence()["e1"].toObject()["localVerifiedPaths"].toArray();
    QCOMPARE(proof, QJsonArray{QFileInfo(app).canonicalFilePath()});
    gateway.dispatch("research", "deny", request("run_program", {{"relativeExecutable", prefix + "app.exe"}, {"arguments", QJsonArray{}}}));
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("AUTOMATIC_METADATA_ONLY"));
    gateway.end(); runtime.clearCredentials();
}
QTEST_GUILESS_MAIN(LocalExecutionGatewayTest)
#include "localexecutiongateway_test.moc"
