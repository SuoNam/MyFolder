#include <QtTest>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QFile>
#include <QSignalSpy>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QDir>
#include <QSet>
#include <QUuid>
#include "../libs/ai/localexecutiongateway.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif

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
    void researchReadsOnlySelectedManifestFields();
    void researchReadsXmlMetadataWithoutDtd();
    void researchScopeUsesConfiguredRootsAndExclusions();
    void researchFindsNestedComponentsByNameAndSuffix();
    void researchPaginationKeepsSnapshotsWithinQueryAndJob();
    void researchFindRespectsExecutionAndPathBoundaries();
    void researchFindDoesNotFollowDirectoryLinks();
    void researchCheckCollectsBinaryMetadataWithoutRunning();
};
static QJsonObject request(const QString &tool, const QJsonObject &arguments) { return {{"tool", tool}, {"arguments", arguments}, {"reason", "test"}}; }
static void touch(const QString &path, const QByteArray &bytes = "plain text") { QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly)); file.write(bytes); }
void LocalExecutionGatewayTest::researchReadsOnlySelectedManifestFields() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    QVERIFY(QDir(fixture.path()).mkpath("envs/cv/conda-meta"));
    touch(fixture.filePath("envs/cv/conda-meta/opencv.json"),
          R"({"name":"opencv","version":"4.9.0","build":"py311_cuda","url":"https://private.example/path","token":"private-fixture"})");
    touch(fixture.filePath("package.json"),
          R"({"name":"@vendor/example","version":"1.2.3","scripts":{"prepare":"private-fixture"},"dependencies":{"vision-core":"^2.1.0","do-not-export":"https://private.example/package"},"optionalDependencies":{"gpu-backend":"3.2.0"}})");
    touch(fixture.filePath("envs/cv/module-profile.json"),
          R"({"name":"vision-module","version":"2.3.4","id":"vision","architecture":"x64","token":"do-not-export-token","config":{"password":"do-not-export-password"},"path":"C:\\private\\models","scripts":{"setup":"do-not-export-script"}})");
    touch(fixture.filePath("secrets.json"), R"({"name":"source","version":"1"})");
    touch(fixture.filePath("plain.txt"), R"({"name":"text","version":"1"})");
    touch(fixture.filePath("envs/cv/conda-meta/invalid.json"), R"({"name":"C:\\private","version":"1"})");
    AgentRuntime runtime; runtime.clearCredentials();
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QVERIFY2(gateway.begin("manifest-job", {{"name", "Example"}}, fixture.path(), false, &error, true, false, true), qPrintable(error));
    const auto read = [&](const QString &correlation, const QString &path) {
        gateway.dispatch("manifest-job", correlation, request("read_metadata", {{"relativePath", path}}));
        return results.last()[2].toJsonObject();
    };
    const auto conda = read("conda", "envs/cv/conda-meta/opencv.json");
    QCOMPARE(conda.value("code").toString(), QString("RESEARCH_METADATA_READ"));
    QCOMPARE(conda.value("data").toObject().value("name").toString(), QString("opencv"));
    QCOMPARE(conda.value("data").toObject().value("build").toString(), QString("py311_cuda"));
    const auto npm = read("npm", "package.json");
    const auto npmData = npm.value("data").toObject();
    QCOMPARE(npmData.value("name").toString(), QString("@vendor/example"));
    const auto dependencies = npmData.value("declaredDependencies").toArray();
    QCOMPARE(dependencies.size(), 2);
    QJsonObject dependencyByName;
    for (const auto &value : dependencies)
        dependencyByName.insert(value.toObject().value("name").toString(), value);
    QCOMPARE(dependencyByName.value("vision-core").toObject().value("requirement").toString(), QString("^2.1.0"));
    QVERIFY(dependencyByName.value("gpu-backend").toObject().value("optional").toBool());
    QVERIFY(!dependencyByName.contains("do-not-export"));
    gateway.dispatch("manifest-job", "profile", request("read_metadata", {
        {"scope", "software"}, {"relativePath", "envs/cv/module-profile.json"}}));
    const auto profile = results.last()[2].toJsonObject();
    QVERIFY(profile.value("ok").toBool());
    const auto fields = profile.value("data").toObject();
    QCOMPARE(fields.value("name").toString(), QString("vision-module"));
    QCOMPARE(fields.value("version").toString(), QString("2.3.4"));
    for (const auto &field : {"token", "config", "path", "scripts"})
        QVERIFY2(!fields.contains(field), field);
    QVERIFY(!QJsonDocument(profile).toJson().contains("do-not-export"));
    QVERIFY(!QJsonDocument(profile).toJson().contains(fixture.path().toUtf8()));
    QVERIFY(!QJsonDocument(conda).toJson().contains("private"));
    QVERIFY(!QJsonDocument(npm).toJson().contains("private"));
    QVERIFY(!read("secrets", "secrets.json").value("ok").toBool());
    QVERIFY(!read("unsupported-format", "plain.txt").value("ok").toBool());
    gateway.dispatch("manifest-job", "unknown-scope", request("read_metadata", {
        {"scope", "unknown"}, {"relativePath", "package.json"}}));
    QVERIFY(!results.last()[2].toJsonObject().value("ok").toBool());
    QCOMPARE(read("escape", "envs/../package.json").value("code").toString(), QString("TOOL_PATH_DENIED"));
    QCOMPARE(read("invalid", "envs/cv/conda-meta/invalid.json").value("code").toString(), QString("RESEARCH_METADATA_INVALID"));
    gateway.end();
}
void LocalExecutionGatewayTest::researchReadsXmlMetadataWithoutDtd() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    touch(fixture.filePath("product.xml"),
          R"(<product name="vision-module" version="2.3.4" path="C:/private/models"><script>do-not-export-script</script><password>do-not-export-password</password></product>)");
    touch(fixture.filePath("product-with-dtd.xml"),
          R"(<?xml version="1.0"?><!DOCTYPE product><product name="vision-module" version="2.3.4"/>)");
    AgentRuntime runtime; runtime.clearCredentials();
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QVERIFY2(gateway.begin("xml-job", {{"name", "Example"}}, fixture.path(), false, &error, true, false, true), qPrintable(error));
    gateway.dispatch("xml-job", "xml", request("read_metadata", {{"relativePath", "product.xml"}}));
    QCOMPARE(results.count(), 1);
    const auto result = results.last()[2].toJsonObject();
    QVERIFY2(result["ok"].toBool(), qPrintable(result["message"].toString()));
    const auto data = result["data"].toObject();
    QCOMPARE(data["name"].toString(), QString("vision-module"));
    QCOMPARE(data["version"].toString(), QString("2.3.4"));
    QVERIFY(!data.contains("path"));
    QVERIFY(!QJsonDocument(result).toJson().contains("do-not-export"));
    gateway.dispatch("xml-job", "xml-dtd", request("read_metadata", {{"relativePath", "product-with-dtd.xml"}}));
    QCOMPARE(results.count(), 2);
    QVERIFY(!results.last()[2].toJsonObject()["ok"].toBool());
    gateway.end();
}
void LocalExecutionGatewayTest::researchScopeUsesConfiguredRootsAndExclusions() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    QVERIFY(QDir(fixture.path()).mkpath("software"));
    QVERIFY(QDir(fixture.path()).mkpath("extra/excluded"));
    touch(fixture.filePath("extra/features.json"), R"({"name":"features","version":"1.0"})");
    touch(fixture.filePath("extra/excluded/features.json"), R"({"name":"excluded-module","version":"9.0"})");
    AgentRuntime runtime; runtime.clearCredentials();
    runtime.configure("configured-scope-test", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    const QJsonObject configuration{{"roots", QJsonArray{fixture.filePath("extra")}},
        {"exclusions", QJsonArray{fixture.filePath("extra/excluded")}}};
    QVERIFY2(gateway.begin("custom-scope-job", {{"name", "Example"}}, fixture.filePath("software"),
                           false, &error, true, false, true, configuration), qPrintable(error));
    QVERIFY(gateway.researchScopes().contains("scan_1"));
    QVERIFY(!gateway.researchScopes().contains(fixture.filePath("extra")));

    gateway.dispatch("custom-scope-job", "scan", request("list_files", {
        {"scope", "scan_1"}, {"relativePath", "."}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 1, 5000);
    const auto listed = results.last()[2].toJsonObject();
    QVERIFY2(listed["ok"].toBool(), qPrintable(listed["message"].toString()));
    const auto entries = listed["data"].toObject()["entries"].toArray();
    bool foundManifest = false;
    for (const auto &entry : entries) {
        const auto name = entry.toObject()["name"].toString();
        foundManifest |= name == "features.json";
        QVERIFY(name != "excluded");
    }
    QVERIFY(foundManifest);
    QVERIFY(!QJsonDocument(listed).toJson().contains(fixture.path().toUtf8()));

    gateway.dispatch("custom-scope-job", "read-in-scope", request("read_metadata", {
        {"scope", "scan_1"}, {"relativePath", "features.json"}}));
    QCOMPARE(results.count(), 2);
    const auto manifest = results.last()[2].toJsonObject();
    QVERIFY2(manifest["ok"].toBool(), qPrintable(manifest["message"].toString()));
    QCOMPARE(manifest["data"].toObject()["name"].toString(), QString("features"));

    gateway.dispatch("custom-scope-job", "read-excluded", request("read_metadata", {
        {"scope", "scan_1"}, {"relativePath", "excluded/features.json"}}));
    QCOMPARE(results.count(), 3);
    QVERIFY(!results.last()[2].toJsonObject()["ok"].toBool());
    gateway.dispatch("custom-scope-job", "list-excluded", request("list_files", {
        {"scope", "scan_1"}, {"relativePath", "excluded"}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 4, 5000);
    QVERIFY(!results.last()[2].toJsonObject()["ok"].toBool());
    gateway.end();
    runtime.clearCredentials();
}
void LocalExecutionGatewayTest::researchFindsNestedComponentsByNameAndSuffix() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    QVERIFY(QDir(fixture.path()).mkpath("envs/cv/conda-meta"));
    QVERIFY(QDir(fixture.path()).mkpath("envs/nlp/conda-meta"));
    touch(fixture.filePath("Vision-Component.JSON"), "{}");
    touch(fixture.filePath("envs/cv/conda-meta/vision-component.json"), "{}");
    touch(fixture.filePath("envs/nlp/conda-meta/text-component.json"), "{}");
    touch(fixture.filePath("envs/cv/vision-component.txt"), "{}");
    AgentRuntime runtime;
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QVERIFY2(gateway.begin("find-job", {{"name", "Example"}}, fixture.path(), false, &error, true, false, true), qPrintable(error));

    gateway.dispatch("find-job", "shallow", request("find_files", {
        {"relativePath", "."}, {"name", "VISION-COMPONENT"}, {"suffix", "json"}, {"kind", "FILE"}, {"depth", 0}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 1, 5000);
    const auto shallow = results.last()[2].toJsonObject();
    QCOMPARE(shallow["code"].toString(), QString("RESEARCH_FILES_FOUND"));
    QVERIFY(shallow["ok"].toBool());
    const auto immediate = shallow["data"].toObject()["matches"].toArray();
    QCOMPARE(immediate.size(), 1);
    QCOMPARE(immediate.first().toObject()["relativePath"].toString(), QString("Vision-Component.JSON"));

    gateway.dispatch("find-job", "deep", request("find_files", {
        {"relativePath", "."}, {"name", "component"}, {"suffix", "JSON"}, {"kind", "FILE"}, {"depth", 5}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 2, 5000);
    const auto deep = results.last()[2].toJsonObject();
    QVERIFY(deep["ok"].toBool());
    QVERIFY(deep["data"].toObject()["truncated"].isBool());
    QVERIFY(!deep["data"].toObject()["truncated"].toBool());
    QSet<QString> paths;
    for (const auto &entry : deep["data"].toObject()["matches"].toArray()) {
        QCOMPARE(entry.toObject()["type"].toString(), QString("FILE"));
        paths.insert(entry.toObject()["relativePath"].toString());
    }
    const QSet<QString> expected{"Vision-Component.JSON", "envs/cv/conda-meta/vision-component.json",
        "envs/nlp/conda-meta/text-component.json"};
    QCOMPARE(paths, expected);
    QVERIFY(!QJsonDocument(deep).toJson().contains(fixture.path().toUtf8()));

    gateway.dispatch("find-job", "directory", request("find_files", {
        {"relativePath", "envs"}, {"name", "conda-meta"}, {"kind", "DIRECTORY"}, {"depth", 2}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 3, 5000);
    const auto directories = results.last()[2].toJsonObject();
    QVERIFY(directories["ok"].toBool());
    paths.clear();
    for (const auto &entry : directories["data"].toObject()["matches"].toArray()) {
        QCOMPARE(entry.toObject()["type"].toString(), QString("DIRECTORY"));
        paths.insert(entry.toObject()["relativePath"].toString());
    }
    const QSet<QString> expectedDirectories{"envs/cv/conda-meta", "envs/nlp/conda-meta"};
    QCOMPARE(paths, expectedDirectories);

    gateway.dispatch("find-job", "empty", request("find_files", {
        {"relativePath", "envs"}, {"name", "no-such-component"}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 4, 5000);
    const auto empty = results.last()[2].toJsonObject();
    QCOMPARE(empty["code"].toString(), QString("RESEARCH_FILES_FOUND"));
    QVERIFY(empty["ok"].toBool());
    QVERIFY(empty["data"].toObject()["matches"].toArray().isEmpty());

    QVERIFY(QDir(fixture.path()).mkpath("envs/batch"));
    for (int i = 0; i < 40; ++i)
        touch(fixture.filePath(QString("envs/batch/component-%1.json").arg(i)), "{}");
    gateway.dispatch("find-job", "paged", request("find_files", {
        {"relativePath", "envs/batch"}, {"name", "component"}, {"suffix", "json"}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 5, 5000);
    const auto limited = results.last()[2].toJsonObject()["data"].toObject();
    QVERIFY(!limited["truncated"].toBool());
    QVERIFY(limited["hasMore"].toBool());
    QCOMPARE(limited["total"].toInt(), 40);
    QVERIFY(!limited["matches"].toArray().isEmpty());
    QVERIFY(limited["matches"].toArray().size() < 40);
    gateway.end();
}
void LocalExecutionGatewayTest::researchPaginationKeepsSnapshotsWithinQueryAndJob() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    QVERIFY(QDir(fixture.path()).mkpath("excluded"));
    QSet<QString> expected;
    for (int i = 0; i < 73; ++i) {
        const auto name = QString("component-%1.json").arg(i, 3, 10, QLatin1Char('0'));
        touch(fixture.filePath(name), "{}");
        expected.insert(name);
    }
    touch(fixture.filePath("component-token.json"));
    touch(fixture.filePath(".component-hidden.json"));
    touch(fixture.filePath("excluded/component-private.json"));
    AgentRuntime runtime; runtime.clearCredentials();
    runtime.configure("research-paging-test", "test-token");
    runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    const QJsonObject configuration{{"roots", QJsonArray{fixture.path()}}, {"exclusions", QJsonArray{fixture.filePath("excluded")}}};
    QString error;
    QVERIFY2(gateway.begin("paging", {{"name", "Example"}}, fixture.path(), false, &error, true, false, true, configuration), qPrintable(error));
    QVERIFY(gateway.researchScopes().contains("scan_1"));
    int serial = 0;
    QString previousCursor;
    for (const auto &tool : {QString("list_files"), QString("find_files")}) {
        const bool listing = tool == "list_files";
        QJsonObject arguments{{"scope", "software"}, {"relativePath", "."}};
        if (!listing) {
            arguments.insert("name", "component");
            arguments.insert("suffix", "json");
        }
        auto call = [&](const QJsonObject &args) {
            gateway.dispatch("paging", QString::number(++serial), request(tool, args));
        };
        const auto before = results.count();
        call(arguments);
        QTRY_COMPARE_WITH_TIMEOUT(results.count(), before + 1, 5000);
        auto payload = results.last()[2].toJsonObject()["data"].toObject();
        const auto firstCursor = payload["nextCursor"].toString();
        QVERIFY(payload["hasMore"].toBool());
        QVERIFY(!firstCursor.isEmpty());
        auto wrongScope = arguments;
        wrongScope.insert("scope", "scan_1");
        wrongScope.insert("cursor", firstCursor);
        call(wrongScope);
        QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("RESEARCH_CURSOR_INVALID"));
        if (!listing) {
            auto wrongFilter = arguments;
            wrongFilter.insert("name", "other");
            wrongFilter.insert("cursor", firstCursor);
            call(wrongFilter);
            QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("RESEARCH_CURSOR_INVALID"));
        }
        QSet<QString> actual;
        for (int page = 1; ; ++page) {
            QVERIFY(page <= 10);
            QCOMPARE(payload["page"].toInt(), page);
            QCOMPARE(payload["total"].toInt(), expected.size());
            QVERIFY(!payload["truncated"].toBool());
            const auto rows = payload[listing ? "entries" : "matches"].toArray();
            QCOMPARE(payload["returned"].toInt(), rows.size());
            QVERIFY(!rows.isEmpty());
            for (const auto &row : rows) {
                const auto relative = row.toObject()["relativePath"].toString();
                QVERIFY(expected.contains(relative));
                QVERIFY(!actual.contains(relative));
                actual.insert(relative);
            }
            QVERIFY(!QJsonDocument(payload).toJson().contains(fixture.path().toUtf8()));
            const auto cursor = payload["nextCursor"].toString();
            if (!payload["hasMore"].toBool()) {
                QVERIFY(cursor.isEmpty());
                break;
            }
            QVERIFY(!cursor.isEmpty());
            auto next = arguments;
            next.insert("cursor", cursor);
            const auto count = results.count();
            call(next);
            QCOMPARE(results.count(), count + 1);
            QVERIFY(results.last()[2].toJsonObject()["ok"].toBool());
            payload = results.last()[2].toJsonObject()["data"].toObject();
        }
        QCOMPARE(actual, expected);
        auto replay = arguments;
        replay.insert("cursor", firstCursor);
        call(replay);
        QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("RESEARCH_CURSOR_INVALID"));
        const auto count = results.count();
        call(arguments);
        QTRY_COMPARE_WITH_TIMEOUT(results.count(), count + 1, 5000);
        previousCursor = results.last()[2].toJsonObject()["data"].toObject()["nextCursor"].toString();
    }
    QVERIFY(!previousCursor.isEmpty());
    gateway.end();
    QVERIFY2(gateway.begin("new-job", {{"name", "Example"}}, fixture.path(), false, &error, true, false, true, configuration), qPrintable(error));
    gateway.dispatch("new-job", "next", request("find_files", {
        {"relativePath", "."}, {"name", "component"}, {"suffix", "json"}, {"cursor", previousCursor}}));
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("RESEARCH_CURSOR_INVALID"));
    gateway.end(); runtime.clearCredentials();
}
void LocalExecutionGatewayTest::researchFindRespectsExecutionAndPathBoundaries() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    for (const auto &folder : {"software", "external/allowed", "external/excluded/deeper",
                              "external/secrets/inside", "external/.git", "outside"})
        QVERIFY(QDir(fixture.path()).mkpath(QString::fromLatin1(folder)));
    touch(fixture.filePath("external/allowed/plugin.json"), "{}");
    touch(fixture.filePath("external/excluded/deeper/excluded-plugin.json"), "{}");
    touch(fixture.filePath("external/secrets/inside/private-plugin.json"), "{}");
    touch(fixture.filePath("external/.git/git-plugin.json"), "{}");
    touch(fixture.filePath("outside/escaped-plugin.json"), "{}");
    AgentRuntime runtime; runtime.setAuthorityState("STANDARD", "STANDARD", "USER", "ACTIVE");
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult), remote(&runtime, &AgentRuntime::sendAgentMessage);
    QString error;
    const QJsonObject configuration{{"roots", QJsonArray{fixture.filePath("external")}},
        {"exclusions", QJsonArray{fixture.filePath("external/excluded")}}};
#ifdef Q_OS_WIN
    const auto oldProgramFiles = qgetenv("ProgramW6432");
    const auto reset = qScopeGuard([&] {
        if (oldProgramFiles.isNull()) qunsetenv("ProgramW6432"); else qputenv("ProgramW6432", oldProgramFiles);
    });
    QVERIFY(qputenv("ProgramW6432", fixture.path().toUtf8()));
#endif
    const auto softwareRoot = fixture.filePath("software");
    QVERIFY2(gateway.begin("scoped-find", {{"name", "Example"}}, softwareRoot, false,
        &error, true, false, true, configuration), qPrintable(error));
    QVERIFY(gateway.researchScopes().contains("scan_1"));
    gateway.dispatch("scoped-find", "allowed", request("find_files", {
        {"scope", "scan_1"}, {"relativePath", "."}, {"suffix", "json"}, {"depth", 6}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 1, 5000);
    const auto allowed = results.last()[2].toJsonObject();
    QVERIFY(allowed["ok"].toBool());
    const auto files = allowed["data"].toObject()["matches"].toArray();
    QCOMPARE(files.size(), 1);
    QCOMPARE(files.first().toObject()["relativePath"].toString(), QString("allowed/plugin.json"));
    QVERIFY(!QJsonDocument(allowed).toJson().contains(fixture.path().toUtf8()));

    const QList<QPair<QJsonObject, QString>> invalid{
        {{{"scope", "scan_1"}, {"relativePath", "../outside"}, {"name", "plugin"}}, "TOOL_PATH_DENIED"},
        {{{"scope", "scan_1"}, {"relativePath", "excluded"}, {"name", "plugin"}}, "TOOL_PATH_DENIED"},
        {{{"scope", "scan_2"}, {"relativePath", "."}, {"name", "plugin"}}, "RESEARCH_SCOPE_UNAVAILABLE"},
        {{{"scope", "scan_1"}, {"relativePath", "."}}, "TOOL_REQUEST_INVALID"},
        {{{"scope", "scan_1"}, {"relativePath", "."}, {"name", "plugin"}, {"depth", 13}}, "TOOL_REQUEST_INVALID"},
#ifdef Q_OS_WIN
        {{{"scope", "program_files"}, {"relativePath", "."}, {"name", "plugin"}}, "TOOL_PATH_DENIED"},
#endif
    };
    for (const auto &item : invalid) {
        const auto count = results.count() + 1;
        gateway.dispatch("scoped-find", QString("invalid-%1").arg(count), request("find_files", item.first));
        QTRY_COMPARE_WITH_TIMEOUT(results.count(), count, 5000);
        const auto rejected = results.last()[2].toJsonObject();
        QVERIFY(!rejected["ok"].toBool());
        QCOMPARE(rejected["code"].toString(), item.second);
    }
#ifdef Q_OS_WIN
    const auto expectedCount = results.count() + 1;
    gateway.dispatch("scoped-find", "shared-subtree", request("find_files", {
        {"scope", "program_files"}, {"relativePath", "external"}, {"name", "plugin"}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), expectedCount, 5000);
    const auto shared = results.last()[2].toJsonObject();
    QVERIFY(shared["ok"].toBool());
    const auto sharedFiles = shared["data"].toObject()["matches"].toArray();
    QCOMPARE(sharedFiles.size(), 1);
    QCOMPARE(sharedFiles.first().toObject()["relativePath"].toString(), QString("external/allowed/plugin.json"));
#endif
    const auto prior = results.count();
    gateway.dispatch("scoped-find", "no-run", request("run_program", {
        {"relativeExecutable", "anything.exe"}, {"arguments", QJsonArray{}}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), prior + 1, 5000);
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("AUTOMATIC_METADATA_ONLY"));
    gateway.end();
    QVERIFY2(gateway.begin("manual-find", {{"name", "Example"}}, softwareRoot, false, &error), qPrintable(error));
    gateway.dispatch("manual-find", "research-only", request("find_files", {
        {"relativePath", "."}, {"name", "plugin"}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), prior + 2, 5000);
    QVERIFY(!results.last()[2].toJsonObject()["ok"].toBool());
    QCOMPARE(remote.count(), 0);
    gateway.end();
}
void LocalExecutionGatewayTest::researchFindDoesNotFollowDirectoryLinks() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    QVERIFY(QDir(fixture.path()).mkpath("software"));
    QVERIFY(QDir(fixture.path()).mkpath("outside"));
    const auto link = fixture.filePath("software/alias");
    const auto outside = fixture.filePath("outside");
    touch(QDir(outside).filePath("external-plugin.json"), "{}");
    touch(fixture.filePath("software/local-plugin.json"), "{}");
#ifdef Q_OS_WIN
    const auto wLink = QDir::toNativeSeparators(link);
    const auto wOutside = QDir::toNativeSeparators(outside);
    const auto from = reinterpret_cast<LPCWSTR>(wLink.utf16());
    const auto to = reinterpret_cast<LPCWSTR>(wOutside.utf16());
    if (!CreateSymbolicLinkW(from, to, SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2)
        && !CreateSymbolicLinkW(from, to, SYMBOLIC_LINK_FLAG_DIRECTORY))
        QSKIP("Creating a directory symbolic link requires Windows Developer Mode or the symlink privilege");
    const auto removeLink = qScopeGuard([&] { RemoveDirectoryW(from); });
#else
    if (!QFile::link(outside, link)) QSKIP("Creating a directory symbolic link is unavailable");
    const auto removeLink = qScopeGuard([&] { QFile::remove(link); });
#endif
    AgentRuntime runtime;
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult);
    QString error;
    QVERIFY2(gateway.begin("link-find", {{"name", "Example"}}, fixture.filePath("software"), false,
        &error, true, false, true), qPrintable(error));
    gateway.dispatch("link-find", "no-follow", request("find_files", {
        {"relativePath", "."}, {"name", "plugin"}, {"depth", 4}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 1, 5000);
    const auto found = results.last()[2].toJsonObject();
    QVERIFY(found["ok"].toBool());
    const auto matches = found["data"].toObject()["matches"].toArray();
    QCOMPARE(matches.size(), 1);
    QCOMPARE(matches.first().toObject()["relativePath"].toString(), QString("local-plugin.json"));
    gateway.dispatch("link-find", "no-entry", request("find_files", {
        {"relativePath", "alias"}, {"name", "plugin"}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 2, 5000);
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("TOOL_PATH_DENIED"));
    gateway.end();
}
void LocalExecutionGatewayTest::researchCheckCollectsBinaryMetadataWithoutRunning() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
#ifdef Q_OS_WIN
    const auto source = qEnvironmentVariable("SystemRoot") + "/System32/whoami.exe";
    const QString target("sample.exe");
    const QString format("PE");
#else
    const QString source("/bin/echo");
    const QString target("sample");
    const QString format("ELF");
#endif
    QVERIFY(QFile::copy(source, fixture.filePath(target)));
    AgentRuntime runtime;
    LocalExecutionGateway gateway(&runtime);
    QSignalSpy results(&gateway, &LocalExecutionGateway::toolResult), remote(&runtime, &AgentRuntime::sendAgentMessage);
    QString error;
    QVERIFY2(gateway.begin("metadata-check", {{"name", "Example"}}, fixture.path(), false, &error, true, false, true), qPrintable(error));
    gateway.dispatch("metadata-check", "check", request("check_files", {{"paths", QJsonArray{target}}}));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 1, 5000);
    const auto checked = results.last()[2].toJsonObject();
    QVERIFY(checked["ok"].toBool());
    const auto files = checked["data"].toObject()["files"].toArray();
    QCOMPARE(files.size(), 1);
    const auto observed = files.first().toObject();
    QCOMPARE(observed["relativePath"].toString(), target);
    QCOMPARE(observed["state"].toString(), QString("PRESENT"));
    QCOMPARE(observed["binaryFormat"].toString(), format);
    QVERIFY(observed["size"].toDouble() > 0);
    QVERIFY(!observed["architecture"].toString().isEmpty());
    QVERIFY(!QJsonDocument(checked).toJson().contains(fixture.path().toUtf8()));
    QCOMPARE(remote.count(), 0);
    gateway.end();
}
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
    const auto proof = gateway.evidence("registered").value("registered-file-facts").toObject();
    QVERIFY(!QJsonDocument(proof).toJson().contains(fixture.path().toUtf8()));
    QCOMPARE(proof.value("data").toObject().value("files").toArray().first().toObject().value("state").toString(), QString("PRESENT"));
    gateway.dispatch("registered", "check", request("check_files", {{"paths", QJsonArray{"not-registered.json"}}}));
    const auto files = results.last()[2].toJsonObject().value("data").toObject().value("files").toArray();
    QCOMPARE(files.size(), 1);
    QCOMPARE(files.first().toObject().value("name").toString(), QString("manifest.json"));
    gateway.end();
    QVERIFY(gateway.begin("absent", {{"name", "App"}}, {}, true, &error, false, true));
    QCOMPARE(gateway.evidence("absent").value("registered-file-facts").toObject().value("code").toString(), QString("HEALTH_NO_RECORDED_PATH"));
    gateway.end();
    QVERIFY(gateway.begin("unavailable", {{"name", "App"}, {"installLocation", fixture.filePath("missing")}}, {}, true, &error, false, true));
    QCOMPARE(gateway.evidence("unavailable").value("registered-file-facts").toObject().value("code").toString(), QString("HEALTH_DIRECTORY_UNAVAILABLE"));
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
    touch(fixture.filePath("Vendor/App/features.json"), R"({"name":"features","version":"1.0"})");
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
    const auto proof = gateway.evidence("research")["e1"].toObject()["localVerifiedPaths"].toArray();
    QCOMPARE(proof, QJsonArray{QFileInfo(app).canonicalFilePath()});
    QVERIFY(gateway.evidence("identify-next").isEmpty());
    gateway.dispatch("research", "read-manifest", request("read_metadata", {
        {"scope", scope}, {"relativePath", prefix + "features.json"}}));
    const auto manifest = results.last()[2].toJsonObject();
    QVERIFY(manifest["ok"].toBool());
    QCOMPARE(manifest["data"].toObject()["name"].toString(), QString("features"));
    QVERIFY(!QJsonDocument(manifest).toJson().contains(fixture.path().toUtf8()));
    gateway.dispatch("research", "deny", request("run_program", {{"relativeExecutable", prefix + "app.exe"}, {"arguments", QJsonArray{}}}));
    QCOMPARE(results.last()[2].toJsonObject()["code"].toString(), QString("AUTOMATIC_METADATA_ONLY"));
    gateway.end();
    QVERIFY(gateway.evidence("research").isEmpty());
    QVERIFY(gateway.evidence("identify-next").isEmpty());
    QVERIFY(gateway.evidence(QString()).isEmpty());
    runtime.clearCredentials();
}
QTEST_GUILESS_MAIN(LocalExecutionGatewayTest)
#include "localexecutiongateway_test.moc"
