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
    void identificationCannotInheritPreviousExplorationProofs();
    void boundsMultiSourceReportsAndVerificationInput();
    void savesDeepResearchEvidenceForLaterVerification();
    void handsOffOnlyLocallyBackedComponentsForMatchedSoftware();
    void handsOffObservedDirectoryPagesWithoutClaimingMissingPages();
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
    summary.insert("researchSources", QJsonArray{
        QJsonObject{{"id", "w1"}, {"url", "file:///local"}, {"title", "Rejected"}},
        QJsonObject{{"id", "w2"}, {"url", "https://example.com/path%zz"}, {"title", "Malformed escape"}},
        QJsonObject{{"id", "w3"}, {"url", "https://@example.com/docs"}, {"title", "Empty user info"}},
        QJsonObject{{"id", "w4"}, {"url", "https://example.com/path"}, {"title", QString(161, QLatin1Char('a'))}},
        QJsonObject{{"id", "w5"}, {"url", "https://EXAMPLE.COM/good%20path"}, {"title", "  Official docs  "}},
        QJsonObject{{"id", "w5"}, {"url", "https://example.org/duplicate"}, {"title", "Duplicate reference ID"}}
    });
    const auto mixed = CapabilityStore::saveAnalysis(db, context(), summary, events, flag());
    QVERIFY2(mixed["ok"].toBool(), qPrintable(mixed["error"].toString()));
    const auto kept = mixed["records"].toArray().first().toObject();
    QCOMPARE(kept["keyFilePaths"].toArray(), QJsonArray{confirmed});
    QCOMPARE(kept["description"].toString(), QString("Version information was queried"));
    const QJsonArray expected{QJsonObject{{"id", "w5"}, {"url", "https://example.com/good%20path"}, {"title", "Official docs"}}};
    QCOMPARE(kept["researchSources"].toArray(), expected);
    QCOMPARE(mixed["analyses"].toArray().first().toObject()["researchSources"].toArray(), expected);
    summary.insert("researchSources", QJsonArray{QJsonObject{{"id", "w1"}, {"url", "file:///local"}, {"title", "Rejected"}}});
    const auto noSources = CapabilityStore::saveAnalysis(db, context(), summary, events, flag());
    QVERIFY2(noSources["ok"].toBool(), qPrintable(noSources["error"].toString()));
    const auto localOnly = noSources["records"].toArray().first().toObject();
    QCOMPARE(localOnly["keyFilePaths"].toArray(), QJsonArray{confirmed});
    QVERIFY(!localOnly.contains("researchSources"));
}
void CapabilityStoreTest::identificationCannotInheritPreviousExplorationProofs() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto db = fixture.filePath("capabilities.sqlite");
    const auto entry = fixture.filePath("tool.exe");
    QFile file(entry); QVERIFY(file.open(QIODevice::WriteOnly)); file.write("local evidence"); file.close();
    const QJsonArray confirmed{QJsonObject{{"state", "PRESENT"}, {"relativePath", "tool.exe"}}};
    const QJsonObject files{{"e1", QJsonObject{
        {"tool", "check_files"}, {"code", "RESEARCH_FILES_CHECKED"}, {"ok", true},
        {"localVerifiedPaths", QJsonArray{entry}},
        {"data", QJsonObject{{"scope", "software"}, {"files", confirmed}}}
    }}};
    const auto first = context();
    const auto explored = CapabilityStore::saveAnalysis(db, first, analysis(), files, flag());
    QVERIFY2(explored["ok"].toBool(), qPrintable(explored["error"].toString()));
    QCOMPARE(explored["records"].toArray().first().toObject()["keyFilePaths"].toArray(), QJsonArray{entry});
    QVERIFY(CapabilityStore::evidence(db, first["jobId"].toString() + ":e1")["state"].toString() == "RETAINED");

    const QJsonObject software{{"softwareId", "software-B"}, {"name", "Other registered software"}};
    auto next = context();
    next.insert("softwareId", "software-B");
    next.insert("softwareFingerprint", CapabilityStore::softwareFingerprint(software));
    next.insert("kind", "IDENTIFY");
    next.insert("automatic", true);
    next.insert("shareToolOutput", false);
    auto summary = analysis();
    summary.insert("softwareId", "software-B");
    summary.insert("capabilities", QJsonArray{});
    summary.insert("steps", 0);
    // Simulate a caller sending the stale proof batch after a lane is reused.
    const auto identified = CapabilityStore::saveAnalysis(db, next, summary, files, flag());
    QVERIFY2(identified["ok"].toBool(), qPrintable(identified["error"].toString()));
    for (const auto &row : identified["records"].toArray()) {
        if (row.toObject()["softwareId"].toString() != "software-B") continue;
        QVERIFY(!row.toObject().contains("keyFilePaths"));
        QVERIFY(row.toObject()["evidenceRefs"].toArray().isEmpty());
    }
    QCOMPARE(CapabilityStore::evidence(db, next["jobId"].toString() + ":e1")["state"].toString(), QString("EXPIRED"));
    const auto clean = CapabilityStore::previousExploration(db, identified, software);
    QVERIFY(!clean.contains("verifiedFiles"));
    QVERIFY(!clean.contains("foundFiles"));

    // Even a stored report from an older release cannot feed these paths to health verification.
    auto legacy = identified;
    QJsonArray analyses;
    for (const auto &value : identified["analyses"].toArray()) {
        auto profile = value.toObject();
        if (profile["softwareId"].toString() == "software-B")
            profile.insert("verifiedFileObservations", QJsonArray{QJsonObject{{"relativePath", "tool.exe"}}});
        analyses.append(profile);
    }
    legacy.insert("analyses", analyses);
    QVERIFY(!CapabilityStore::previousExploration(db, legacy, software).contains("verifiedFiles"));
}
void CapabilityStoreTest::boundsMultiSourceReportsAndVerificationInput() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto db = fixture.filePath("capabilities.sqlite");
    const QJsonObject software{{"softwareId", "software-A"}, {"name", "Example"}};
    auto ctx = context();
    ctx.insert("softwareFingerprint", CapabilityStore::softwareFingerprint(software));
    auto result = analysis();
    QJsonArray sources;
    for (int i = 1; i <= 13; ++i)
        sources.append(QJsonObject{{"id", QString("w%1").arg(i)},
            {"url", QString("https://example.com/%1/").arg(i) + QString(570, QChar('a'))},
            {"title", QString(150, QChar(0x529f))}});
    result.insert("researchSources", sources);
    const auto shortSaved = CapabilityStore::saveAnalysis(db, ctx, result, proof(), flag());
    QVERIFY2(shortSaved["ok"].toBool(), qPrintable(shortSaved["error"].toString()));
    const auto persisted = shortSaved["analyses"].toArray().first().toObject()["researchSources"].toArray();
    QCOMPARE(persisted.size(), 12);
    QCOMPARE(persisted.last().toObject()["id"].toString(), QString("w12"));

    const QString prose(4096, QChar(0x529f));
    result.insert("description", prose);
    auto capability = result["capabilities"].toArray().first().toObject();
    capability.insert("description", prose);
    result.insert("capabilities", QJsonArray{capability});
    const auto longSaved = CapabilityStore::saveAnalysis(db, ctx, result, proof(), flag());
    QVERIFY2(longSaved["ok"].toBool(), qPrintable(longSaved["error"].toString()));
    const auto fullRecord = longSaved["records"].toArray().first().toObject();
    QCOMPARE(fullRecord["description"].toString(), prose);
    QVERIFY(fullRecord["researchSources"].toArray().size() < persisted.size());

    auto profile = longSaved["analyses"].toArray().first().toObject();
    QJsonArray large;
    for (int i = 0; i < 40; ++i) large.append(QJsonObject{{"name", QString(240, QChar(0x529f))}});
    profile.insert("directoryObservations", large);
    profile.insert("manifestObservations", large);
    profile.insert("verifiedFileObservations", QJsonArray{QJsonObject{{"relativePath", "tool.exe"}}});
    auto oversized = longSaved;
    oversized.insert("analyses", QJsonArray{profile});
    const auto bounded = CapabilityStore::previousExploration(db, oversized, software);
    QVERIFY(QJsonDocument(bounded).toJson(QJsonDocument::Compact).size() < 16 * 1024);
    QCOMPARE(bounded["verifiedFiles"].toArray().first().toObject()["relativePath"].toString(), QString("tool.exe"));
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
void CapabilityStoreTest::handsOffOnlyLocallyBackedComponentsForMatchedSoftware() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto db = fixture.filePath("capabilities.sqlite");
    const QJsonObject software{{"softwareId", "software-A"}, {"name", "Example"}, {"version", "1"}};
    auto ctx = context();
    ctx.insert("softwareFingerprint", CapabilityStore::softwareFingerprint(software));
    ctx.insert("automatic", true);
    const auto event = [](const QString &tool, const QString &code, QJsonObject data, bool ok = true) {
        return QJsonObject{{"tool", tool}, {"ok", ok}, {"code", code}, {"data", data}};
    };
    const auto component = [](const QString &name, const QString &kind, const QJsonArray &ids, const QString &description = {}) {
        return QJsonObject{{"name", name}, {"kind", kind}, {"evidenceIds", ids}, {"description", description}};
    };
    const auto directory = [](const QString &name) { return QJsonObject{{"name", name}, {"type", "DIRECTORY"}}; };
    const auto file = [](const QString &path, const QString &state) { return QJsonObject{{"relativePath", path}, {"state", state}}; };
    const QJsonObject events{
        {"e1", event("list_files", "OK", {{"entries", QJsonArray{directory("vision"), directory("analysis")}}})},
        {"e2", event("read_metadata", "RESEARCH_METADATA_READ", {{"scope", "software"}, {"manifestKind", "JSON"},
            {"relativePath", "package.json"}, {"extensions", QJsonArray{QJsonObject{{"name", "Notebook Tools"}}}},
            {"declaredDependencies", QJsonArray{QJsonObject{{"name", "torch"}}}}})},
        {"e3", event("check_files", "RESEARCH_FILES_CHECKED", {{"scope", "software"}, {"files", QJsonArray{file("missing.exe", "MISSING")}}})},
        {"e4", event("find_files", "RESEARCH_FILES_FOUND", {{"scope", "software"}, {"matches", QJsonArray{}}})},
        {"e5", event("find_files", "RESEARCH_FILES_FOUND", {{"scope", "scan_1"},
            {"matches", QJsonArray{QJsonObject{{"relativePath", "models/resnet.onnx"}, {"type", "FILE"}}}}})},
        {"e6", event("check_files", "RESEARCH_FILES_CHECKED", {{"scope", "scan_1"}, {"files", QJsonArray{file("models/resnet.onnx", "PRESENT")}}})},
        {"e7", event("list_files", "OK", {{"entries", QJsonArray{directory(".hidden")}}})},
        {"e8", event("list_files", "TOOL_PATH_DENIED", {{"entries", QJsonArray{directory("denied")}}}, false)}
    };
    auto summary = analysis();
    summary.insert("researchComponents", QJsonArray{
        component("vision", "ENVIRONMENT", QJsonArray{"e1", "e1"}, "Image analysis environment"),
        component("analysis", "ENVIRONMENT", QJsonArray{"e1", "e99"}),
        component("Notebook Tools", "EXTENSION", QJsonArray{"e2"}, "Declared extension"),
        component("resnet.onnx", "MODEL", QJsonArray{"e5", "e6"}, "Path C:/secret/model"),
        component("invalid", "EXTENSION", QJsonArray{"e3", "e4", "e7", "e8"}),
        component("invented", "COMPONENT", QJsonArray{"e99"}),
        component("invented", "COMPONENT", QJsonArray{"e1", "e2", "e5", "e6"}),
        component("torch", "COMPONENT", QJsonArray{"e2"}),
        component("vision", "ENTRY_POINT", QJsonArray{"e1"}),
        component("nondisplay", "COMPONENT", QJsonArray{"w1"}),
        component("C:/secret", "MODEL", QJsonArray{"e5"}),
        component("https://example.org", "MODEL", QJsonArray{"e5"}),
        component("Vision", "ENVIRONMENT", QJsonArray{"e1"})
    });
    const auto saved = CapabilityStore::saveAnalysis(db, ctx, summary, events, flag());
    QVERIFY2(saved["ok"].toBool(), qPrintable(saved["error"].toString()));
    QCOMPARE(saved["records"].toArray().size(), 1);
    QVERIFY(!saved["records"].toArray().first().toObject().contains("researchComponents"));
    const auto reloaded = CapabilityStore::load(db);
    const auto contextForHealth = CapabilityStore::previousExploration(db, reloaded, software);
    const auto components = contextForHealth["components"].toArray();
    QCOMPARE(components.size(), 4);
    QCOMPARE(components[0].toObject()["name"].toString(), QString("vision"));
    QCOMPARE(components[0].toObject()["description"].toString(), QString("Image analysis environment"));
    QCOMPARE(components[0].toObject()["evidence"].toArray().size(), 1);
    QCOMPARE(components[0].toObject()["evidence"].toArray().first().toObject()["relativePath"].toString(), QString("vision"));
    QCOMPARE(components[1].toObject()["name"].toString(), QString("analysis"));
    QCOMPARE(components[1].toObject()["evidence"].toArray().size(), 1);
    QCOMPARE(components[2].toObject()["evidence"].toArray().first().toObject()["kind"].toString(), QString("MANIFEST_DECLARATION"));
    QCOMPARE(components[2].toObject()["evidence"].toArray().first().toObject()["relativePath"].toString(), QString("package.json"));
    QCOMPARE(components[3].toObject()["evidence"].toArray()[0].toObject()["kind"].toString(), QString("OBSERVED_PATH"));
    QCOMPARE(components[3].toObject()["evidence"].toArray()[0].toObject()["scope"].toString(), QString("scan_1"));
    QCOMPARE(components[3].toObject()["evidence"].toArray()[0].toObject()["relativePath"].toString(), QString("models/resnet.onnx"));
    QCOMPARE(components[3].toObject()["evidence"].toArray()[1].toObject()["kind"].toString(), QString("OBSERVED_FILE"));
    QVERIFY(!components[3].toObject().contains("description"));
    auto changed = software; changed.insert("version", "2");
    QVERIFY(CapabilityStore::previousExploration(db, reloaded, changed).isEmpty());

    // A successful replacement has its own evidence namespace; old components cannot bleed into it.
    ctx.insert("jobId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    const auto replaced = CapabilityStore::saveAnalysis(db, ctx, analysis(), events, flag());
    QVERIFY2(replaced["ok"].toBool(), qPrintable(replaced["error"].toString()));
    QVERIFY(!CapabilityStore::previousExploration(db, replaced, software).contains("components"));
}
void CapabilityStoreTest::handsOffObservedDirectoryPagesWithoutClaimingMissingPages() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto db = fixture.filePath("capabilities.sqlite");
    const QJsonObject software{{"softwareId", "software-A"}, {"name", "Example"}, {"version", "1"}};
    auto ctx = context();
    ctx.insert("softwareFingerprint", CapabilityStore::softwareFingerprint(software));
    const auto page = [](const QString &name, int number, const QString &cursor, const QString &nextCursor) {
        return QJsonObject{{"tool", "list_files"}, {"ok", true}, {"code", "OK"},
            {"request", QJsonObject{{"arguments", QJsonObject{{"relativePath", "envs"}, {"cursor", cursor}}}}},
            {"data", QJsonObject{{"scope", "software"}, {"relativeDirectory", "envs"}, {"page", number},
                {"entries", QJsonArray{QJsonObject{{"name", name}, {"type", "DIRECTORY"}}}},
                {"hasMore", !nextCursor.isEmpty()}, {"nextCursor", nextCursor}, {"truncated", false}}}};
    };
    const auto first = page("vision", 1, "", "next-page");
    const auto second = page("analysis", 2, "next-page", "");
    const auto repeated = page("unrelated-snapshot", 1, "", "");
    const auto firstOnly = CapabilityStore::saveAnalysis(db, ctx, analysis(), QJsonObject{{"e1", proof().value("e1")}, {"e2", first}}, flag());
    QVERIFY2(firstOnly["ok"].toBool(), qPrintable(firstOnly["error"].toString()));
    auto structure = CapabilityStore::previousExploration(db, firstOnly, software)["observedStructure"].toArray();
    QVERIFY(structure.first().toObject()["truncated"].toBool());
    const auto complete = CapabilityStore::saveAnalysis(db, ctx, analysis(),
        QJsonObject{{"e1", proof().value("e1")}, {"e10", second}, {"e2", first}, {"e11", repeated}}, flag());
    QVERIFY2(complete["ok"].toBool(), qPrintable(complete["error"].toString()));
    structure = CapabilityStore::previousExploration(db, complete, software)["observedStructure"].toArray();
    QCOMPARE(structure.size(), 1);
    const auto directory = structure.first().toObject();
    const auto entries = directory["entries"].toArray();
    QCOMPARE(entries.size(), 2);
    QCOMPARE(entries[0].toObject()["name"].toString(), QString("vision"));
    QCOMPARE(entries[1].toObject()["name"].toString(), QString("analysis"));
    QVERIFY(!directory["truncated"].toBool());
    QVERIFY(!directory.contains("nextCursor"));
}
QTEST_GUILESS_MAIN(CapabilityStoreTest)
#include "capabilitystore_test.moc"
