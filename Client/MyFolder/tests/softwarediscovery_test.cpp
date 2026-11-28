#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <QJsonDocument>
#include "../libs/perception/scopedscanner.h"
#include "../libs/perception/softwarecatalog.h"
#include "../libs/perception/softwarediscovery.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
void touch(const QString &path) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly)); file.write("test fixture; never execute");
}
auto flag(bool value = false) { return std::make_shared<std::atomic_bool>(value); }
QJsonObject installed(const QString &version, const QString &source = "HKEY_LOCAL_MACHINE:64") {
    return {{"name", "Example"}, {"version", version}, {"publisher", "Vendor"}, {"installLocation", "C:/Example"},
        {"architecture", ""}, {"source", source}, {"sourceKey", "example"},
        {"discoveryState", "REGISTERED"}, {"availability", "UNKNOWN"}};
}
QJsonObject inventory(const QJsonArray &rows, const QString &state = "READY") {
    return {{"collectedAt", "2026-11-20T00:00:00Z"}, {"software", rows},
        {"collection", QJsonObject{{"status", state}}}, {"system", QJsonObject{{"osName", "Test OS"}}}};
}
QJsonObject scan(const QString &state = "READY") {
    return {{"collectedAt", "2026-11-20T00:00:00Z"}, {"status", state}, {"configuration", ScanOptions().toJson()},
        {"roots", QJsonArray()}, {"candidates", QJsonArray()}};
}
}

class SoftwareDiscoveryTest : public QObject {
    Q_OBJECT
private slots:
    void validatesConfiguration();
    void scansOnlyCandidateMetadataAndExcludesPrivatePaths();
    void respectsBudgetsAndCancellation();
    void refusesLinkedScope();
    void deduplicatesPersistsAndSeparatesVersions();
    void marksMissingOnlyAfterCompleteObservation();
    void cancellationDoesNotCommit();
    void coordinatorIsolatesIdentityAndRestores();
};
void SoftwareDiscoveryTest::validatesConfiguration() {
    ScanOptions options; QString error;
    QVERIFY(ScanOptions::parse({}, &options, &error));
    QVERIFY(!ScanOptions::parse({{"roots", QJsonArray{"relative/path"}}}, &options, &error));
    QVERIFY(!ScanOptions::parse({{"command", "echo bad"}}, &options, &error));
    QVERIFY(!ScanOptions::parse({{"maxEntries", 1.5}}, &options, &error));
    QVERIFY(!ScanOptions::parse({{"maxCandidates", 2001}}, &options, &error));
    QVERIFY(!ScanOptions::parse({{"includePathTools", "yes"}}, &options, &error));
    QVERIFY(ScanOptions::parse({{"maxEntries", 2}}, &options, &error));
    QCOMPARE(options.maxEntries, 2);
}
void SoftwareDiscoveryTest::scansOnlyCandidateMetadataAndExcludesPrivatePaths() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    touch(fixture.filePath("tools/tool.exe")); touch(fixture.filePath("project/pyproject.toml"));
    touch(fixture.filePath("excluded/private.exe")); touch(fixture.filePath("node_modules/ignored.exe"));
    touch(fixture.filePath(".ssh/ignored.exe")); touch(fixture.filePath("text.txt"));
    ScanOptions options; options.roots = {fixture.path()}; options.exclusions = {fixture.filePath("excluded")};
    const auto result = ScopedScanner::scan(options, flag());
    QCOMPARE(result.value("status").toString(), QString("READY"));
    QCOMPARE(result.value("candidates").toArray().size(), 2);
    for (const auto &value : result.value("candidates").toArray()) {
        const auto row = value.toObject();
        QCOMPARE(row.value("availability").toString(), QString("UNKNOWN"));
        QVERIFY(!row.contains("content"));
        QVERIFY(!row.value("entryPath").toString().contains("ignored"));
    }
}
void SoftwareDiscoveryTest::respectsBudgetsAndCancellation() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    for (int i = 0; i < 30; ++i) touch(fixture.filePath(QString("tool%1.exe").arg(i)));
    ScanOptions options; options.roots = {fixture.path()}; options.maxEntries = 3;
    auto result = ScopedScanner::scan(options, flag());
    QVERIFY(result.value("truncated").toBool());
    QVERIFY(result.value("entriesVisited").toInt() <= 3);
    options.maxEntries = 100; options.maxCandidates = 2;
    result = ScopedScanner::scan(options, flag());
    QCOMPARE(result.value("candidates").toArray().size(), 2);
    QVERIFY(result.value("truncated").toBool());
    result = ScopedScanner::scan(options, flag(true));
    QCOMPARE(result.value("status").toString(), QString("CANCELLED"));
    QVERIFY(result.value("candidates").toArray().isEmpty());
}
void SoftwareDiscoveryTest::refusesLinkedScope() {
    QTemporaryDir scope, outside; QVERIFY(scope.isValid() && outside.isValid());
    touch(outside.filePath("outside.exe"));
    const auto link = scope.filePath("linked");
#ifdef Q_OS_WIN
    const auto nativeLink = QDir::toNativeSeparators(link), nativeTarget = QDir::toNativeSeparators(outside.path());
    if (!CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(nativeLink.utf16()), reinterpret_cast<LPCWSTR>(nativeTarget.utf16()), 0x1 | 0x2))
        QSKIP("Windows developer-mode symlinks unavailable; no elevation requested");
#else
    QVERIFY(QFile::link(outside.path(), link));
#endif
    QVERIFY(ScopedScanner::isLinkedPath(link));
    ScanOptions options; options.roots = {link};
    auto result = ScopedScanner::scan(options, flag());
    QVERIFY(result.value("candidates").toArray().isEmpty());
    QVERIFY(!result.value("issues").toArray().isEmpty());
    options.roots = {scope.path()};
    result = ScopedScanner::scan(options, flag());
    QVERIFY(result.value("candidates").toArray().isEmpty());
    QDir().rmdir(link);
}
void SoftwareDiscoveryTest::deduplicatesPersistsAndSeparatesVersions() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto path = fixture.filePath("catalog.sqlite");
    auto result = SoftwareCatalog::update(path, inventory({installed("1"), installed("1", "HKEY_LOCAL_MACHINE:32"), installed("2")}), scan(), flag());
    QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("error").toString()));
    QCOMPARE(result.value("rows").toArray().size(), 2);
    const auto restored = SoftwareCatalog::load(path);
    QCOMPARE(restored, result);
    int evidence = 0;
    for (const auto &value : result.value("rows").toArray()) evidence += value.toObject().value("sourceEvidence").toArray().size();
    QCOMPARE(evidence, 3);
    const auto different = SoftwareCatalog::load(fixture.filePath("other-owner/catalog.sqlite"));
    QVERIFY(different.value("rows").toArray().isEmpty());
}
void SoftwareDiscoveryTest::marksMissingOnlyAfterCompleteObservation() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto path = fixture.filePath("catalog.sqlite");
    QVERIFY(SoftwareCatalog::update(path, inventory({installed("1")}), scan(), flag()).value("ok").toBool());
    auto result = SoftwareCatalog::update(path, inventory({}, "PARTIAL"), scan("PARTIAL"), flag());
    QCOMPARE(result.value("rows").toArray()[0].toObject().value("presence").toString(), QString("STALE"));
    result = SoftwareCatalog::update(path, inventory({}), scan(), flag());
    QCOMPARE(result.value("rows").toArray()[0].toObject().value("presence").toString(), QString("MISSING"));
    QCOMPARE(result.value("rows").toArray()[0].toObject().value("availability").toString(), QString("UNAVAILABLE"));
}
void SoftwareDiscoveryTest::cancellationDoesNotCommit() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto path = fixture.filePath("catalog.sqlite");
    const auto before = SoftwareCatalog::update(path, inventory({installed("1")}), scan(), flag());
    QVERIFY(before.value("ok").toBool());
    QVERIFY(!SoftwareCatalog::update(path, inventory({installed("2")}), scan(), flag(true)).value("ok").toBool());
    QCOMPARE(SoftwareCatalog::load(path), before);
}
void SoftwareDiscoveryTest::coordinatorIsolatesIdentityAndRestores() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    SoftwareDiscovery discovery(fixture.path());
    discovery.configureIdentity("local-test", "device-A");
    QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 10000);
    QString error;
    QVERIFY2(discovery.refresh({}, &error), qPrintable(error));
    QVERIFY(!discovery.refresh({}, &error));
    QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 15000);
    QVERIFY(discovery.status().value("revision").toInteger() > 0);
    const auto previous = discovery.status().value("revision");
    discovery.configureIdentity("local-test", "device-B");
    QCOMPARE(discovery.status().value("recordCount").toInt(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 10000);
    QCOMPARE(discovery.status().value("revision").toInteger(), 0);
    discovery.configureIdentity("local-test", "device-A");
    QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 10000);
    QCOMPARE(discovery.status().value("revision"), previous);
    QVERIFY(discovery.refresh({}, &error));
    discovery.clearIdentity();
    discovery.configureIdentity("local-test", "device-C");
    QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool(), 10000);
    QCOMPARE(discovery.status().value("recordCount").toInt(), 0);
    QCOMPARE(discovery.status().value("revision").toInteger(), 0);
}
QTEST_GUILESS_MAIN(SoftwareDiscoveryTest)
#include "softwarediscovery_test.moc"
