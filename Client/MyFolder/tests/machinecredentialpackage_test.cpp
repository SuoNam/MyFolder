#include <QtTest>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include "../libs/secure-ipc/machinecredentialpackage.h"

class MachineCredentialPackageTest : public QObject
{
    Q_OBJECT

private slots:
    void acceptsFreshPackageAndNormalizesCredentials();
    void rejectsExpiredInsecureAndMalformedPackages();
    void confinesProvisioningFilesToDedicatedTemporaryDirectory();
};

void MachineCredentialPackageTest::acceptsFreshPackageAndNormalizesCredentials()
{
    const QDateTime now = QDateTime::fromString("2026-08-26T12:00:00.000Z", Qt::ISODateWithMs);
    const QJsonObject package = MachineCredentialPackage::create(
            "https://api.myfolder.com.cn/", " device-1 ",
            "0123456789abcdef0123456789abcdef", now);
    QJsonObject credentials;
    QString error;
    QVERIFY2(MachineCredentialPackage::validate(package, &credentials, &error, now.addSecs(10)),
             qPrintable(error));
    QCOMPARE(credentials.value("baseUrl").toString(), QString("https://api.myfolder.com.cn"));
    QCOMPARE(credentials.value("deviceId").toString(), QString("device-1"));
    QCOMPARE(credentials.value("deviceToken").toString(),
             QString("0123456789abcdef0123456789abcdef"));
    QVERIFY(!credentials.contains("nonce"));
}

void MachineCredentialPackageTest::rejectsExpiredInsecureAndMalformedPackages()
{
    const QDateTime now = QDateTime::fromString("2026-08-26T12:00:00.000Z", Qt::ISODateWithMs);
    QString error;
    QJsonObject expired = MachineCredentialPackage::create(
            "https://api.myfolder.com.cn", "device-1",
            "0123456789abcdef0123456789abcdef", now.addSecs(-600));
    QVERIFY(!MachineCredentialPackage::validate(expired, nullptr, &error, now));
    QVERIFY(error.contains("过期"));

    QJsonObject insecure = MachineCredentialPackage::create(
            "http://api.myfolder.com.cn", "device-1",
            "0123456789abcdef0123456789abcdef", now);
    QVERIFY(!MachineCredentialPackage::validate(insecure, nullptr, &error, now));

    QJsonObject malformed = MachineCredentialPackage::create(
            "https://api.myfolder.com.cn", "device-1", "short", now);
    QVERIFY(!MachineCredentialPackage::validate(malformed, nullptr, &error, now));
}

void MachineCredentialPackageTest::confinesProvisioningFilesToDedicatedTemporaryDirectory()
{
    const QString directory = MachineCredentialPackage::temporaryDirectory();
    QVERIFY(QDir().mkpath(directory));
    const QString allowed = QDir(directory).filePath("machine-provision-test.bin");
    QFile file(allowed);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("test");
    file.close();
    QVERIFY(MachineCredentialPackage::isAllowedTemporaryPath(allowed));

    QTemporaryDir outside;
    QVERIFY(outside.isValid());
    const QString denied = outside.filePath("machine-provision-test.bin");
    QFile outsideFile(denied);
    QVERIFY(outsideFile.open(QIODevice::WriteOnly));
    outsideFile.write("test");
    outsideFile.close();
    QVERIFY(!MachineCredentialPackage::isAllowedTemporaryPath(denied));
    QFile::remove(allowed);
}

QTEST_GUILESS_MAIN(MachineCredentialPackageTest)
#include "machinecredentialpackage_test.moc"
