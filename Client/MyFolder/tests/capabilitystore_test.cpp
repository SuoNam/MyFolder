#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QJsonArray>
#include <QUuid>
#include "../libs/ai/capabilitystore.h"

class CapabilityStoreTest : public QObject {
    Q_OBJECT
private slots:
    void savesSeparateFactsInferenceAndProofReferences();
    void rejectsInventedEvidenceAndSelfDeclaredAvailability();
    void cancellationAndIdentityIsolation();
    void resetsOnceAndLeavesRecoverableBackup();
    void checksEntriesAfterSavingTheCapabilityTable();
    void reusesOnlyTheMatchingSoftwareExploration();
    void savesOnlyLocalResearchProofPaths();
    void savesDeepResearchEvidenceForLaterVerification();
};
static auto flag(bool value = false) { return std::make_shared<std::atomic_bool>(value); }
static QJsonObject context() { return {{"softwareId", "software-A"}, {"jobId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
    {"kind", "EXPLORE"}, {"rootPath", "/example"}, {"model", "mock"}, {"provider", "http://127.0.0.1/v1"},
    {"shareToolOutput", true}, {"softwareFingerprint", CapabilityStore::softwareFingerprint({{"name", "Example"}, {"version", "1"}})}}; }
static QJsonObject analysis() { return {{"softwareId", "software-A"}, {"description", "Example tool"},
    {"identifiedAs", QJsonObject{{"name", "Example"}, {"category", "SOFTWARE"}, {"purpose", "Possible development use"}, {"confidence", "INFERRED"}}},
    {"capabilities", QJsonArray{QJsonObject{{"name", "Version query"}, {"description", "Version information was queried"},
        {"inferredPurpose", "Development"}, {"contains", QJsonArray{"Example 1"}}, {"evidenceIds", QJsonArray{"e1"}}, {"confidence", "EVIDENCED"}, {"availability", "UNKNOWN"}}}},
    {"steps", 1}, {"usage", QJsonObject{{"tokens", 100}}}}; }
static QJsonObject proof() { return {{"e1", QJsonObject{{"taskId", "local-task"}, {"tool", "run_entry"}, {"ok", true}, {"code", "OK"}, {"data", QJsonObject{{"stdout", "Example 1"}}}}}}; }
void CapabilityStoreTest::savesSeparateFactsInferenceAndProofReferences() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid()); const auto path = fixture.filePath("capabilities.sqlite"); const auto ctx = context();
    const auto saved = CapabilityStore::saveAnalysis(path, ctx, analysis(), proof(), flag());
    QVERIFY2(saved.value("ok").toBool(), qPrintable(saved.value("error").toString()));
    QCOMPARE(saved.value("records").toArray().size(), 1); QCOMPARE(saved.value("analyses").toArray().size(), 1);
    const auto row = saved.value("records").toArray()[0].toObject();
    QCOMPARE(row.value("availability").toString(), QString("UNKNOWN"));
    QCOMPARE(row.value("evidenceRefs").toArray()[0].toString(), ctx.value("jobId").toString() + ":e1");
    QCOMPARE(row.value("confidence").toString(), QString("EVIDENCED"));
    QCOMPARE(CapabilityStore::load(path), saved);
    const auto updated = CapabilityStore::updateAvailability(path, row.value("id").toString(), {{"availability", "STALE"}, {"availabilityReason", "SOFTWARE_CHANGED"}});
    QVERIFY(updated.value("ok").toBool()); QCOMPARE(updated.value("records").toArray()[0].toObject().value("availability").toString(), QString("STALE"));
    QVERIFY(updated.value("revision").toInteger() > saved.value("revision").toInteger());
    const auto history = CapabilityStore::history(path, "software-A"); QVERIFY(history.value("ok").toBool());
    QCOMPARE(history.value("rows").toArray().size(), 1);
    const auto previous = history.value("rows").toArray()[0].toObject();
    QCOMPARE(previous.value("reason").toString(), QString("RECHECKED"));
    QCOMPARE(previous.value("record").toObject().value("availability").toString(), QString("UNKNOWN"));
    QVERIFY(CapabilityStore::history(path, "another-software").value("rows").toArray().isEmpty());
}
void CapabilityStoreTest::rejectsInventedEvidenceAndSelfDeclaredAvailability() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid()); const auto path = fixture.filePath("capabilities.sqlite");
    QVERIFY(!CapabilityStore::saveAnalysis(path, context(), analysis(), {}, flag()).value("ok").toBool());
    auto altered = analysis(); auto row = altered.value("capabilities").toArray()[0].toObject(); row.insert("availability", "AVAILABLE"); altered.insert("capabilities", QJsonArray{row});
    QVERIFY(!CapabilityStore::saveAnalysis(path, context(), altered, proof(), flag()).value("ok").toBool());
    auto privateContext = context(); privateContext.insert("shareToolOutput", false);
    QVERIFY(!CapabilityStore::saveAnalysis(path, privateContext, analysis(), proof(), flag()).value("ok").toBool());
    auto credential = context(); credential.insert("apiKey", "must-not-store");
    QVERIFY(!CapabilityStore::saveAnalysis(path, credential, analysis(), proof(), flag()).value("ok").toBool());
    QVERIFY(CapabilityStore::load(path).value("records").toArray().isEmpty());
}
void CapabilityStoreTest::cancellationAndIdentityIsolation() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid()); const auto path = fixture.filePath("A/capabilities.sqlite");
    const auto before = CapabilityStore::saveAnalysis(path, context(), analysis(), proof(), flag()); QVERIFY(before.value("ok").toBool());
    QVERIFY(!CapabilityStore::saveAnalysis(path, context(), analysis(), proof(), flag(true)).value("ok").toBool());
    QCOMPARE(CapabilityStore::load(path), before);
    QVERIFY(CapabilityStore::load(fixture.filePath("B/capabilities.sqlite")).value("records").toArray().isEmpty());
}
void CapabilityStoreTest::resetsOnceAndLeavesRecoverableBackup() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto path = fixture.filePath("capabilities.sqlite");
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QVERIFY(CapabilityStore::saveAnalysis(path, context(), analysis(), proof(), flag()).value("ok").toBool());
    const auto reset = CapabilityStore::resetWithBackup(path, id);
    QVERIFY2(reset.value("ok").toBool(), qPrintable(reset.value("error").toString()));
    QVERIFY(reset.value("records").toArray().isEmpty());
    const auto backup = CapabilityStore::load(fixture.filePath("capabilities-before-" + id + ".sqlite"));
    QCOMPARE(backup.value("records").toArray().size(), 1);
    QVERIFY(CapabilityStore::saveAnalysis(path, context(), analysis(), proof(), flag()).value("ok").toBool());
    QCOMPARE(CapabilityStore::resetWithBackup(path, id).value("records").toArray().size(), 1);
}
void CapabilityStoreTest::checksEntriesAfterSavingTheCapabilityTable() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto path = fixture.filePath("capabilities.sqlite"); const auto ctx = context();
    const auto fingerprint = ctx["softwareFingerprint"].toString();
    const auto initial = CapabilityStore::saveAnalysis(path, ctx, analysis(), proof(), flag());
    QVERIFY(initial["ok"].toBool());
    auto record = [](const QJsonObject &doc) { return doc["records"].toArray().first().toObject(); };
    auto save = [&](const QJsonObject &event) {
        return CapabilityStore::saveProgramAvailability(path, "software-A", fingerprint, {{"e1", event}}, flag());
    };
    QCOMPARE(record(initial)["availability"].toString(), QString("UNKNOWN"));
    const auto crash = save({{"tool", "run_program"}, {"taskId", "local"}, {"code", "PROCESS_CRASHED"}});
    QVERIFY(crash["ok"].toBool()); QCOMPARE(record(crash)["availability"].toString(), QString("UNAVAILABLE"));
    const QJsonObject output{{"exitCode", 0}, {"producedOutput", true}};
    const auto checked = save({{"tool", "run_program"}, {"taskId", "local"}, {"ok", true}, {"data", output}});
    QVERIFY(checked["ok"].toBool()); QCOMPARE(record(checked)["availability"].toString(), QString("AVAILABLE"));
    QCOMPARE(record(checked)["description"], record(initial)["description"]);
    QVERIFY(!record(checked)["checkedAt"].toString().isEmpty());
    const auto forgery = save({{"tool", "list_files"}, {"taskId", "local"}, {"ok", true}, {"data", output}});
    QVERIFY(forgery["ok"].toBool()); QCOMPARE(record(forgery)["availability"].toString(), QString("UNKNOWN"));
    const auto files = save({{"tool", "check_files"}, {"ok", true},
        {"data", QJsonObject{{"files", QJsonArray{QJsonObject{{"state", "PRESENT"}},
                                                QJsonObject{{"state", "MISSING"}, {"previouslyObserved", false}}}}}}});
    QVERIFY(files["ok"].toBool());
    QCOMPARE(record(files)["availability"].toString(), QString("UNKNOWN"));
    QCOMPARE(record(files)["availabilityReason"].toString(), QString("AI_FILES_PRESENT"));
    QCOMPARE(record(files)["healthToolAttempts"].toInt(-1), 1);
    QCOMPARE(record(files)["healthToolResults"].toInt(-1), 1);
    const auto speculative = save({{"tool", "check_files"}, {"data", QJsonObject{
        {"files", QJsonArray{QJsonObject{{"state", "MISSING"}}}}}}});
    QCOMPARE(record(speculative)["availabilityReason"].toString(), QString("AI_FILE_CANDIDATES_UNCONFIRMED"));
    const auto observed = save({{"tool", "check_files"}, {"data", QJsonObject{
        {"files", QJsonArray{QJsonObject{{"state", "MISSING"}, {"previouslyObserved", true}}}}}}});
    QCOMPARE(record(observed)["availabilityReason"].toString(), QString("AI_FILES_ISSUES"));
    const auto protocolFailure = CapabilityStore::saveProgramAvailability(path, "software-A", fingerprint, {
        {"registered-files", QJsonObject{{"tool", "check_files"}, {"code", "HEALTH_NO_RECORDED_PATH"}}},
        {"worker-protocol", QJsonObject{{"tool", "worker_protocol"}, {"code", "MODEL_TOOL_REQUEST_INVALID"}}}
    }, flag());
    QVERIFY(protocolFailure["ok"].toBool());
    QCOMPARE(record(protocolFailure)["availabilityReason"].toString(), QString("AI_TOOL_REQUEST_INVALID"));
    QCOMPARE(record(protocolFailure)["healthToolAttempts"].toInt(-1), 0);
    QCOMPARE(record(protocolFailure)["healthToolResults"].toInt(-1), 0);
    QVERIFY(!CapabilityStore::saveProgramAvailability(path, "software-A", fingerprint, {}, flag(true))["ok"].toBool());
    QCOMPARE(CapabilityStore::load(path), protocolFailure);
}
void CapabilityStoreTest::reusesOnlyTheMatchingSoftwareExploration() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto path = fixture.filePath("capabilities.sqlite");
    const QJsonObject software{{"softwareId", "software-A"}, {"version", "1.2"}, {"name", "Fixture"}};
    auto ctx = context();
    ctx.insert("softwareFingerprint", CapabilityStore::softwareFingerprint(software));
    auto described = analysis();
    described.insert("description", "管理环境。安装路径 C:/private/my fixture。");
    auto rows = described.value("capabilities").toArray();
    auto row = rows.first().toObject();
    row.insert("contains", QJsonArray{"vision", "base"});
    rows[0] = row; described.insert("capabilities", rows);
    const QJsonArray files{QJsonObject{{"name", "vision"}, {"type", "DIRECTORY"}},
        QJsonObject{{"name", "private.txt"}, {"type", "FILE"}, {"hidden", true}}};
    const QJsonObject facts{{"path", "C:/private/my fixture/envs"}, {"content", "DO-NOT-SEND-RAW"}, {"entries", files}};
    const QJsonObject registeredProof{{"tool", "list_files"}, {"ok", true}, {"data", facts},
        {"request", QJsonObject{{"arguments", QJsonObject{{"relativePath", "envs"}}}}}};
    const auto saved = CapabilityStore::saveAnalysis(path, ctx, described, QJsonObject{{"e1", registeredProof}}, flag());
    QVERIFY2(saved.value("ok").toBool(), qPrintable(saved.value("error").toString()));
    const auto prior = CapabilityStore::previousExploration(path, CapabilityStore::load(path), software);
    const auto summary = prior["observedStructure"].toArray().first().toObject();
    QCOMPARE(summary["relativeDirectory"].toString(), QString("envs"));
    QCOMPARE(summary["entries"].toArray().size(), 1);
    QCOMPARE(prior["capabilities"].toArray().first().toObject()["contains"].toArray().first().toString(), QString("vision"));
    const auto encoded = QJsonDocument(prior).toJson();
    QVERIFY(!encoded.contains("C:/private"));
    QVERIFY(!encoded.contains("DO-NOT-SEND-RAW"));
    QVERIFY(!encoded.contains("private.txt"));
    auto changed = software; changed.insert("version", "2.0");
    QVERIFY(CapabilityStore::previousExploration(path, saved, changed).isEmpty());
    changed = software; changed.insert("softwareId", "software-B");
    QVERIFY(CapabilityStore::previousExploration(path, saved, changed).isEmpty());
}
void CapabilityStoreTest::savesOnlyLocalResearchProofPaths() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto confirmed = fixture.filePath("confirmed.txt"), missing = fixture.filePath("missing.txt");
    QFile file(confirmed); QVERIFY(file.open(QIODevice::WriteOnly)); file.write("test only"); file.close();
    const auto db = fixture.filePath("capabilities.sqlite");
    auto summary = analysis();
    summary.insert("description", "Software description");
    summary.insert("researchSources", QJsonArray{QJsonObject{
        {"id", "w1"}, {"url", "https://example.com/docs"}, {"title", "Official docs"}}});
    const QJsonObject events{{"e1", QJsonObject{{"ok", true}, {"tool", "check_files"}, {"code", "RESEARCH_FILES_CHECKED"},
        {"localVerifiedPaths", QJsonArray{confirmed, missing, confirmed, "relative.exe"}},
        {"data", QJsonObject{{"scope", "software"}, {"files", QJsonArray{
            QJsonObject{{"state", "PRESENT"}, {"relativePath", "confirmed.txt"}},
            QJsonObject{{"state", "NOT_VERIFIED"}, {"relativePath", "missing.txt"}}}}}}}}};
    auto ctx = context();
    const QJsonObject software{{"softwareId", "software-A"}, {"name", "Example"}, {"version", "1"}};
    ctx.insert("softwareFingerprint", CapabilityStore::softwareFingerprint(software));
    const auto saved = CapabilityStore::saveAnalysis(db, ctx, summary, events, flag());
    QVERIFY2(saved["ok"].toBool(), qPrintable(saved["error"].toString()));
    const auto row = saved["records"].toArray().first().toObject();
    QCOMPARE(row["keyFilePaths"].toArray(), QJsonArray{confirmed});
    QCOMPARE(row["researchSources"].toArray().size(), 1);
    const auto previous = CapabilityStore::previousExploration(db, saved, software);
    QCOMPARE(previous["verifiedFiles"].toArray().size(), 1);
    QCOMPARE(previous["verifiedFiles"].toArray().first().toObject()["relativePath"].toString(), QString("confirmed.txt"));
    QVERIFY(!QJsonDocument(previous).toJson().contains(confirmed.toUtf8()));
    summary.insert("researchSources", QJsonArray{QJsonObject{{"id", "w1"}, {"url", "file:///local"}, {"title", "Rejected"}}});
    QVERIFY(!CapabilityStore::saveAnalysis(db, context(), summary, events, flag())["ok"].toBool());
}
void CapabilityStoreTest::savesDeepResearchEvidenceForLaterVerification() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto db = fixture.filePath("capabilities.sqlite");
    const QJsonObject software{{"softwareId", "software-A"}, {"name", "Example"}, {"version", "1"}};
    auto ctx = context();
    ctx.insert("softwareFingerprint", CapabilityStore::softwareFingerprint(software));
    const QString deepPath = "envs/vision/packages/manifest.json";
    QJsonObject events;
    for (int i = 1; i <= 16; ++i)
        events.insert(QString("e%1").arg(i), QJsonObject{{"ok", false}, {"tool", "find_files"}, {"code", "TOOL_PATH_DENIED"}});
    events.insert("e17", QJsonObject{{"ok", true}, {"tool", "find_files"}, {"code", "RESEARCH_FILES_FOUND"},
        {"data", QJsonObject{{"scope", "scan_1"}, {"relativeDirectory", "envs"}, {"truncated", false},
            {"matches", QJsonArray{QJsonObject{{"relativePath", deepPath}, {"type", "FILE"}},
                QJsonObject{{"relativePath", fixture.filePath("do-not-export.txt")}, {"type", "FILE"}}}}}}});
    auto summary = analysis();
    auto row = summary.value("capabilities").toArray().first().toObject();
    row.insert("evidenceIds", QJsonArray{"e17"});
    summary.insert("capabilities", QJsonArray{row});
    summary.insert("steps", 17);
    QVERIFY(!CapabilityStore::saveAnalysis(db, ctx, summary, events, flag())["ok"].toBool());
    ctx.insert("automatic", true);
    const auto saved = CapabilityStore::saveAnalysis(db, ctx, summary, events, flag());
    QVERIFY2(saved["ok"].toBool(), qPrintable(saved["error"].toString()));
    const auto previous = QJsonDocument(CapabilityStore::previousExploration(db, saved, software)).toJson();
    QVERIFY(previous.contains(deepPath.toUtf8()));
    QVERIFY(!previous.contains("do-not-export"));
    QVERIFY(!previous.contains(fixture.path().toUtf8()));
}
QTEST_GUILESS_MAIN(CapabilityStoreTest)
#include "capabilitystore_test.moc"
