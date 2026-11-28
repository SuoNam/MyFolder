#include <QtTest>
#include <QCoreApplication>
#include <QSettings>
#include <QStandardPaths>

#include "../authoritymanager.h"

class AuthorityManagerTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void neverClaimsAdministratorBeforeActivation();
    void systemModeAcceptsOnlyMatchingExternalProof();
};

void AuthorityManagerTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("MyFolderTests");
    QCoreApplication::setApplicationName("AuthorityManagerTest");
    QSettings().clear();
}

void AuthorityManagerTest::neverClaimsAdministratorBeforeActivation()
{
    AuthorityManager manager;

    QVERIFY(!manager.requestPreset("FULL_TRUST"));
    QCOMPARE(manager.preset(), QString("FULL_TRUST"));
    QCOMPARE(manager.harnessPolicy(), QString("FULL_ACCESS"));
    QCOMPARE(manager.osExecutor(), QString("USER"));
    QCOMPARE(manager.activationState(), QString("ACTIVATION_REQUIRED"));

    QVERIFY(manager.requestPreset("FULL_ACCESS"));
    QCOMPARE(manager.osExecutor(), QString("USER"));
    QCOMPARE(manager.activationState(), QString("ACTIVE"));

    manager.revokeSession();
    QCOMPARE(manager.preset(), QString("STANDARD"));
    QCOMPARE(manager.harnessPolicy(), QString("STANDARD"));
    QCOMPARE(manager.osExecutor(), QString("USER"));
}

void AuthorityManagerTest::systemModeAcceptsOnlyMatchingExternalProof()
{
    AuthorityManager manager;
    QVERIFY(!manager.requestPreset("SYSTEM_MODE"));
    QCOMPARE(manager.activationState(), QString("ACTIVATION_REQUIRED"));
    QCOMPARE(manager.osExecutor(), QString("USER"));
    QVERIFY(!manager.confirmExternalActivation("SYSTEM_MODE", "ADMIN_SESSION"));
    QVERIFY(manager.confirmExternalActivation("SYSTEM_MODE", "SYSTEM_SERVICE"));
    QCOMPARE(manager.activationState(), QString("ACTIVE"));
    QCOMPARE(manager.osExecutor(), QString("SYSTEM_SERVICE"));
}

QTEST_GUILESS_MAIN(AuthorityManagerTest)
#include "authoritymanager_test.moc"
