#include <QtTest>
#include "../libs/perception/resourcemonitor.h"

class ResourceMonitorTest : public QObject {
    Q_OBJECT
private slots:
    void calculatesCounterDeltasAndKeepsUnitsSeparate();
    void unknownOnWarmupResetAndStaleSamples();
    void readsNativeCountersAndStopsCleanly();
};
void ResourceMonitorTest::calculatesCounterDeltasAndKeepsUnitsSeparate() {
    ResourceSample previous, current;
    previous.monotonicMs = 1000; previous.cpuAvailable = true;
    previous.cpuTotal = 100; previous.cpuIdle = 30;
    previous.counters.insert("test", {1000, 2000, true});
    current.monotonicMs = 3000; current.cpuAvailable = true; current.cpuTotal = 200; current.cpuIdle = 70;
    current.memory = {{"totalBytes", 100}, {"availableBytes", 40}};
    current.interfaces = {QJsonObject{{"id", "test"}, {"running", true}, {"link", QJsonObject{{"receiveLinkBitsPerSecond", 1000000000}}}}};
    current.counters.insert("test", {2000, 6000, true});
    const auto report = ResourceMonitor::derive(current, previous);
    QCOMPARE(report.value("cpu").toObject().value("value").toDouble(), 60.0);
    QCOMPARE(report.value("memory").toObject().value("usedPercent").toDouble(), 60.0);
    const auto iface = report.value("interfaces").toArray()[0].toObject();
    QCOMPARE(iface.value("receiveRate").toObject().value("value").toDouble(), 500.0);
    QCOMPARE(iface.value("sendRate").toObject().value("value").toDouble(), 2000.0);
    QCOMPARE(iface.value("receiveRate").toObject().value("unit").toString(), QString("bytes/s"));
    QCOMPARE(iface.value("link").toObject().value("receiveLinkBitsPerSecond").toInt(), 1000000000);
}
void ResourceMonitorTest::unknownOnWarmupResetAndStaleSamples() {
    ResourceSample sample; sample.cpuAvailable = true; sample.cpuTotal = 100; sample.cpuIdle = 50; sample.monotonicMs = 2000;
    sample.interfaces = {QJsonObject{{"id", "test"}, {"running", true}}};
    sample.counters.insert("test", {100, 100, true});
    auto report = ResourceMonitor::derive(sample);
    QVERIFY(report.value("cpu").toObject().value("value").isNull());
    QCOMPARE(report.value("cpu").toObject().value("reason").toString(), QString("WARMUP"));
    ResourceSample old = sample; old.monotonicMs = 1000; old.cpuTotal = 200; old.cpuIdle = 100;
    old.counters.insert("test", {200, 200, true});
    report = ResourceMonitor::derive(sample, old);
    QVERIFY(report.value("cpu").toObject().value("value").isNull());
    QVERIFY(report.value("interfaces").toArray()[0].toObject().value("receiveRate").toObject().value("value").isNull());
    old.monotonicMs = -200000;
    report = ResourceMonitor::derive(sample, old);
    QVERIFY(report.value("cpu").toObject().value("value").isNull());
    QVERIFY(report.value("memory").toObject().value("usedPercent").isNull());
}
void ResourceMonitorTest::readsNativeCountersAndStopsCleanly() {
    const auto sample = ResourceMonitor::readNative();
    QVERIFY(sample.monotonicMs > 0); QVERIFY(!sample.sampledAt.isEmpty());
    QVERIFY(sample.interfaces.size() <= 128);
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    QVERIFY(sample.memory.value("totalBytes").toDouble() > 0);
#endif
    ResourceMonitor monitor;
    monitor.start(1000);
    QTRY_VERIFY_WITH_TIMEOUT(!monitor.status().value("snapshot").toObject().isEmpty(), 10000);
    QVERIFY(monitor.status().value("snapshot").toObject().value("cpu").toObject().value("value").isNull());
    monitor.stop();
    QVERIFY(monitor.status().value("snapshot").toObject().isEmpty());
    monitor.start(1000); monitor.stop();
    QTest::qWait(100);
    QVERIFY(monitor.status().value("snapshot").toObject().isEmpty());
}
QTEST_GUILESS_MAIN(ResourceMonitorTest)
#include "resourcemonitor_test.moc"
