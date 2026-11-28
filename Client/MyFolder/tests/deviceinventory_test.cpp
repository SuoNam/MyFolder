#include <QtTest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include "../libs/perception/deviceinventory.h"

class DeviceInventoryTest : public QObject
{
    Q_OBJECT
private slots:
    void parsesOnlyInstalledPackagesAndKeepsVersions();
    void boundsPackageResults();
    void cancelledCollectionDoesNotReturnSoftware();
    void readsRealSystemWithoutExecutingSoftware();
    void asyncRefreshAndClearInvalidateOldResult();
    void cancellationKeepsLastGoodSnapshot();
};

void DeviceInventoryTest::parsesOnlyInstalledPackagesAndKeepsVersions()
{
    bool truncated = true;
    auto rows = DeviceInventory::parsePackageList(
        "ii \tpython3\t3.12\tamd64\nrc \tremoved\t1.0\tamd64\n"
        "ii \tpython3\t3.11\tarm64\nbroken\n", "dpkg", &truncated);
    QVERIFY(!truncated);
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows[0].toObject().value("name").toString(), QString("python3"));
    QCOMPARE(rows[0].toObject().value("availability").toString(), QString("UNKNOWN"));
    QVERIFY(rows[0].toObject().value("softwareId") != rows[1].toObject().value("softwareId"));
    auto rpm = DeviceInventory::parsePackageList("git\t2.45-1\tx86_64\n", "rpm");
    QCOMPARE(rpm.size(), 1);
    QCOMPARE(rpm[0].toObject().value("version").toString(), QString("2.45-1"));
    QCOMPARE(rows[0].toObject().value("softwareId"),
             DeviceInventory::parsePackageList("ii \tpython3\t3.12\tamd64\n", "dpkg")[0].toObject().value("softwareId"));
}
void DeviceInventoryTest::boundsPackageResults()
{
    QByteArray large;
    for (int i = 0; i < 5000; ++i)
        large += "ii \tpackage-" + QByteArray::number(i) + "\t1\tamd64\n";
    bool truncated = false;
    const auto rows = DeviceInventory::parsePackageList(large, "dpkg", &truncated);
    QVERIFY(truncated);
    QVERIFY(rows.size() <= 2000);
    QVERIFY(QJsonDocument(rows).toJson(QJsonDocument::Compact).size() <= 384 * 1024 + 2);
}
void DeviceInventoryTest::cancelledCollectionDoesNotReturnSoftware()
{
    const auto snapshot = DeviceInventory::collect(std::make_shared<std::atomic_bool>(true));
    QCOMPARE(snapshot.value("collection").toObject().value("status").toString(), QString("CANCELLED"));
    QVERIFY(snapshot.value("software").toArray().isEmpty());
}
void DeviceInventoryTest::readsRealSystemWithoutExecutingSoftware()
{
    const auto snapshot = DeviceInventory::collect(std::make_shared<std::atomic_bool>(false));
    QCOMPARE(snapshot.value("schemaVersion").toString(), QString("1.0"));
    const auto system = snapshot.value("system").toObject();
    QVERIFY(!system.value("osName").toString().isEmpty());
    QVERIFY(!system.value("timeZone").toString().isEmpty());
    QVERIFY(!snapshot.value("collectedAt").toString().isEmpty());
    QVERIFY(QJsonDocument(snapshot).toJson(QJsonDocument::Compact).size() < 512 * 1024);
    for (const auto &item : snapshot.value("software").toArray()) {
        QCOMPARE(item.toObject().value("availability").toString(), QString("UNKNOWN"));
        QVERIFY(!item.toObject().contains("uninstallCommand"));
    }
}
void DeviceInventoryTest::asyncRefreshAndClearInvalidateOldResult()
{
    DeviceInventory inventory;
    QSignalSpy events(&inventory, &DeviceInventory::statusChanged);
    QCOMPARE(inventory.status().value("state").toString(), QString("IDLE"));
    QVERIFY(inventory.refresh());
    QVERIFY(!inventory.refresh());
    inventory.clear();
    QTRY_VERIFY_WITH_TIMEOUT(!inventory.status().value("busy").toBool(), 15000);
    QVERIFY(inventory.status().value("snapshot").toObject().isEmpty());
    QCOMPARE(inventory.status().value("state").toString(), QString("IDLE"));
    QVERIFY(events.count() >= 3);
    QVERIFY(inventory.refresh());
    QTRY_VERIFY_WITH_TIMEOUT(!inventory.status().value("busy").toBool(), 15000);
    QVERIFY(!inventory.status().value("snapshot").toObject().isEmpty());
}

void DeviceInventoryTest::cancellationKeepsLastGoodSnapshot()
{
    DeviceInventory inventory;
    QVERIFY(inventory.refresh());
    QTRY_VERIFY_WITH_TIMEOUT(!inventory.status().value("busy").toBool(), 15000);
    const auto previous = inventory.status().value("snapshot").toObject();
    QVERIFY(!previous.isEmpty());
    QVERIFY(inventory.refresh());
    inventory.cancel();
    QCOMPARE(inventory.status().value("state").toString(), QString("CANCELLING"));
    QVERIFY(!inventory.refresh());
    QTRY_COMPARE_WITH_TIMEOUT(inventory.status().value("state").toString(), QString("CANCELLED"), 15000);
    QCOMPARE(inventory.status().value("snapshot").toObject(), previous);
}

QTEST_GUILESS_MAIN(DeviceInventoryTest)
#include "deviceinventory_test.moc"
