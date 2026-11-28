#include <QtTest>
#include <QTemporaryDir>
#include "../libs/perception/perceptionmaintenance.h"
#include "../libs/perception/deviceinventory.h"

class PerceptionMaintenanceTest : public QObject {
    Q_OBJECT
private slots:
    void persistsAndIsolatesSettings() {
        QTemporaryDir fixture; QVERIFY(fixture.isValid());
        SoftwareDiscovery discovery(fixture.filePath("discovery")); ResourceMonitor resources;
        PerceptionMaintenance maintenance(&discovery, &resources, fixture.filePath("settings"));
        maintenance.configureIdentity("local", "A");
        QTRY_VERIFY(maintenance.status().value("ready").toBool());
        QVERIFY(resources.status().value("enabled").toBool());
        QVERIFY(maintenance.status().value("policy").toObject().value("discoveryEnabled").toBool());
        QString error;
        QVERIFY(!maintenance.configure({{"discoveryIntervalMs", 1000}}, &error));
        QVERIFY(!maintenance.configure({{"resourceIntervalMs", 1e99}}, &error));
        QVERIFY(!maintenance.configure({{"unknown", true}}, &error));
        QVERIFY(maintenance.configure({{"resourcesEnabled", false}, {"resourceIntervalMs", 7000}, {"discoveryEnabled", true}}, &error));
        QTRY_VERIFY(!maintenance.status().value("busy").toBool());
        QVERIFY(!resources.status().value("enabled").toBool());
        maintenance.configureIdentity("local", "B"); QTRY_VERIFY(maintenance.status().value("ready").toBool());
        QVERIFY(resources.status().value("enabled").toBool());
        maintenance.configureIdentity("local", "A"); QTRY_VERIFY(maintenance.status().value("ready").toBool());
        QVERIFY(!resources.status().value("enabled").toBool());
        QCOMPARE(maintenance.status().value("policy").toObject().value("resourceIntervalMs").toInt(), 7000);
        QVERIFY(maintenance.status().value("policy").toObject().value("discoveryEnabled").toBool());
        maintenance.clearIdentity(); QVERIFY(!resources.status().value("enabled").toBool());
    }
    void startupDoesNotNeedKeyAndKeepsSavedScopeForLater() {
        QTemporaryDir fixture; QVERIFY(fixture.isValid());
        QVERIFY(QDir().mkpath(fixture.filePath("authorized")));
        SoftwareDiscovery discovery(fixture.filePath("discovery")); ResourceMonitor resources;
        PerceptionMaintenance maintenance(&discovery, &resources, fixture.filePath("settings"));
        DeviceInventory inventory;
        connect(&discovery, &SoftwareDiscovery::inventoryObserved, &inventory, &DeviceInventory::adoptSnapshot);
        discovery.configureIdentity("local", "device"); maintenance.configureIdentity("local", "device");
        QTRY_VERIFY_WITH_TIMEOUT(discovery.status().value("observedInSession").toBool(), 20000);
        QVERIFY(!inventory.status().value("snapshot").toObject().value("system").toObject().isEmpty());
        auto metadata = [&] { return discovery.status().value("metadata").toObject(); };
        auto scanState = [&] { return metadata().value("scanSummary").toObject().value("status").toString(); };
        QCOMPARE(scanState(), QString("NOT_RUN"));
        const auto roots = QJsonArray{fixture.filePath("authorized")};
        QVERIFY(discovery.refresh({{"roots", roots}}, nullptr, true));
        QTRY_VERIFY(!discovery.status().value("busy").toBool());
        QCOMPARE(metadata().value("configuration").toObject().value("roots").toArray(), roots);
        QCOMPARE(scanState(), QString("NOT_RUN"));
        maintenance.setScopedDiscoveryAllowed(true);
        QTRY_VERIFY_WITH_TIMEOUT(!discovery.status().value("busy").toBool() && scanState() != "NOT_RUN", 20000);
        maintenance.setScopedDiscoveryAllowed(false);
        QTRY_COMPARE_WITH_TIMEOUT(scanState(), QString("NOT_RUN"), 20000);
        QCOMPARE(metadata().value("configuration").toObject().value("roots").toArray(), roots);
    }
};
QTEST_GUILESS_MAIN(PerceptionMaintenanceTest)
#include "perceptionmaintenance_test.moc"
