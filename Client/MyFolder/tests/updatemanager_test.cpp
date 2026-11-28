#include <QtTest>

#include "../updatemanager.h"

class UpdateManagerTest : public QObject
{
    Q_OBJECT

private slots:
    void comparesSemanticVersions();
    void hashesFilesWithSha256();
};

void UpdateManagerTest::comparesSemanticVersions()
{
    QVERIFY(UpdateManager::compareVersions("1.1.1", "1.1.2") < 0);
    QCOMPARE(UpdateManager::compareVersions("v1.1.2", "1.1.2"), 0);
    QVERIFY(UpdateManager::compareVersions("1.2.0", "1.1.2") > 0);
}

void UpdateManagerTest::hashesFilesWithSha256()
{
    QTemporaryFile file;
    QVERIFY(file.open());
    QCOMPARE(file.write("MyFolder update\n"), qint64(16));
    file.flush();
    QCOMPARE(UpdateManager::calculateSha256(file.fileName()),
             QByteArray("5c2ed772e255ceac1dae84ff4d5338390c1b0c15ec3046a17b0d038dc7a9b0f4"));
}

QTEST_MAIN(UpdateManagerTest)
#include "updatemanager_test.moc"
