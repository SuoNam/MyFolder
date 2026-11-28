#include <QtTest>

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QUuid>

#include "../apps/desktop-agent/desktopagenthost.h"

class DesktopAgentHostTest : public QObject
{
    Q_OBJECT

private slots:
    void reportsCapabilityAndRejectsInvalidOpenWithoutLaunchingAnything();
};

static QJsonObject exchangeDesktop(QLocalSocket &socket, const QJsonObject &request)
{
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + "\n");
    socket.flush();
    const QString expected = request.value("requestId").toString();
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (!socket.canReadLine()) socket.waitForReadyRead(10);
        while (socket.canReadLine()) {
            const QJsonObject frame = QJsonDocument::fromJson(socket.readLine()).object();
            if (frame.value("requestId").toString() == expected) return frame;
        }
    }
    return {};
}

void DesktopAgentHostTest::reportsCapabilityAndRejectsInvalidOpenWithoutLaunchingAnything()
{
    const QString serverName = "MyFolder.DesktopAgent.Test."
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QByteArray secret = "0123456789abcdef0123456789abcdef";
    DesktopAgentHost host;
    QVERIFY2(host.start(serverName, secret), qPrintable(host.lastError()));

    QLocalSocket socket;
    socket.connectToServer(serverName);
    QTRY_COMPARE_WITH_TIMEOUT(socket.state(), QLocalSocket::ConnectedState, 2000);
    QVERIFY(exchangeDesktop(socket, QJsonObject{
        {"requestId", "open"}, {"action", "session.open"},
        {"sessionSecret", QString::fromUtf8(secret)}}).value("ok").toBool());

    const QJsonObject info = exchangeDesktop(socket, QJsonObject{
        {"requestId", "info"}, {"action", "desktop.session.info"}});
    QVERIFY(info.value("ok").toBool());
    QVERIFY(info.value("data").toObject().value("capabilities").toArray()
            .contains(QString("desktop.open")));

    const QJsonObject customDenied = exchangeDesktop(socket, QJsonObject{
        {"requestId", "custom-denied"}, {"action", "desktop.open"},
        {"payload", QJsonObject{{"targetType", "URL"}, {"target", "https://example.com"},
                                {"application", "browser"}, {"harnessPolicy", "STANDARD"}}}});
    QCOMPARE(customDenied.value("ok").toBool(), false);
    QCOMPARE(customDenied.value("code").toString(), QString("DESKTOP_OPEN_INVALID"));

    const QJsonObject missingFile = exchangeDesktop(socket, QJsonObject{
        {"requestId", "missing-file"}, {"action", "desktop.open"},
        {"payload", QJsonObject{{"targetType", "FILE"},
                                {"target", "Z:/myfolder-test/path-that-does-not-exist.txt"},
                                {"harnessPolicy", "STANDARD"}}}});
    QCOMPARE(missingFile.value("ok").toBool(), false);
    QCOMPARE(missingFile.value("code").toString(), QString("DESKTOP_TARGET_INVALID"));

    const QJsonObject schemeDenied = exchangeDesktop(socket, QJsonObject{
        {"requestId", "scheme-denied"}, {"action", "desktop.open"},
        {"payload", QJsonObject{{"targetType", "URL"}, {"target", "file:///tmp/secret"},
                                {"harnessPolicy", "FULL_ACCESS"}}}});
    QCOMPARE(schemeDenied.value("ok").toBool(), false);
    QCOMPARE(schemeDenied.value("code").toString(), QString("URL_POLICY_DENIED"));

    const auto invalidWindows = exchangeDesktop(socket, QJsonObject{
        {"requestId", "window-invalid"}, {"action", "desktop.list_windows"},
        {"payload", QJsonObject{{"limit", 1.5}}}});
    QCOMPARE(invalidWindows.value("code").toString(), QString("VALIDATION_FAILED"));
    const auto invalidActivation = exchangeDesktop(socket, QJsonObject{
        {"requestId", "activation-invalid"}, {"action", "desktop.activate_window"},
        {"payload", QJsonObject{{"windowId", "0x1234"}}}});
    QCOMPARE(invalidActivation.value("code").toString(), QString("VALIDATION_FAILED"));
    const auto invalidState = exchangeDesktop(socket, QJsonObject{
        {"requestId", "state-invalid"}, {"action", "desktop.set_window_state"},
        {"payload", QJsonObject{{"windowId", "0x1234"}, {"state", "CLOSE"}}}});
    QCOMPARE(invalidState.value("code").toString(), QString("VALIDATION_FAILED"));
    const auto invalidClick = exchangeDesktop(socket, QJsonObject{
        {"requestId", "click-invalid"}, {"action", "desktop.click_window"},
        {"payload", QJsonObject{{"windowId", "0x1234"}, {"x", 1}, {"y", 1}}}});
    QCOMPARE(invalidClick.value("code").toString(), QString("VALIDATION_FAILED"));
    const auto invalidMouse = exchangeDesktop(socket, QJsonObject{
        {"requestId", "mouse-invalid"}, {"action", "desktop.mouse_action"},
        {"payload", QJsonObject{{"windowId", "0x1234"}, {"kind", "SCROLL"}, {"x", 1}, {"y", 1}, {"steps", 0}}}});
    QCOMPARE(invalidMouse.value("code").toString(), QString("VALIDATION_FAILED"));
    const auto invalidText = exchangeDesktop(socket, QJsonObject{
        {"requestId", "text-invalid"}, {"action", "desktop.type_text"},
        {"payload", QJsonObject{{"windowId", "0x1234"}, {"text", "safe"}}}});
    QCOMPARE(invalidText.value("code").toString(), QString("VALIDATION_FAILED"));
    const auto invalidKey = exchangeDesktop(socket, QJsonObject{
        {"requestId", "key-invalid"}, {"action", "desktop.press_key"},
        {"payload", QJsonObject{{"windowId", "0x1234"}, {"key", "ALT_F4"}}}});
    QCOMPARE(invalidKey.value("code").toString(), QString("VALIDATION_FAILED"));
    const auto invalidCapture = exchangeDesktop(socket, QJsonObject{
        {"requestId", "capture-invalid"}, {"action", "desktop.capture_display"},
        {"payload", QJsonObject{{"displayId", "unknown"}, {"maxWidth", 1.5}}}});
    QCOMPARE(invalidCapture.value("code").toString(), QString("VALIDATION_FAILED"));
    const auto displays = exchangeDesktop(socket, QJsonObject{
        {"requestId", "display-list"}, {"action", "desktop.list_displays"}, {"payload", QJsonObject{}}});
#ifdef Q_OS_WIN
    QVERIFY(info.value("data").toObject().value("capabilities").toArray().contains(QString("desktop.list_windows")));
    QVERIFY(info.value("data").toObject().value("capabilities").toArray().contains(QString("desktop.capture_display")));
    QVERIFY(displays.value("ok").toBool() || displays.value("code") == "PLATFORM_SECURE_DESKTOP_UNAVAILABLE");
    if (displays.value("ok").toBool()) {
        QVERIFY(!displays.value("data").toObject().value("displays").toArray().isEmpty());
        const QString displayId = displays.value("data").toObject().value("displays").toArray()
                .first().toObject().value("displayId").toString();
        const QJsonObject capture = exchangeDesktop(socket, QJsonObject{
            {"requestId", "display-capture"}, {"action", "desktop.capture_display"},
            {"payload", QJsonObject{{"displayId", displayId}, {"maxWidth", 320}}}});
        QVERIFY2(capture.value("ok").toBool(), qPrintable(capture.value("code").toString()));
        QVERIFY(capture.value("data").toObject().value("imageBase64").toString().size() > 100);
    }
#else
    QCOMPARE(displays.value("code").toString(), QString("PLATFORM_UNSUPPORTED"));
#endif
}

QTEST_GUILESS_MAIN(DesktopAgentHostTest)
#include "desktopagenthost_test.moc"
