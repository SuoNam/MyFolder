#include <QtTest>

#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>

#include "../libs/secure-ipc/securecredentialstore.h"

class SecureCredentialStoreTest : public QObject
{
    Q_OBJECT

private slots:
    void savesLoadsAndRemovesCredentials();
    void separatesCurrentUserAndLocalMachineScopes();
    void migratesLegacyPlaintextConfiguration();
    void rejectsTamperedProtectedPayload();
};

static QJsonObject credentials()
{
    return QJsonObject{{"baseUrl", "https://api.myfolder.test"},
                       {"deviceId", "device-1"},
                       {"deviceToken", "top-secret-device-token"}};
}

void SecureCredentialStoreTest::savesLoadsAndRemovesCredentials()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString path = temporary.filePath("nested/agent-credential.bin");
    SecureCredentialStore store(path);
    QString error;

    QVERIFY2(store.save(credentials(), &error), qPrintable(error));
    QCOMPARE(store.load(&error), credentials());
    QVERIFY2(error.isEmpty(), qPrintable(error));

    QFile rawFile(path);
    QVERIFY(rawFile.open(QIODevice::ReadOnly));
    const QByteArray raw = rawFile.readAll();
    rawFile.close();
    QVERIFY(raw.startsWith("MFCRED2U"));
#ifdef Q_OS_WIN
    QVERIFY2(!raw.contains("top-secret-device-token"),
             "Windows Agent credential was persisted in plaintext");
#endif

    QVERIFY2(store.remove(&error), qPrintable(error));
    QVERIFY(!QFile::exists(path));
}

void SecureCredentialStoreTest::separatesCurrentUserAndLocalMachineScopes()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString path = temporary.filePath("machine-credential.bin");
    SecureCredentialStore machineStore(path, SecureCredentialStore::Scope::LocalMachine);
    QString error;
    QVERIFY2(machineStore.save(credentials(), &error), qPrintable(error));
    QCOMPARE(machineStore.load(&error), credentials());

    SecureCredentialStore userStore(path, SecureCredentialStore::Scope::CurrentUser);
    QVERIFY(userStore.load(&error).isEmpty());
    QVERIFY(error.contains("作用域"));
}

void SecureCredentialStoreTest::migratesLegacyPlaintextConfiguration()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString path = temporary.filePath("legacy.json");
    QFile legacy(path);
    QVERIFY(legacy.open(QIODevice::WriteOnly));
    legacy.write(QJsonDocument(credentials()).toJson(QJsonDocument::Compact));
    legacy.close();

    SecureCredentialStore store(path);
    QString error;
    QCOMPARE(store.load(&error), credentials());
    QVERIFY2(error.isEmpty(), qPrintable(error));

    QVERIFY(legacy.open(QIODevice::ReadOnly));
    const QByteArray migrated = legacy.readAll();
    QVERIFY(migrated.startsWith("MFCRED2U"));
#ifdef Q_OS_WIN
    QVERIFY(!migrated.contains("top-secret-device-token"));
#endif
}

void SecureCredentialStoreTest::rejectsTamperedProtectedPayload()
{
#ifndef Q_OS_WIN
    QSKIP("Non-Windows fallback provides permissions but no authenticated encryption yet");
#else
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString path = temporary.filePath("agent-credential.bin");
    SecureCredentialStore store(path);
    QString error;
    QVERIFY2(store.save(credentials(), &error), qPrintable(error));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QByteArray bytes = file.readAll();
    QVERIFY(bytes.size() > 16);
    bytes[bytes.size() - 1] = static_cast<char>(bytes.at(bytes.size() - 1) ^ 0x5a);
    file.resize(0);
    QCOMPARE(file.write(bytes), bytes.size());
    file.close();

    QVERIFY(store.load(&error).isEmpty());
    QVERIFY(!error.isEmpty());
#endif
}

QTEST_GUILESS_MAIN(SecureCredentialStoreTest)
#include "securecredentialstore_test.moc"
