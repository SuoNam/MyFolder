#include <QtTest>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QJsonDocument>
#include "../libs/perception/reportpublisher.h"
#include "../libs/perception/reportaggregator.h"

class ReportPublisherTest : public QObject {
    Q_OBJECT
private slots:
    void aggregateRedactsPathsAndAddressesAndMarksFreshness();
    void aggregatesRegisteredInventoryWithoutDiscovery();
    void projectsStatusEvenWhenDescriptionsAreTruncated();
    void publicationIsOptInDurableAndAckGated();
    void cacheAndIdentityAreIsolated();
    void preservesLargeCatalogThroughChunkedUpload();
    void staticCapabilityDescriptionIsNotStaleAfterFiveMinutes();
};
static QJsonObject reportData(int counter = 1) {
    return {{"schemaVersion", "1.0"}, {"generatedAt", "2026-11-20T00:00:00Z"},
        {"modules", QJsonObject{{"resources", QJsonObject{{"data", QJsonObject{{"counter", counter}}}}}}}, {"summary", "test"}};
}
static QJsonObject ackFor(const QJsonObject &frame) {
    return {{"reportId", frame.value("reportId")}, {"streamId", frame.value("streamId")}, {"revision", frame.value("revision")}};
}
void ReportPublisherTest::projectsStatusEvenWhenDescriptionsAreTruncated() {
    const auto at = QDateTime::currentDateTimeUtc();
    const auto stamp = at.toString(Qt::ISODateWithMs);
    const QJsonObject discovery{{"recordCount", 1}, {"metadata", QJsonObject{{"collectedAt", stamp}}}};
    const QJsonArray software{QJsonObject{{"softwareId", "fixture"}, {"name", "Example"}, {"presence", "OBSERVED"}, {"availability", "UNKNOWN"}}};
    const QJsonObject check{{"availability", "AVAILABLE"}, {"checkedAt", stamp}, {"availabilityReason", "ENTRY_VERIFIED"}, {"entryPath", "private"}};
    const QJsonObject cap{{"observedAt", stamp}, {"data", QJsonObject{{"truncated", true}}},
        {"availabilityBySoftware", QJsonObject{{"fixture", check}}}};
    const auto report = ReportAggregator::build(discovery, software, {}, cap, {}, {}, at);
    const auto modules = report["modules"].toObject();
    const auto row = modules["software"].toObject()["data"].toObject()["records"].toArray().first().toObject();
    QCOMPARE(row["availability"].toString(), QString("AVAILABLE"));
    QCOMPARE(row["checkedAt"].toString(), stamp);
    QVERIFY(!row.contains("entryPath"));
    QVERIFY(!QJsonDocument(report).toJson().contains("availabilityBySoftware"));
}
void ReportPublisherTest::aggregateRedactsPathsAndAddressesAndMarksFreshness() {
    const auto at = QDateTime::fromString("2026-11-20T00:00:00.000Z", Qt::ISODateWithMs);
    const QJsonObject discovery{{"recordCount", 1}, {"state", "READY"}, {"metadata", QJsonObject{{"revision", 1}, {"collectedAt", at.toString(Qt::ISODateWithMs)},
        {"system", QJsonObject{{"volumes", QJsonArray{QJsonObject{{"path", "/private/mounted-data"}, {"totalBytes", 1000}}}}}}}}};
    const QJsonArray software{QJsonObject{{"softwareId", "software-1"}, {"name", "Test Software"}, {"installLocation", "C:/Private/Path"}, {"sourceKey", "secret-key"}}};
    const QJsonObject resources{{"intervalMs", 5000}, {"snapshot", QJsonObject{{"sampledAt", at.toString(Qt::ISODateWithMs)},
        {"interfaces", QJsonArray{QJsonObject{{"name", "Test NIC"}, {"addresses", QJsonArray{QJsonObject{{"address", "192.0.2.1"}}}}}}},
        {"cpu", QJsonObject{{"value", 5}}}, {"volumes", QJsonArray{QJsonObject{{"path", "/private/mounted-data"}, {"availableBytes", 500}}}}}}};
    const auto report = ReportAggregator::build(discovery, software, resources, {}, {}, {}, at.addSecs(61));
    const auto bytes = QJsonDocument(report).toJson(QJsonDocument::Compact);
    QVERIFY(!bytes.contains("C:/Private")); QVERIFY(!bytes.contains("secret-key")); QVERIFY(!bytes.contains("192.0.2.1"));
    QVERIFY(!bytes.contains("/private/mounted-data")); QVERIFY(bytes.contains("local-volume-1"));
    QCOMPARE(report.value("modules").toObject().value("resources").toObject().value("state").toString(), QString("STALE"));
    const auto fresh = ReportAggregator::build(discovery, software, resources, {}, {}, {}, at.addSecs(59));
    QCOMPARE(fresh["modules"].toObject()["resources"].toObject()["state"].toString(), QString("AVAILABLE"));
    QCOMPARE(report.value("modules").toObject().value("capabilities").toObject().value("state").toString(), QString("UNKNOWN"));
    const auto privateReport = ReportAggregator::build(discovery, software, resources, {}, {}, {{"includeSoftwareNames", false}}, at);
    QVERIFY(!QJsonDocument(privateReport).toJson().contains("Test Software"));
}
void ReportPublisherTest::aggregatesRegisteredInventoryWithoutDiscovery() {
    const auto now = QDateTime::currentDateTimeUtc();
    const QJsonObject inventory{{"collectedAt", now.toString(Qt::ISODateWithMs)},
        {"collection", QJsonObject{{"status", "READY"}}},
        {"system", QJsonObject{{"osName", "Fixture OS"}, {"architecture", "x64"}}},
        {"software", QJsonArray{QJsonObject{{"name", "Fixture App"}, {"discoveryState", "REGISTERED"},
            {"installLocation", "/not/shared"}}}}};
    const auto report = ReportAggregator::build({}, {}, {}, {}, {}, {}, now, inventory);
    const auto modules = report.value("modules").toObject();
    const auto system = modules.value("system").toObject().value("data").toObject();
    const auto software = modules.value("software").toObject().value("data").toObject();
    QCOMPARE(system.value("osName").toString(), QString("Fixture OS"));
    QVERIFY(software.value("registeredOnly").toBool());
    QCOMPARE(software.value("recordCount").toInt(), 1);
    QVERIFY(!QJsonDocument(report).toJson().contains("/not/shared"));
    const auto hidden = ReportAggregator::build({}, {}, {}, {}, {}, {{"includeSoftwareNames", false}}, now, inventory);
    QVERIFY(!QJsonDocument(hidden).toJson().contains("Fixture App"));
}
void ReportPublisherTest::publicationIsOptInDurableAndAckGated() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    ReportPublisher publisher(fixture.path()); QSignalSpy sent(&publisher, &ReportPublisher::sendRequested);
    publisher.configureIdentity("test-server", "device-A");
    QTRY_VERIFY_WITH_TIMEOUT(!publisher.status().value("busy").toBool(), 10000);
    QVERIFY(publisher.policy().value("enabled").toBool());
    QString error; QVERIFY(publisher.configurePolicy({{"enabled", false}}, &error));
    QTRY_VERIFY_WITH_TIMEOUT(!publisher.status().value("busy").toBool(), 10000);
    publisher.updateData(reportData()); publisher.setConnected(true); publisher.negotiate(true); publisher.flush();
    QCOMPARE(sent.count(), 0);
    QVERIFY(publisher.configurePolicy({{"enabled", true}}, &error));
    QTRY_VERIFY_WITH_TIMEOUT(!publisher.status().value("busy").toBool(), 10000);
    publisher.flush(); QTRY_COMPARE_WITH_TIMEOUT(sent.count(), 1, 10000);
    const auto first = sent[0][0].toJsonObject(); QCOMPARE(first.value("mode").toString(), QString("FULL"));
    QCOMPARE(publisher.status().value("ackRevision").toInt(), 0);
    auto wrong = ackFor(first); wrong.insert("reportId", "wrong"); publisher.acknowledge(wrong);
    QVERIFY(publisher.status().value("pending").toBool());
    publisher.acknowledge(ackFor(first));
    QTRY_VERIFY_WITH_TIMEOUT(!publisher.status().value("busy").toBool(), 10000);
    QCOMPARE(publisher.status().value("ackRevision"), first.value("revision"));
    publisher.updateData(reportData(2)); publisher.flush(); QTRY_COMPARE_WITH_TIMEOUT(sent.count(), 2, 10000);
    const auto delta = sent[1][0].toJsonObject(); QCOMPARE(delta.value("mode").toString(), QString("DELTA"));
    QCOMPARE(delta.value("baseRevision"), first.value("revision"));
    publisher.setConnected(false); publisher.setConnected(true); publisher.negotiate(true);
    QTRY_COMPARE_WITH_TIMEOUT(sent.count(), 3, 10000);
    const auto full = sent[2][0].toJsonObject(); QCOMPARE(full.value("mode").toString(), QString("FULL"));
    QVERIFY(full.value("revision").toInteger() > delta.value("revision").toInteger());
    publisher.acknowledge(ackFor(delta));
    QVERIFY(publisher.status().value("pending").toBool());
    publisher.acknowledge(ackFor(full));
    QTRY_VERIFY_WITH_TIMEOUT(!publisher.status().value("busy").toBool(), 10000);
}
void ReportPublisherTest::cacheAndIdentityAreIsolated() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    {
        ReportPublisher publisher(fixture.path()); publisher.configureIdentity("server", "A");
        QTRY_VERIFY_WITH_TIMEOUT(!publisher.status().value("busy").toBool(), 10000);
        QString error; QVERIFY(publisher.configurePolicy({{"enabled", false}}, &error));
        QTRY_VERIFY_WITH_TIMEOUT(!publisher.status().value("busy").toBool(), 10000);
    }
    ReportPublisher restored(fixture.path()); restored.configureIdentity("server", "A");
    QTRY_VERIFY_WITH_TIMEOUT(!restored.status().value("busy").toBool(), 10000);
    QVERIFY(!restored.policy().value("enabled").toBool());
    restored.configureIdentity("server", "B");
    QTRY_VERIFY_WITH_TIMEOUT(!restored.status().value("busy").toBool(), 10000);
    QVERIFY(restored.policy().value("enabled").toBool());
    QVERIFY(restored.status().value("preview").toObject().isEmpty());
}
void ReportPublisherTest::preservesLargeCatalogThroughChunkedUpload() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    ReportPublisher publisher(fixture.path());
    QSignalSpy sent(&publisher, &ReportPublisher::sendRequested), chunks(&publisher, &ReportPublisher::chunkRequested);
    publisher.configureIdentity("server", "large-device");
    QTRY_VERIFY(!publisher.status().value("busy").toBool());
    const auto at = QDateTime::currentDateTimeUtc();
    QJsonArray software, capabilities;
    for (int i = 0; i < 266; ++i) {
        software.append(QJsonObject{{"softwareId", QString::number(i)}, {"name", QString(390, QChar('A'))}});
        capabilities.append(QJsonObject{{"id", QString::number(i)}, {"description", QString(1200, QChar(0x4e2d))}});
    }
    const auto data = ReportAggregator::build(
        {{"recordCount", 266}, {"metadata", QJsonObject{{"collectedAt", at.toString(Qt::ISODateWithMs)}}}},
        software, {}, {{"observedAt", at.toString(Qt::ISODateWithMs)},
            {"data", QJsonObject{{"records", capabilities}, {"recordCount", 266}}}}, {}, {}, at);
    publisher.updateData(data); publisher.setConnected(true); publisher.negotiate(true, true);
    QTRY_VERIFY(chunks.size() > 2);
    QCOMPARE(sent.size(), 0);
    QByteArray decoded;
    for (int i = 0; i < chunks.size(); ++i) {
        const auto part = chunks.at(i).at(0).toJsonObject();
        QCOMPARE(part.value("index").toInt(), i);
        QCOMPARE(part.value("count").toInt(), chunks.size());
        decoded += QByteArray::fromBase64(part.value("data").toString().toLatin1());
    }
    const auto frame = QJsonDocument::fromJson(decoded).object();
    QCOMPARE(frame.value("data").toObject(), data);
    QCOMPARE(data["modules"].toObject()["software"].toObject()["data"].toObject()["records"].toArray().size(), 266);
    QCOMPARE(data["modules"].toObject()["capabilities"].toObject()["data"].toObject()["records"].toArray().size(), 266);
    publisher.acknowledge(ackFor(frame));
    QCOMPARE(publisher.status()["ackRevision"], frame["revision"]);
}
void ReportPublisherTest::staticCapabilityDescriptionIsNotStaleAfterFiveMinutes() {
    const auto at = QDateTime::currentDateTimeUtc();
    const QJsonObject cap{{"observedAt", at.toString(Qt::ISODateWithMs)}, {"data", QJsonObject{{"recordCount", 1}}}};
    auto state = [&](const QDateTime &now) {
        return ReportAggregator::build({}, {}, {}, cap, {}, {}, now).value("modules").toObject().value("capabilities").toObject().value("state").toString();
    };
    QCOMPARE(state(at.addSecs(6 * 60)), QString("AVAILABLE"));
    QCOMPARE(state(at.addSecs(12 * 60 * 60 + 1)), QString("STALE"));
}
QTEST_GUILESS_MAIN(ReportPublisherTest)
#include "reportpublisher_test.moc"
