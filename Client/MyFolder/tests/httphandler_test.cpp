#include "../httphandler.h"

#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>
#include <utility>

class DisconnectOnceServer : public QObject
{
    Q_OBJECT

public:
    explicit DisconnectOnceServer(const QByteArray &body, QObject *parent = nullptr)
        : QObject(parent), m_body(body)
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() {
                    if (socket->property("handled").toBool()) return;
                    socket->setProperty("handled", true);
                    socket->readAll();
                    ++m_requests;
                    if (m_requests == 1) {
                        socket->abort();
                        return;
                    }
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                  QByteArray::number(m_body.size()) +
                                  "\r\nConnection: close\r\n\r\n" + m_body);
                    socket->disconnectFromHost();
                });
            }
        });
    }

    bool listen() { return m_server.listen(QHostAddress::LocalHost); }
    quint16 port() const { return m_server.serverPort(); }
    int requests() const { return m_requests; }

private:
    QTcpServer m_server;
    QByteArray m_body;
    int m_requests = 0;
};

class ResponseServer : public QObject
{
    Q_OBJECT

public:
    ResponseServer(int status, QByteArray body, QObject *parent = nullptr)
        : QObject(parent), m_status(status), m_body(std::move(body))
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() {
                    if (socket->property("handled").toBool()) return;
                    socket->setProperty("handled", true);
                    socket->readAll();
                    ++m_requests;
                    const QByteArray reason = m_status == 200 ? "OK" : "Unauthorized";
                    socket->write("HTTP/1.1 " + QByteArray::number(m_status) + " " + reason +
                                  "\r\nContent-Type: application/json\r\nContent-Length: " +
                                  QByteArray::number(m_body.size()) +
                                  "\r\nConnection: close\r\n\r\n" + m_body);
                    socket->disconnectFromHost();
                });
            }
        });
    }

    bool listen() { return m_server.listen(QHostAddress::LocalHost); }
    quint16 port() const { return m_server.serverPort(); }
    int requests() const { return m_requests; }

private:
    QTcpServer m_server;
    int m_status;
    QByteArray m_body;
    int m_requests = 0;
};

class HttpHandlerTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void retriesGroupListAfterDisconnect();
    void retriesScopedDirectoryAfterDisconnect();
    void coalescesConcurrentSessionRefresh();
    void selectsAndRemembersLoginEnvironment();
    void isolatesSessionsAndIgnoresRepliesFromPreviousServer();
    void rejectsOAuthCallbacksFromPreviousServer();
    void emitsAuthenticationRequiredForAuthenticated401();

private:
    QTemporaryDir m_settingsDirectory;
};

void HttpHandlerTest::initTestCase()
{
    QVERIFY(m_settingsDirectory.isValid());
    QCoreApplication::setOrganizationName("MyFolderTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDirectory.path());
    QStandardPaths::setTestModeEnabled(true);
}

void HttpHandlerTest::retriesGroupListAfterDisconnect()
{
    DisconnectOnceServer server(R"({"status":200,"data":[{"groupId":"group-1","name":"Test"}]})");
    QVERIFY(server.listen());
    HttpHandler handler;
    handler.setBaseUrl(QString("http://127.0.0.1:%1").arg(server.port()));
    handler.setAuthToken("jwt");
    QSignalSpy resultSpy(&handler, &HttpHandler::groupsResult);

    handler.loadGroups();

    QTRY_COMPARE_WITH_TIMEOUT(resultSpy.count(), 1, 4000);
    QCOMPARE(server.requests(), 2);
    const QJsonObject response = resultSpy.takeFirst().at(0).toJsonObject();
    QCOMPARE(response.value("status").toInt(), 200);
    QCOMPARE(response.value("data").toArray().size(), 1);
}

void HttpHandlerTest::retriesScopedDirectoryAfterDisconnect()
{
    DisconnectOnceServer server(R"({"status":200,"data":[{"name":"report.txt","path":"report.txt","type":"file"}]})");
    QVERIFY(server.listen());
    HttpHandler handler;
    handler.setBaseUrl(QString("http://127.0.0.1:%1").arg(server.port()));
    handler.setAuthToken("jwt");
    QSignalSpy resultSpy(&handler, &HttpHandler::scopedDirectoryListed);

    handler.listScopedDirectory("", "GROUP", "group-1");

    QTRY_COMPARE_WITH_TIMEOUT(resultSpy.count(), 1, 4000);
    QCOMPARE(server.requests(), 2);
    const QList<QVariant> result = resultSpy.takeFirst();
    QCOMPARE(result.at(0).toString(), QString("GROUP"));
    QCOMPARE(result.at(1).toString(), QString("group-1"));
    QCOMPARE(result.at(3).toList().size(), 1);
    QVERIFY(result.at(4).toString().isEmpty());
}

void HttpHandlerTest::coalescesConcurrentSessionRefresh()
{
    ResponseServer server(200, R"({"status":200,"data":{"accessToken":"access-two","refreshToken":"refresh-two","expiresIn":7200,"account":"alice","email":"alice@example.test"}})");
    QVERIFY(server.listen());
    HttpHandler handler;
    handler.setBaseUrl(QString("http://127.0.0.1:%1").arg(server.port()));
    QVERIFY(handler.saveStoredSession(QJsonObject{{"refreshToken", "refresh-one"},
                                                  {"account", "alice"}}));
    QSignalSpy resultSpy(&handler, &HttpHandler::refreshResult);
    QSignalSpy readySpy(&handler, &HttpHandler::sessionReady);

    handler.refreshSession();
    handler.refreshSession();

    QTRY_COMPARE_WITH_TIMEOUT(resultSpy.count(), 1, 2000);
    QCOMPARE(server.requests(), 1);
    QCOMPARE(readySpy.count(), 1);
    QCOMPARE(handler.accessTokenExpiresIn(), 7200);
    QVERIFY(!handler.refreshInFlight());
    handler.clearStoredSession();
}

void HttpHandlerTest::emitsAuthenticationRequiredForAuthenticated401()
{
    ResponseServer server(401, R"({"status":401,"code":"SESSION_INVALID","message":"expired"})");
    QVERIFY(server.listen());
    HttpHandler handler;
    handler.setBaseUrl(QString("http://127.0.0.1:%1").arg(server.port()));
    handler.setAuthToken("expired-access-token");
    QSignalSpy authenticationSpy(&handler, &HttpHandler::authenticationRequired);

    handler.loadAccountProfile();

    QTRY_COMPARE_WITH_TIMEOUT(authenticationSpy.count(), 1, 2000);
    QCOMPARE(server.requests(), 1);
}

void HttpHandlerTest::isolatesSessionsAndIgnoresRepliesFromPreviousServer()
{
    ResponseServer first(200, R"({"status":200,"data":{"accessToken":"old","refreshToken":"old","account":"alice"}})");
    ResponseServer second(200, R"({"status":200,"data":{"accessToken":"new","refreshToken":"new","account":"bob"}})");
    QVERIFY(first.listen());
    QVERIFY(second.listen());
    const QString firstUrl = QString("http://127.0.0.1:%1").arg(first.port());
    const QString secondUrl = QString("http://127.0.0.1:%1").arg(second.port());
    HttpHandler handler;
    handler.setBaseUrl(firstUrl);
    QVERIFY(handler.saveStoredSession({{"refreshToken", "first"}, {"account", "alice"}}));
    const QString firstPath = handler.sessionFilePath();
    QSignalSpy ready(&handler, &HttpHandler::sessionReady);
    handler.refreshStoredSession();
    handler.setBaseUrl(secondUrl);
    QVERIFY(!handler.hasStoredSession());
    QVERIFY(!handler.refreshInFlight());
    QVERIFY(firstPath != handler.sessionFilePath());
    handler.login("bob", "fixture-password");
    QTRY_COMPARE(second.requests(), 1);
    QTRY_COMPARE(first.requests(), 1);
    QTRY_COMPARE(ready.count(), 1);
    QCOMPARE(ready.at(0).at(1).toString(), QString("bob"));
    QCOMPARE(handler.loadStoredSession().value("refreshToken").toString(), QString("new"));
    handler.clearStoredSession();
    handler.setBaseUrl(firstUrl);
    QCOMPARE(handler.loadStoredSession().value("refreshToken").toString(), QString("first"));
    handler.clearStoredSession();
}

void HttpHandlerTest::selectsAndRemembersLoginEnvironment()
{
    QSettings settings;
    const QString key = "server/environment";
    const QVariant previous = settings.value(key);
    const QByteArray previousOverride = qgetenv("MYFOLDER_BASE_URL");
    const auto cleanup = qScopeGuard([&]() {
        if (previous.isValid()) settings.setValue(key, previous);
        else settings.remove(key);
        if (previousOverride.isNull()) qunsetenv("MYFOLDER_BASE_URL");
        else qputenv("MYFOLDER_BASE_URL", previousOverride);
    });
    settings.remove(key);
    qunsetenv("MYFOLDER_BASE_URL");
    HttpHandler handler;
    QCOMPARE(handler.baseUrl(), QString("https://api.myfolder.com.cn"));
    QVERIFY(handler.selectEnvironment(1));
    QCOMPARE(handler.baseUrl(), QString("https://test.myfolder.com.cn"));
    HttpHandler restarted;
    QCOMPARE(restarted.environmentIndex(), 1);
    restarted.setAuthToken("fixture-access");
    QVERIFY(!restarted.selectEnvironment(0));
    restarted.setAuthToken({});
    QVERIFY(restarted.selectEnvironment(0));
    QCOMPARE(restarted.baseUrl(), QString("https://api.myfolder.com.cn"));
}

void HttpHandlerTest::rejectsOAuthCallbacksFromPreviousServer()
{
    HttpHandler handler;
    handler.setBaseUrl("http://127.0.0.1:1");
    handler.startOAuth("google");
    const QString priorCallback = "myfolder://oauth/callback?code=fixture&attempt=" + handler.m_oauthAttempt;
    QVERIFY(handler.matchesOAuthCallback(priorCallback));
    handler.setBaseUrl("http://127.0.0.1:2");
    QVERIFY(!handler.matchesOAuthCallback(priorCallback));
    handler.startOAuth("google");
    QVERIFY(!handler.matchesOAuthCallback(priorCallback));
}

QTEST_MAIN(HttpHandlerTest)
#include "httphandler_test.moc"
