#include <QtTest>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QImage>
#include <QUuid>
#include "../libs/desktop/desktopwindowadapter.h"
#ifdef Q_OS_WIN
#include <windows.h>
#include <future>
#include <thread>
#endif

class DesktopWindowAdapterTest : public QObject
{
    Q_OBJECT
private slots:
    void rejectsMalformedPayloads();
    void readsPhysicalDisplays();
    void windowReferencesAreBoundToSnapshotAndWindowIdentity();
    void readsResponsiveUiaTree();
    void changesStateOnlyForObservedWindow();
};

void DesktopWindowAdapterTest::rejectsMalformedPayloads()
{
    DesktopWindowAdapter adapter;
    QVERIFY(adapter.validate("desktop.list_displays", {}).isEmpty());
    QVERIFY(!adapter.validate("desktop.list_displays", {{"sessionId", "0"}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.capture_display", {}).isEmpty());
    QVERIFY(!adapter.validate("desktop.capture_display", {{"displayId", "\\\\.\\DISPLAY1"}, {"maxWidth", 1.5}}).isEmpty());
    for (const QJsonValue &limit : QJsonArray{0, 257, 1.5, "2", QJsonValue::Null})
        QCOMPARE(adapter.execute("desktop.list_windows", {{"limit", limit}}).code, QString("VALIDATION_FAILED"));
    QVERIFY(!adapter.validate("desktop.list_windows", {{"query", true}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.list_windows", {{"query", QString(257, 'x')}}).isEmpty());
    QCOMPARE(adapter.execute("desktop.activate_window", {{"windowId", "0x1234"}}).code, QString("VALIDATION_FAILED"));
    QVERIFY(!adapter.validate("desktop.activate_window", {{"windowId", "12345678-1234-1234-1234-123456789abc"},
                                                           {"processId", 1}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.set_window_state", {{"windowId", "0x1234"}, {"state", "MINIMIZE"}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.set_window_state", {{"windowId", "12345678-1234-1234-1234-123456789abc"},
                                                            {"state", "CLOSE"}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.set_window_state", {{"windowId", "12345678-1234-1234-1234-123456789abc"},
                                                            {"state", "RESTORE"}, {"processId", 1}}).isEmpty());
    const QString id = "12345678-1234-1234-1234-123456789abc";
    QVERIFY(adapter.validate("ui.snapshot_tree", {{"windowId", id}, {"maxDepth", 0}, {"maxNodes", 64}}).isEmpty());
    for (const QJsonValue &depth : QJsonArray{-1, 4, 1.5, "2", QJsonValue::Null})
        QVERIFY(!adapter.validate("ui.snapshot_tree", {{"windowId", id}, {"maxDepth", depth}}).isEmpty());
    for (const QJsonValue &nodes : QJsonArray{0, 65, 1.5, "2", QJsonValue::Null})
        QVERIFY(!adapter.validate("ui.snapshot_tree", {{"windowId", id}, {"maxNodes", nodes}}).isEmpty());
    QVERIFY(!adapter.validate("ui.snapshot_tree", {{"windowId", id}, {"includeValues", true}}).isEmpty());
    QVERIFY(adapter.validate("ui.find_controls", {{"windowId", id}, {"automationId", "submit"},
                                                 {"maxDepth", 8}, {"maxNodes", 256}, {"maxMatches", 8}}).isEmpty());
    QVERIFY(!adapter.validate("ui.find_controls", {{"windowId", id}}).isEmpty());
    QVERIFY(!adapter.validate("ui.find_controls", {{"windowId", id}, {"name", "x"}, {"maxNodes", 257}}).isEmpty());
    QVERIFY(!adapter.validate("ui.find_controls", {{"windowId", id}, {"name", "x"}, {"maxMatches", 9}}).isEmpty());
    QVERIFY(!adapter.validate("ui.find_controls", {{"windowId", id}, {"name", "x"}, {"controlType", 1}}).isEmpty());
    QVERIFY(!adapter.validate("ui.find_controls", {{"windowId", id}, {"name", "x"}, {"invoke", true}}).isEmpty());
    QVERIFY(adapter.validate("desktop.click_window", {{"windowId", id}, {"x", 0}, {"y", 16383}}).isEmpty());
    for (const QJsonValue &coordinate : QJsonArray{-1, 16384, 1.5, "10", QJsonValue::Null})
        QVERIFY(!adapter.validate("desktop.click_window", {{"windowId", id}, {"x", coordinate}, {"y", 1}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.click_window", {{"windowId", id}, {"x", 1}, {"y", 2}, {"button", "RIGHT"}}).isEmpty());
    QVERIFY(adapter.validate("desktop.mouse_action", {{"windowId", id}, {"kind", "MOVE"}, {"x", 0}, {"y", 1}}).isEmpty());
    QVERIFY(adapter.validate("desktop.mouse_action", {{"windowId", id}, {"kind", "DOUBLE_CLICK"}, {"x", 1}, {"y", 2}}).isEmpty());
    QVERIFY(adapter.validate("desktop.mouse_action", {{"windowId", id}, {"kind", "SCROLL"}, {"x", 1}, {"y", 2}, {"steps", -3}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.mouse_action", {{"windowId", id}, {"kind", "DRAG"}, {"x", 1}, {"y", 2}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.mouse_action", {{"windowId", id}, {"kind", "SCROLL"}, {"x", 1}, {"y", 2}, {"steps", 0}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.mouse_action", {{"windowId", id}, {"kind", "MOVE"}, {"x", 1}, {"y", 2}, {"steps", 1}}).isEmpty());
    QVERIFY(adapter.validate("desktop.type_text", {{"windowId", id}, {"text", QStringLiteral("Hello 中文 😀")}}).isEmpty());
    for (const QString &invalid : {QString(), QString(257, 'x'), QStringLiteral("line\nbreak"),
                                   QString(QChar(0xd800))})
        QVERIFY(!adapter.validate("desktop.type_text", {{"windowId", id}, {"text", invalid}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.type_text", {{"windowId", id}, {"text", "ok"}, {"key", "ENTER"}}).isEmpty());
    QVERIFY(adapter.validate("desktop.press_key", {{"windowId", id}, {"key", "ENTER"}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.press_key", {{"windowId", id}, {"key", "ALT_F4"}}).isEmpty());
    QVERIFY(!adapter.validate("desktop.press_key", {{"windowId", id}, {"key", "ENTER"}, {"repeat", 2}}).isEmpty());
}

void DesktopWindowAdapterTest::readsPhysicalDisplays()
{
    DesktopWindowAdapter adapter;
    const auto result = adapter.execute("desktop.list_displays", {});
#if defined(Q_OS_WIN) || defined(MYFOLDER_X11)
    if (result.code == "PLATFORM_SECURE_DESKTOP_UNAVAILABLE") QSKIP("Requires an unlocked interactive Windows session");
#ifdef MYFOLDER_X11
    if (QStringList{"WAYLAND_BACKEND_UNAVAILABLE", "DESKTOP_SESSION_UNAVAILABLE", "X11_CONNECTION_FAILED"}.contains(result.code)) QSKIP("Requires local unlocked logind X11 session");
#endif
    QVERIFY2(result.ok, qPrintable(result.code + ": " + result.message));
    QCOMPARE(result.data.value("coordinateSpace").toString(), QString("PHYSICAL_PIXELS"));
    const auto displays = result.data.value("displays").toArray();
    QVERIFY(!displays.isEmpty());
    bool primary = false;
    for (const auto &display : displays) {
        const auto value = display.toObject();
        primary |= value.value("primary").toBool();
        QVERIFY(!value.value("displayId").toString().isEmpty());
        QVERIFY(value.value("bounds").toObject().value("width").toInt() > 0);
        QVERIFY(value.value("bounds").toObject().value("height").toInt() > 0);
    }
    QVERIFY(primary);
    const QString primaryId = displays.first().toObject().value("displayId").toString();
    const auto captured = adapter.execute("desktop.capture_display",
                                          {{"displayId", primaryId}, {"maxWidth", 320}});
    QVERIFY2(captured.ok, qPrintable(captured.code + ": " + captured.message));
    const QByteArray jpeg = QByteArray::fromBase64(captured.data.value("imageBase64").toString().toLatin1());
    QVERIFY(jpeg.size() > 0 && jpeg.size() <= 128 * 1024);
    QCOMPARE(captured.data.value("sha256").toString(),
             QString::fromLatin1(QCryptographicHash::hash(jpeg, QCryptographicHash::Sha256).toHex()));
    const QImage decoded = QImage::fromData(jpeg, "JPEG");
    QVERIFY(!decoded.isNull());
    QCOMPARE(decoded.width(), captured.data.value("width").toInt());
    QCOMPARE(decoded.height(), captured.data.value("height").toInt());
#else
    QCOMPARE(result.code, QString("PLATFORM_UNSUPPORTED"));
    QVERIFY(DesktopWindowAdapter::capabilities().isEmpty());
#endif
}

void DesktopWindowAdapterTest::readsResponsiveUiaTree()
{
#ifdef Q_OS_WIN
    DesktopWindowAdapter adapter;
    const auto desktop = adapter.execute("desktop.list_displays", {});
    if (desktop.code == "PLATFORM_SECURE_DESKTOP_UNAVAILABLE") QSKIP("Requires an unlocked interactive Windows session");
    QVERIFY(desktop.ok);
    const QString caption = "MyFolder-UIA-Test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    std::promise<HWND> created;
    std::future<HWND> ready = created.get_future();
    std::thread owner([&]() {
        HWND handle = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
                reinterpret_cast<LPCWSTR>(caption.utf16()), WS_POPUP,
                -30000, -30000, 100, 80, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (handle) ShowWindow(handle, SW_SHOWNOACTIVATE);
        created.set_value(handle);
        MSG message{};
        while (handle && GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (handle) DestroyWindow(handle);
    });
    const HWND handle = ready.get();
    if (!handle) {
        owner.join();
        QFAIL("Could not create a test-owned UIA window");
    }
    const auto snapshot = adapter.execute("desktop.list_windows", {{"query", caption}, {"limit", 1}});
    const auto windows = snapshot.data.value("windows").toArray();
    DesktopOperationResult tree;
    DesktopOperationResult found;
    if (snapshot.ok && windows.size() == 1)
        tree = adapter.execute("ui.snapshot_tree", {{"windowId", windows.first().toObject().value("windowId")},
                                                    {"maxDepth", 1}, {"maxNodes", 8}});
    if (tree.ok)
        found = adapter.execute("ui.find_controls", {{"windowId", windows.first().toObject().value("windowId")},
                                                    {"name", caption}, {"maxDepth", 1}, {"maxNodes", 8}});
    PostThreadMessageW(GetWindowThreadProcessId(handle, nullptr), WM_QUIT, 0, 0);
    owner.join();
    QVERIFY2(snapshot.ok && windows.size() == 1, "Test-owned window was not enumerated");
    QVERIFY2(tree.ok, qPrintable(tree.code + ": " + tree.message));
    const auto nodes = tree.data.value("nodes").toArray();
    QVERIFY(!nodes.isEmpty());
    QVERIFY(nodes.size() <= 8);
    QVERIFY2(found.ok, qPrintable(found.code + ": " + found.message));
    const auto matches = found.data.value("matches").toArray();
    QCOMPARE(matches.size(), 1);
    QCOMPARE(matches.first().toObject().value("name").toString(), caption);
#else
    QSKIP("UI Automation is Windows-only");
#endif
}

void DesktopWindowAdapterTest::windowReferencesAreBoundToSnapshotAndWindowIdentity()
{
#ifdef Q_OS_WIN
    DesktopWindowAdapter adapter;
    auto probe = adapter.execute("desktop.list_displays", {});
    if (probe.code == "PLATFORM_SECURE_DESKTOP_UNAVAILABLE") QSKIP("Requires an unlocked interactive Windows session");
    QVERIFY(probe.ok);
    // Off-screen, no-activate test-owned window; no user windows are moved or focused.
    const QString caption = "MyFolder-Window-Test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    struct TestWindow {
        HWND handle = nullptr;
        ~TestWindow() { if (handle) DestroyWindow(handle); }
    } fixture{CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
                reinterpret_cast<LPCWSTR>(caption.utf16()), WS_POPUP,
                -30000, -30000, 100, 80, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr)};
    QVERIFY(fixture.handle);
    ShowWindow(fixture.handle, SW_SHOWNOACTIVATE);
    auto snapshot = adapter.execute("desktop.list_windows", {{"query", caption}, {"limit", 1}});
    QVERIFY2(snapshot.ok, qPrintable(snapshot.code));
    const auto windows = snapshot.data.value("windows").toArray();
    QCOMPARE(windows.size(), 1);
    const QString firstId = windows.first().toObject().value("windowId").toString();
    QCOMPARE(windows.first().toObject().value("processId").toInteger(), qint64(GetCurrentProcessId()));
    QVERIFY(windows.first().toObject().value("clientBounds").toObject().value("width").toInt() > 0);
    QVERIFY(!windows.first().toObject().value("canActivate").toBool());
    const auto tree = adapter.execute("ui.snapshot_tree", {{"windowId", firstId}, {"maxDepth", 1}, {"maxNodes", 8}});
    // This fixture owns the window on the same thread that synchronously waits for the
    // helper, so a provider that needs its message pump will time out. Both outcomes
    // must remain bounded; a responsive out-of-process app needs separate E2E testing.
    QVERIFY2(tree.ok || tree.code == "UIA_TIMEOUT", qPrintable(tree.code + ": " + tree.message));
    if (tree.ok) {
        const auto nodes = tree.data.value("nodes").toArray();
        QVERIFY(!nodes.isEmpty());
        QVERIFY(nodes.size() <= 8);
        QCOMPARE(tree.data.value("windowId").toString(), firstId);
    }
    QCOMPARE(adapter.execute("desktop.activate_window", {{"windowId", firstId}}).code, QString("WINDOW_NOT_ACTIVATABLE"));
    QCOMPARE(adapter.execute("desktop.click_window", {{"windowId", firstId}, {"x", 1}, {"y", 1}}).code,
             QString("WINDOW_NOT_ACTIVATABLE"));
    QCOMPARE(adapter.execute("desktop.mouse_action", {{"windowId", firstId}, {"kind", "MOVE"}, {"x", 1}, {"y", 1}}).code,
             QString("WINDOW_NOT_ACTIVATABLE"));
    QCOMPARE(adapter.execute("desktop.type_text", {{"windowId", firstId}, {"text", "safe"}}).code,
             QString("WINDOW_NOT_ACTIVATABLE"));
    QCOMPARE(adapter.execute("desktop.press_key", {{"windowId", firstId}, {"key", "ENTER"}}).code,
             QString("WINDOW_NOT_ACTIVATABLE"));
    QCOMPARE(adapter.execute("desktop.set_window_state", {{"windowId", firstId}, {"state", "RESTORE"}}).code,
             QString("WINDOW_NOT_ACTIVATABLE"));
    snapshot = adapter.execute("desktop.list_windows", {{"query", caption}});
    QCOMPARE(adapter.execute("desktop.activate_window", {{"windowId", firstId}}).code, QString("WINDOW_REFERENCE_EXPIRED"));
    QCOMPARE(adapter.execute("desktop.click_window", {{"windowId", firstId}, {"x", 1}, {"y", 1}}).code,
             QString("WINDOW_REFERENCE_EXPIRED"));
    QCOMPARE(adapter.execute("desktop.mouse_action", {{"windowId", firstId}, {"kind", "MOVE"}, {"x", 1}, {"y", 1}}).code,
             QString("WINDOW_REFERENCE_EXPIRED"));
    QCOMPARE(adapter.execute("desktop.type_text", {{"windowId", firstId}, {"text", "safe"}}).code,
             QString("WINDOW_REFERENCE_EXPIRED"));
    QCOMPARE(adapter.execute("desktop.press_key", {{"windowId", firstId}, {"key", "ENTER"}}).code,
             QString("WINDOW_REFERENCE_EXPIRED"));
    QCOMPARE(adapter.execute("desktop.set_window_state", {{"windowId", firstId}, {"state", "MINIMIZE"}}).code,
             QString("WINDOW_REFERENCE_EXPIRED"));
    const QString secondId = snapshot.data.value("windows").toArray().first().toObject().value("windowId").toString();
    SetWindowTextW(fixture.handle, L"Changed test title");
    QCOMPARE(adapter.execute("desktop.activate_window", {{"windowId", secondId}}).code, QString("WINDOW_CHANGED"));
    SetWindowTextW(fixture.handle, reinterpret_cast<LPCWSTR>(caption.utf16()));
    snapshot = adapter.execute("desktop.list_windows", {{"query", caption}});
    const QString thirdId = snapshot.data.value("windows").toArray().first().toObject().value("windowId").toString();
    DestroyWindow(fixture.handle);
    fixture.handle = nullptr;
    QCOMPARE(adapter.execute("desktop.activate_window", {{"windowId", thirdId}}).code, QString("WINDOW_CHANGED"));
    DesktopWindowAdapter restarted;
    QCOMPARE(restarted.execute("desktop.activate_window", {{"windowId", thirdId}}).code, QString("WINDOW_REFERENCE_EXPIRED"));
#else
    DesktopWindowAdapter adapter;
    QCOMPARE(adapter.execute("desktop.list_windows", {}).code, QString("PLATFORM_UNSUPPORTED"));
#endif
}

void DesktopWindowAdapterTest::changesStateOnlyForObservedWindow()
{
#ifdef Q_OS_WIN
    DesktopWindowAdapter adapter;
    if (adapter.execute("desktop.list_displays", {}).code == "PLATFORM_SECURE_DESKTOP_UNAVAILABLE")
        QSKIP("Requires an unlocked interactive Windows session");
    const QString caption = "MyFolder-State-Test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    struct TestWindow {
        HWND handle = nullptr;
        ~TestWindow() { if (handle) DestroyWindow(handle); }
    } fixture{CreateWindowExW(0, L"STATIC", reinterpret_cast<LPCWSTR>(caption.utf16()),
                WS_OVERLAPPEDWINDOW, -30000, -30000, 120, 90, nullptr, nullptr,
                GetModuleHandleW(nullptr), nullptr)};
    QVERIFY(fixture.handle);
    ShowWindow(fixture.handle, SW_SHOWNOACTIVATE);
    const auto snapshot = adapter.execute("desktop.list_windows", {{"query", caption}});
    QVERIFY(snapshot.ok);
    const auto items = snapshot.data.value("windows").toArray();
    QCOMPARE(items.size(), 1);
    const QString id = items.first().toObject().value("windowId").toString();
    const auto minimize = adapter.execute("desktop.set_window_state",
                                          {{"windowId", id}, {"state", "MINIMIZE"}});
    QVERIFY2(minimize.ok || minimize.code == "WINDOW_STATE_PENDING",
             qPrintable(minimize.code + ": " + minimize.message));
    QTRY_VERIFY_WITH_TIMEOUT(IsIconic(fixture.handle), 1000);
    const auto restore = adapter.execute("desktop.set_window_state",
                                         {{"windowId", id}, {"state", "RESTORE"}});
    QVERIFY2(restore.ok || restore.code == "WINDOW_STATE_PENDING",
             qPrintable(restore.code + ": " + restore.message));
    QTRY_VERIFY_WITH_TIMEOUT(!IsIconic(fixture.handle), 1000);
#endif
}

QTEST_GUILESS_MAIN(DesktopWindowAdapterTest)
#include "desktopwindowadapter_test.moc"
