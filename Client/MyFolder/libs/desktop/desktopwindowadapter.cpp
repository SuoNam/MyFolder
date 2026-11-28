#include "desktopwindowadapter.h"

#include <QDateTime>
#include <QCoreApplication>
#include <QFileInfo>
#include <QBuffer>
#include <QCryptographicHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QUuid>
#include <cmath>
#include <chrono>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#include <wtsapi32.h>
#endif

namespace {
DesktopOperationResult fail(const QString &code, const QString &message)
{ return {false, code, message, {}}; }
DesktopOperationResult success(const QJsonObject &data)
{ return {true, "OK", QStringLiteral("桌面操作已验证"), data}; }
#ifdef Q_OS_WIN
QString objectName(HANDLE handle)
{
    wchar_t name[256]{};
    DWORD bytes = 0;
    return GetUserObjectInformationW(handle, UOI_NAME, name, sizeof(name), &bytes)
            ? QString::fromWCharArray(name) : QString();
}
bool interactiveDesktop()
{
    DWORD sessionId = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) || !sessionId) return false;
    LPWSTR state = nullptr;
    DWORD stateBytes = 0;
    const bool queried = WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId,
                                                      WTSConnectState, &state, &stateBytes);
    const bool active = queried && stateBytes >= sizeof(WTS_CONNECTSTATE_CLASS)
            && *reinterpret_cast<WTS_CONNECTSTATE_CLASS *>(state) == WTSActive;
    if (state) WTSFreeMemory(state);
    if (!active || objectName(GetProcessWindowStation()).compare("WinSta0", Qt::CaseInsensitive)) return false;
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return false;
    const QString inputName = objectName(input);
    CloseDesktop(input);
    // Never switch to, enumerate, or automate the secure/UAC/lock desktop.
    return inputName.compare("Default", Qt::CaseInsensitive) == 0
            && inputName == objectName(GetThreadDesktop(GetCurrentThreadId()));
}
struct PhysicalCoordinates {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~PhysicalCoordinates() { if (previous) SetThreadDpiAwarenessContext(previous); }
};
QJsonObject rectangle(const RECT &rect)
{
    return {{"x", int(rect.left)}, {"y", int(rect.top)},
            {"width", int(rect.right - rect.left)}, {"height", int(rect.bottom - rect.top)}};
}
QString title(HWND window)
{
    wchar_t text[1025]{};
    GetWindowTextW(window, text, 1025);
    return QString::fromWCharArray(text);
}
QString windowClass(HWND window)
{
    wchar_t name[257]{};
    GetClassNameW(window, name, 257);
    return QString::fromWCharArray(name);
}
quint64 processCreatedAt(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool ok = GetProcessTimes(process, &created, &exited, &kernel, &user);
    CloseHandle(process);
    return ok ? (quint64(created.dwHighDateTime) << 32) | created.dwLowDateTime : 0;
}
DWORD integrity(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return 0;
    HANDLE token = nullptr;
    const bool opened = OpenProcessToken(process, TOKEN_QUERY, &token);
    CloseHandle(process);
    if (!opened) return 0;
    DWORD size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    QByteArray storage(size, Qt::Uninitialized);
    DWORD level = 0;
    if (size && GetTokenInformation(token, TokenIntegrityLevel, storage.data(), size, &size)) {
        const auto label = reinterpret_cast<TOKEN_MANDATORY_LABEL *>(storage.data());
        const auto count = *GetSidSubAuthorityCount(label->Label.Sid);
        if (count) level = *GetSidSubAuthority(label->Label.Sid, count - 1);
    }
    CloseHandle(token);
    return level;
}
bool visibleWindow(HWND window)
{
    DWORD cloaked = 0;
    return IsWindow(window) && IsWindowVisible(window)
            && GetAncestor(window, GA_ROOT) == window
            && window != GetShellWindow() && window != GetDesktopWindow()
            && (FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked);
}
#endif
}

QStringList DesktopWindowAdapter::capabilities()
{
#ifdef Q_OS_WIN
    return {"desktop.list_displays", "desktop.capture_display", "desktop.list_windows", "desktop.activate_window",
            "desktop.set_window_state", "desktop.click_window", "desktop.mouse_action",
            "desktop.type_text", "desktop.press_key", "ui.snapshot_tree", "ui.find_controls"};
#elif defined(MYFOLDER_X11)
    if (qEnvironmentVariable("XDG_SESSION_TYPE").compare("wayland", Qt::CaseInsensitive) == 0 || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") || qEnvironmentVariableIsEmpty("DISPLAY")) return {};
    return {"desktop.list_displays", "desktop.capture_display", "desktop.list_windows", "desktop.activate_window",
            "desktop.set_window_state", "desktop.click_window", "desktop.mouse_action", "desktop.type_text", "desktop.press_key"};
#else
    return {};
#endif
}

QString DesktopWindowAdapter::validate(const QString &action, const QJsonObject &payload)
{
    QStringList allowed;
    if (action == "desktop.list_displays") {
        // No caller-selected desktop/session; always the authenticated agent's desktop.
    } else if (action == "desktop.capture_display") {
        allowed = {"displayId", "maxWidth"};
        if (!payload.value("displayId").isString() || payload.value("displayId").toString().trimmed().isEmpty()
                || payload.value("displayId").toString().size() > 128
                || payload.value("displayId").toString().contains(QChar::Null))
            return QStringLiteral("必须指定显示器列表返回的 displayId");
        if (payload.contains("maxWidth")) {
            const QJsonValue value = payload.value("maxWidth");
            const double width = value.toDouble();
            if (!value.isDouble() || width != std::floor(width) || width < 320 || width > 1280)
                return QStringLiteral("截图宽度上限必须是 320～1280 的整数");
        }
    } else if (action == "desktop.list_windows") {
        allowed = {"query", "limit"};
        if (payload.contains("query") && (!payload.value("query").isString()
                || payload.value("query").toString().size() > 256
                || payload.value("query").toString().contains(QChar::Null)))
            return QStringLiteral("窗口筛选文本必须是不超过 256 字符的字符串");
        if (payload.contains("limit")) {
            const auto value = payload.value("limit");
            const double limit = value.toDouble();
            if (!value.isDouble() || limit != std::floor(limit) || limit < 1 || limit > 256)
                return QStringLiteral("窗口数量上限必须是 1～256 的整数");
        }
    } else if (action == "desktop.activate_window" || action == "desktop.set_window_state"
               || action == "desktop.click_window" || action == "desktop.mouse_action"
               || action == "desktop.type_text"
               || action == "desktop.press_key" || action == "ui.snapshot_tree"
               || action == "ui.find_controls") {
        allowed = action == "desktop.set_window_state" ? QStringList{"windowId", "state"}
                  : action == "desktop.click_window" ? QStringList{"windowId", "x", "y"}
                  : action == "desktop.mouse_action" ? QStringList{"windowId", "kind", "x", "y", "steps"}
                  : action == "desktop.type_text" ? QStringList{"windowId", "text"}
                  : action == "desktop.press_key" ? QStringList{"windowId", "key"}
                  : action == "ui.snapshot_tree" ? QStringList{"windowId", "maxDepth", "maxNodes"}
                  : action == "ui.find_controls" ? QStringList{"windowId", "name", "automationId", "controlType", "maxDepth", "maxNodes", "maxMatches"}
                                                       : QStringList{"windowId"};
        static const QRegularExpression id("^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$");
        if (!payload.value("windowId").isString()
                || !id.match(payload.value("windowId").toString()).hasMatch())
            return QStringLiteral("必须使用最近窗口列表返回的 windowId");
        if (action == "ui.snapshot_tree" || action == "ui.find_controls") {
            const bool findMode = action == "ui.find_controls";
            for (const auto &bound : {std::pair<QString, int>{"maxDepth", findMode ? 8 : 3},
                                      {"maxNodes", findMode ? 256 : 64}, {"maxMatches", 8}}) {
                if (!payload.contains(bound.first)) continue;
                if (!findMode && bound.first == "maxMatches") continue;
                const QJsonValue value = payload.value(bound.first);
                const double number = value.toDouble();
                const int minimum = bound.first == "maxDepth" ? 0 : 1;
                if (!value.isDouble() || !std::isfinite(number) || number != std::floor(number)
                        || number < minimum || number > bound.second)
                    return QStringLiteral("UI 控件树的深度或节点数量超出允许范围");
            }
            if (findMode) {
                const QString name = payload.value("name").toString();
                const QString automationId = payload.value("automationId").toString();
                if ((name.isEmpty() && automationId.isEmpty())
                        || (payload.contains("name") && !payload.value("name").isString())
                        || (payload.contains("automationId") && !payload.value("automationId").isString())
                        || name.size() > 128 || automationId.size() > 128
                        || name.contains(QChar::Null) || automationId.contains(QChar::Null))
                    return QStringLiteral("必须指定不超过 128 字符的精确名称或 Automation ID");
                if (payload.contains("controlType")) {
                    const QJsonValue value = payload.value("controlType");
                    const double type = value.toDouble();
                    if (!value.isDouble() || !std::isfinite(type) || type != std::floor(type)
                            || type < 50000 || type > 50200)
                        return QStringLiteral("控件类型必须是有效的 UIA 类型整数");
                }
            }
        }
        if (action == "desktop.set_window_state"
                && (!payload.value("state").isString()
                    || !QStringList{"MINIMIZE", "MAXIMIZE", "RESTORE"}.contains(payload.value("state").toString())))
            return QStringLiteral("窗口状态必须是 MINIMIZE、MAXIMIZE 或 RESTORE");
        if (action == "desktop.click_window" || action == "desktop.mouse_action") {
            for (const QString &axis : {QStringLiteral("x"), QStringLiteral("y")}) {
                const QJsonValue value = payload.value(axis);
                const double coordinate = value.toDouble();
                if (!value.isDouble() || !std::isfinite(coordinate) || coordinate != std::floor(coordinate)
                        || coordinate < 0 || coordinate > 16383)
                    return QStringLiteral("点击坐标必须是客户区内 0～16383 的整数");
            }
        }
        if (action == "desktop.mouse_action") {
            const QString kind = payload.value("kind").toString();
            if (!payload.value("kind").isString()
                    || !QStringList{"MOVE", "DOUBLE_CLICK", "SCROLL"}.contains(kind))
                return QStringLiteral("鼠标动作必须是 MOVE、DOUBLE_CLICK 或 SCROLL");
            if (kind == "SCROLL") {
                const QJsonValue value = payload.value("steps");
                const double steps = value.toDouble();
                if (!value.isDouble() || !std::isfinite(steps) || steps != std::floor(steps)
                        || steps < -3 || steps > 3 || steps == 0)
                    return QStringLiteral("滚轮步数必须是 -3～3 的非零整数");
            } else if (payload.contains("steps")) {
                return QStringLiteral("只有滚轮动作可以指定步数");
            }
        }
        if (action == "desktop.type_text") {
            const QJsonValue value = payload.value("text");
            if (!value.isString() || value.toString().isEmpty() || value.toString().size() > 256)
                return QStringLiteral("输入文本必须是 1～256 个 UTF-16 字符");
            const QString text = value.toString();
            for (qsizetype i = 0; i < text.size(); ++i) {
                const ushort unit = text.at(i).unicode();
                if (unit < 0x20 || (unit >= 0x7f && unit <= 0x9f))
                    return QStringLiteral("输入文本不允许控制字符、换行或制表符");
                if (unit >= 0xd800 && unit <= 0xdbff) {
                    if (++i >= text.size() || !text.at(i).isLowSurrogate())
                        return QStringLiteral("输入文本包含不完整的 Unicode 字符");
                } else if (unit >= 0xdc00 && unit <= 0xdfff) {
                    return QStringLiteral("输入文本包含不完整的 Unicode 字符");
                }
            }
        }
        if (action == "desktop.press_key"
                && (!payload.value("key").isString()
                    || !QStringList{"ENTER", "TAB", "ESCAPE", "BACKSPACE", "DELETE",
                                    "UP", "DOWN", "LEFT", "RIGHT", "HOME", "END",
                                    "PAGE_UP", "PAGE_DOWN"}.contains(payload.value("key").toString())))
            return QStringLiteral("按键不在受支持的有限键列表中");
    } else return QStringLiteral("不支持的桌面窗口能力");
    for (const QString &key : payload.keys())
        if (!allowed.contains(key)) return QStringLiteral("桌面请求包含未知字段：") + key;
    return {};
}

DesktopOperationResult DesktopWindowAdapter::execute(const QString &action, const QJsonObject &payload)
{
    const QString error = validate(action, payload);
    if (!error.isEmpty()) return fail("VALIDATION_FAILED", error);
#if defined(MYFOLDER_X11)
    return executeX11(action, payload);
#elif !defined(Q_OS_WIN)
    return fail("PLATFORM_UNSUPPORTED", QStringLiteral("当前平台尚未接入窗口/显示器原生适配器"));
#else
    if (!interactiveDesktop()) {
        m_windows.clear();
        return fail("PLATFORM_SECURE_DESKTOP_UNAVAILABLE",
                    QStringLiteral("当前处于锁屏、安全桌面、非交互会话或桌面不可访问状态"));
    }
    PhysicalCoordinates coordinates;
    if (!coordinates.previous)
        return fail("PLATFORM_DPI_UNAVAILABLE", QStringLiteral("无法建立物理像素坐标空间"));
    const qint64 now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    const QString observedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    if (action == "desktop.list_displays") {
        QJsonArray displays;
        const BOOL enumerated = EnumDisplayMonitors(nullptr, nullptr,
            [](HMONITOR monitor, HDC, LPRECT, LPARAM context) -> BOOL {
                auto &items = *reinterpret_cast<QJsonArray *>(context);
                if (items.size() >= 64) return FALSE;
                MONITORINFOEXW info{};
                info.cbSize = sizeof(info);
                if (!GetMonitorInfoW(monitor, &info)) return TRUE;
                DEVMODEW mode{};
                mode.dmSize = sizeof(mode);
                const bool hasMode = EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
                QJsonObject item{{"displayId", QString::fromWCharArray(info.szDevice)},
                                 {"primary", bool(info.dwFlags & MONITORINFOF_PRIMARY)},
                                 {"bounds", rectangle(info.rcMonitor)},
                                 {"workArea", rectangle(info.rcWork)}};
                if (hasMode) {
                    item.insert("rotationDegrees", int(mode.dmDisplayOrientation * 90));
                    item.insert("refreshHz", int(mode.dmDisplayFrequency));
                }
                items.append(item);
                return TRUE;
            }, reinterpret_cast<LPARAM>(&displays));
        if (!enumerated && displays.size() < 64)
            return fail("DISPLAY_ENUMERATION_FAILED", QStringLiteral("Windows 显示器枚举失败"));
        return success({{"displays", displays}, {"coordinateSpace", "PHYSICAL_PIXELS"},
                        {"observedAt", observedAt}, {"truncated", displays.size() >= 64}});
    }
    if (action == "desktop.capture_display") {
        struct Selection { QString id; RECT bounds{}; bool found = false; } selected;
        selected.id = payload.value("displayId").toString();
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM context) -> BOOL {
            auto &selection = *reinterpret_cast<Selection *>(context);
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (GetMonitorInfoW(monitor, &info)
                    && selection.id == QString::fromWCharArray(info.szDevice)) {
                selection.bounds = info.rcMonitor;
                selection.found = true;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&selected));
        if (!selected.found)
            return fail("DISPLAY_CHANGED", QStringLiteral("显示器已断开或配置变化，请重新读取显示器列表"));
        const int width = selected.bounds.right - selected.bounds.left;
        const int height = selected.bounds.bottom - selected.bounds.top;
        if (width < 1 || height < 1 || width > 16384 || height > 16384
                || qint64(width) * height > 32LL * 1024 * 1024)
            return fail("DISPLAY_CAPTURE_UNSUPPORTED", QStringLiteral("显示器尺寸超出单帧截图上限"));
        HDC screen = GetDC(nullptr);
        HDC memory = screen ? CreateCompatibleDC(screen) : nullptr;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void *pixels = nullptr;
        HBITMAP bitmap = memory ? CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
        HGDIOBJ previous = bitmap ? SelectObject(memory, bitmap) : nullptr;
        const bool copied = bitmap && previous && BitBlt(memory, 0, 0, width, height, screen,
                                  selected.bounds.left, selected.bounds.top, SRCCOPY | CAPTUREBLT);
        QImage image;
        if (copied) image = QImage(static_cast<const uchar *>(pixels), width, height,
                                   width * 4, QImage::Format_RGB32).copy();
        if (previous) SelectObject(memory, previous);
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        if (screen) ReleaseDC(nullptr, screen);
        if (image.isNull())
            return fail("DISPLAY_CAPTURE_FAILED", QStringLiteral("Windows 无法读取当前显示器画面"));
        if (!interactiveDesktop())
            return fail("PLATFORM_SECURE_DESKTOP_UNAVAILABLE", QStringLiteral("截图期间图形会话已锁定或切换"));
        const int maxWidth = payload.value("maxWidth").toInt(960);
        if (image.width() > maxWidth) image = image.scaledToWidth(maxWidth, Qt::SmoothTransformation);
        QByteArray jpeg;
        for (int attempt = 0; attempt < 6; ++attempt) {
            jpeg.clear();
            QBuffer buffer(&jpeg);
            buffer.open(QIODevice::WriteOnly);
            if (!image.save(&buffer, "JPEG", qMax(35, 78 - attempt * 9)))
                return fail("DISPLAY_ENCODING_FAILED", QStringLiteral("JPEG 编码失败"));
            if (jpeg.size() <= 128 * 1024) break;
            image = image.scaledToWidth(qMax(320, image.width() * 3 / 4), Qt::SmoothTransformation);
        }
        if (jpeg.size() > 128 * 1024)
            return fail("DISPLAY_FRAME_TOO_LARGE", QStringLiteral("画面复杂度超过单帧 128 KiB 上限"));
        return success({{"displayId", selected.id}, {"bounds", rectangle(selected.bounds)},
                        {"coordinateSpace", "PHYSICAL_PIXELS"}, {"capturedAt", observedAt},
                        {"width", image.width()}, {"height", image.height()},
                        {"mimeType", "image/jpeg"}, {"bytes", jpeg.size()},
                        {"sha256", QString::fromLatin1(QCryptographicHash::hash(jpeg, QCryptographicHash::Sha256).toHex())},
                        {"imageBase64", QString::fromLatin1(jpeg.toBase64())}});
    }
    if (action == "desktop.list_windows") {
        // Refresh invalidates old observations. Cache and response are bounded.
        m_windows.clear();
        struct Enumeration { QList<HWND> handles; int scanned = 0; bool truncated = false; } enumeration;
        const BOOL enumerated = EnumWindows([](HWND window, LPARAM context) -> BOOL {
            auto &state = *reinterpret_cast<Enumeration *>(context);
            if (++state.scanned > 4096) { state.truncated = true; return FALSE; }
            if (visibleWindow(window)) state.handles.append(window);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&enumeration));
        if (!enumerated && !enumeration.truncated)
            return fail("WINDOW_ENUMERATION_FAILED", QStringLiteral("Windows 窗口枚举失败"));
        QJsonArray windows;
        qsizetype resultBytes = 0;
        const int limit = payload.value("limit").toInt(128);
        const QString query = payload.value("query").toString();
        for (HWND window : enumeration.handles) {
            const QString caption = title(window);
            const QString klass = windowClass(window);
            if (!query.isEmpty() && !caption.contains(query, Qt::CaseInsensitive)
                    && !klass.contains(query, Qt::CaseInsensitive)) continue;
            if (windows.size() >= limit) { enumeration.truncated = true; break; }
            RECT bounds{};
            if (!GetWindowRect(window, &bounds)) continue;
            RECT client{};
            POINT clientOrigin{};
            if (!GetClientRect(window, &client) || !ClientToScreen(window, &clientOrigin)) continue;
            const QJsonObject clientBounds{{"x", int(clientOrigin.x)}, {"y", int(clientOrigin.y)},
                                           {"width", int(client.right - client.left)},
                                           {"height", int(client.bottom - client.top)}};
            DWORD pid = 0;
            const DWORD thread = GetWindowThreadProcessId(window, &pid);
            const quint64 created = processCreatedAt(pid);
            const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            MONITORINFOEXW monitor{};
            monitor.cbSize = sizeof(monitor);
            GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
            const QJsonObject item{{"windowId", id}, {"title", caption}, {"className", klass},
                {"processId", qint64(pid)}, {"bounds", rectangle(bounds)}, {"clientBounds", clientBounds},
                {"displayId", QString::fromWCharArray(monitor.szDevice)}, {"dpi", int(GetDpiForWindow(window))},
                {"minimized", bool(IsIconic(window))}, {"maximized", bool(IsZoomed(window))},
                {"foreground", GetForegroundWindow() == window},
                {"canActivate", created != 0 && IsWindowEnabled(window)
                                && !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_NOACTIVATE)}};
            resultBytes += QJsonDocument(item).toJson(QJsonDocument::Compact).size();
            if (resultBytes > 512 * 1024) { enumeration.truncated = true; break; }
            m_windows.insert(id, {reinterpret_cast<quintptr>(window), pid, thread, created,
                                  caption, klass, now + 60000});
            windows.append(item);
        }
        return success({{"windows", windows}, {"coordinateSpace", "PHYSICAL_PIXELS"},
                        {"observedAt", observedAt}, {"windowIdTtlMs", 60000},
                        {"truncated", enumeration.truncated}});
    }
    const QString id = payload.value("windowId").toString();
    const auto found = m_windows.constFind(id);
    if (found == m_windows.cend() || now >= found->expiresAt)
        return fail("WINDOW_REFERENCE_EXPIRED", QStringLiteral("窗口引用已过期或来自旧会话，请重新读取窗口列表"));
    const WindowReference reference = *found;
    HWND window = reinterpret_cast<HWND>(reference.handle);
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(window, &pid);
    if (!visibleWindow(window) || pid != reference.processId || thread != reference.threadId
            || !reference.processCreatedAt || processCreatedAt(pid) != reference.processCreatedAt
            || windowClass(window) != reference.className || title(window) != reference.title) {
        m_windows.remove(id);
        return fail("WINDOW_CHANGED", QStringLiteral("窗口已关闭或身份/标题发生变化，请重新读取窗口列表"));
    }
    const DWORD ownIntegrity = integrity(GetCurrentProcessId());
    const DWORD targetIntegrity = integrity(pid);
    if (!ownIntegrity || !targetIntegrity || targetIntegrity > ownIntegrity)
        return fail("PLATFORM_INTEGRITY_BLOCKED", QStringLiteral("无法验证目标权限，或目标窗口权限高于当前 Desktop Agent"));
    if (action == "ui.snapshot_tree" || action == "ui.find_controls") {
        const bool findMode = action == "ui.find_controls";
        const QString probePath = QCoreApplication::applicationDirPath() + "/MyFolderUIAProbe.exe";
        if (!QFileInfo::exists(probePath))
            return fail("UIA_PROBE_UNAVAILABLE", QStringLiteral("UI Automation 辅助程序未安装"));
        QProcess probe;
        probe.setProgram(probePath);
        probe.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
            arguments->flags |= CREATE_NO_WINDOW;
        });
        probe.start();
        if (!probe.waitForStarted(1000))
            return fail("UIA_PROBE_UNAVAILABLE", QStringLiteral("无法启动 UI Automation 辅助程序"));
        QJsonObject request{{"handle", QString::number(quintptr(window), 16)},
                                  {"processId", qint64(pid)},
                                  {"createdAt", QString::number(reference.processCreatedAt)},
                                  {"title", reference.title}, {"className", reference.className},
                                  {"mode", findMode ? "find" : "snapshot"},
                                  {"name", payload.value("name").toString()},
                                  {"automationId", payload.value("automationId").toString()},
                                  {"maxDepth", payload.value("maxDepth").toInt(findMode ? 6 : 2)},
                                  {"maxNodes", payload.value("maxNodes").toInt(findMode ? 192 : 48)},
                                  {"maxMatches", payload.value("maxMatches").toInt(8)}};
        if (payload.contains("controlType")) request.insert("controlType", payload.value("controlType"));
        probe.write(QJsonDocument(request).toJson(QJsonDocument::Compact));
        probe.closeWriteChannel();
        if (!probe.waitForFinished(5000)) {
            probe.kill();
            probe.waitForFinished(1000);
            return fail("UIA_TIMEOUT", QStringLiteral("目标应用的 UI Automation 查询超时，已终止辅助程序"));
        }
        const QByteArray output = probe.readAllStandardOutput();
        if (probe.exitStatus() != QProcess::NormalExit || output.size() > 128 * 1024)
            return fail("UIA_FAILED", QStringLiteral("UI Automation 辅助程序异常退出或结果过大"));
        QJsonParseError parseError{};
        const QJsonDocument document = QJsonDocument::fromJson(output, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject())
            return fail("UIA_FAILED", QStringLiteral("UI Automation 返回格式无效"));
        if (!interactiveDesktop() || !visibleWindow(window) || processCreatedAt(pid) != reference.processCreatedAt
                || windowClass(window) != reference.className || title(window) != reference.title)
            return fail("WINDOW_CHANGED", QStringLiteral("控件树读取期间桌面或目标窗口已变化"));
        const QJsonObject response = document.object();
        if (!response.value("ok").toBool())
            return fail(response.value("code").toString("UIA_FAILED"),
                        response.value("message").toString(QStringLiteral("UI Automation 查询失败")));
        QJsonObject data = response.value("data").toObject();
        data.insert("windowId", id);
        data.insert("observedAt", observedAt);
        return success(data);
    }
    if (!IsWindowEnabled(window))
        return fail("WINDOW_DISABLED", QStringLiteral("窗口被模态对话框禁用，请选择对应对话框"));
    if (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_NOACTIVATE)
        return fail("WINDOW_NOT_ACTIVATABLE", QStringLiteral("目标是不可激活的辅助窗口"));
    if (action == "desktop.type_text" || action == "desktop.press_key") {
        if (IsIconic(window) || GetForegroundWindow() != window)
            return fail("WINDOW_NOT_FOREGROUND", QStringLiteral("输入前必须先激活目标窗口并确认它仍在前台"));
        GUITHREADINFO focus{};
        focus.cbSize = sizeof(focus);
        if (!GetGUIThreadInfo(thread, &focus) || !focus.hwndFocus
                || (focus.hwndFocus != window && !IsChild(window, focus.hwndFocus))
                || !IsWindowEnabled(focus.hwndFocus))
            return fail("WINDOW_FOCUS_UNAVAILABLE", QStringLiteral("目标窗口内没有可验证的键盘焦点"));
        if (!interactiveDesktop() || GetForegroundWindow() != window)
            return fail("WINDOW_NOT_FOREGROUND", QStringLiteral("输入前桌面或前台窗口已变化"));
        for (const int modifier : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN}) {
            if (GetAsyncKeyState(modifier) & 0x8000)
                return fail("KEYBOARD_MODIFIER_ACTIVE", QStringLiteral("检测到用户正在按住修饰键，请松开后重试"));
        }
        if (action == "desktop.press_key") {
            static const QHash<QString, WORD> keys{{"ENTER", VK_RETURN}, {"TAB", VK_TAB},
                {"ESCAPE", VK_ESCAPE}, {"BACKSPACE", VK_BACK}, {"DELETE", VK_DELETE},
                {"UP", VK_UP}, {"DOWN", VK_DOWN}, {"LEFT", VK_LEFT}, {"RIGHT", VK_RIGHT},
                {"HOME", VK_HOME}, {"END", VK_END}, {"PAGE_UP", VK_PRIOR}, {"PAGE_DOWN", VK_NEXT}};
            const QString key = payload.value("key").toString();
            const WORD vk = keys.value(key);
            if (!vk || (GetAsyncKeyState(vk) & 0x8000))
                return fail("KEYBOARD_KEY_ACTIVE", QStringLiteral("目标按键已处于按下状态，请松开后重试"));
            INPUT events[2]{};
            events[0].type = INPUT_KEYBOARD;
            events[0].ki.wVk = vk;
            if (key == "DELETE" || key == "UP" || key == "DOWN" || key == "LEFT"
                    || key == "RIGHT" || key == "HOME" || key == "END"
                    || key == "PAGE_UP" || key == "PAGE_DOWN")
                events[0].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
            events[1] = events[0];
            events[1].ki.dwFlags |= KEYEVENTF_KEYUP;
            const UINT sent = SendInput(2, events, sizeof(INPUT));
            if (sent != 2) {
                if (sent == 1) SendInput(1, &events[1], sizeof(INPUT));
                return {false, "KEY_INPUT_PARTIAL", QStringLiteral("Windows 未完整接受按键；应用可能已收到按下事件，请先观察再重试"),
                        {{"inputEventsAccepted", int(sent)}, {"applicationEffectVerified", false}}};
            }
            return {true, "OK", QStringLiteral("Windows 已接受按键输入，应用操作结果尚未验证"),
                    {{"windowId", id}, {"key", key}, {"inputAccepted", true},
                     {"applicationEffectVerified", false}, {"observedAt", observedAt}}};
        }
        const QString text = payload.value("text").toString();
        std::vector<INPUT> events;
        events.reserve(size_t(text.size()) * 2);
        for (const QChar character : text) {
            INPUT down{};
            down.type = INPUT_KEYBOARD;
            down.ki.wScan = character.unicode();
            down.ki.dwFlags = KEYEVENTF_UNICODE;
            INPUT up = down;
            up.ki.dwFlags |= KEYEVENTF_KEYUP;
            events.push_back(down);
            events.push_back(up);
        }
        const UINT sent = SendInput(UINT(events.size()), events.data(), sizeof(INPUT));
        if (sent != events.size()) {
            if (sent % 2 && sent < events.size()) SendInput(1, &events[sent], sizeof(INPUT));
            return {false, "TEXT_INPUT_PARTIAL", QStringLiteral("Windows 未完整接受文本输入；可能已有部分字符进入应用，请先观察再重试"),
                    {{"inputEventsAccepted", int(sent)}, {"inputEventsRequested", int(events.size())},
                     {"applicationEffectVerified", false}}};
        }
        return {true, "OK", QStringLiteral("Windows 已接受文本输入，应用显示结果尚未验证"),
                {{"windowId", id}, {"utf16Units", text.size()}, {"inputAccepted", true},
                 {"applicationEffectVerified", false}, {"observedAt", observedAt}}};
    }
    if (action == "desktop.click_window" || action == "desktop.mouse_action") {
        if (IsIconic(window) || GetForegroundWindow() != window)
            return fail("WINDOW_NOT_FOREGROUND", QStringLiteral("点击前必须先激活目标窗口并确认它仍在前台"));
        RECT client{};
        if (!GetClientRect(window, &client))
            return fail("WINDOW_CHANGED", QStringLiteral("无法读取目标窗口客户区"));
        const int x = payload.value("x").toInt();
        const int y = payload.value("y").toInt();
        POINT point{x, y};
        if (!PtInRect(&client, point) || !ClientToScreen(window, &point))
            return fail("CLICK_OUTSIDE_CLIENT", QStringLiteral("点击坐标已超出目标窗口客户区"));
        const HWND hit = WindowFromPoint(point);
        if (!hit || (hit != window && !IsChild(window, hit)))
            return fail("CLICK_TARGET_OCCLUDED", QStringLiteral("目标点击位置被其他窗口遮挡，请重新观察桌面"));
        if (!interactiveDesktop() || GetForegroundWindow() != window)
            return fail("WINDOW_NOT_FOREGROUND", QStringLiteral("点击前桌面或前台窗口已变化"));
        if (!SetCursorPos(point.x, point.y) || GetForegroundWindow() != window
                || WindowFromPoint(point) != hit)
            return fail("CLICK_TARGET_CHANGED", QStringLiteral("移动鼠标时目标发生变化，未发送点击"));
        const QString kind = action == "desktop.click_window" ? QStringLiteral("CLICK")
                : payload.value("kind").toString();
        if (kind == "MOVE") {
            POINT observed{};
            if (!GetCursorPos(&observed) || observed.x != point.x || observed.y != point.y)
                return fail("MOUSE_MOVE_PENDING", QStringLiteral("无法确认鼠标已到达目标坐标"));
        } else {
            INPUT input[4]{};
            UINT count = 0;
            if (kind == "SCROLL") {
                input[0].type = INPUT_MOUSE;
                input[0].mi.dwFlags = MOUSEEVENTF_WHEEL;
                input[0].mi.mouseData = DWORD(payload.value("steps").toInt() * WHEEL_DELTA);
                count = 1;
            } else {
                count = kind == "DOUBLE_CLICK" ? 4 : 2;
                for (UINT i = 0; i < count; ++i) {
                    input[i].type = INPUT_MOUSE;
                    input[i].mi.dwFlags = i % 2 ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_LEFTDOWN;
                }
            }
            const UINT sent = SendInput(count, input, sizeof(INPUT));
            if (sent != count) {
                if (kind != "SCROLL" && sent % 2 && sent < count)
                    SendInput(1, &input[sent], sizeof(INPUT));
                return {false, "MOUSE_INPUT_PARTIAL", QStringLiteral("Windows 未完整接受鼠标事件；可能已有部分动作生效，请先观察再重试"),
                        {{"inputEventsAccepted", int(sent)}, {"inputEventsRequested", int(count)},
                         {"applicationEffectVerified", false}}};
            }
        }
        return {true, "OK", QStringLiteral("Windows 已接受鼠标输入，应用操作结果尚未验证"),
                {{"windowId", id}, {"kind", kind}, {"x", x}, {"y", y},
                 {"screenX", int(point.x)}, {"screenY", int(point.y)},
                 {"steps", kind == "SCROLL" ? payload.value("steps").toInt() : 0},
                 {"inputAccepted", true}, {"applicationEffectVerified", false},
                 {"observedAt", observedAt}}};
    }
    if (action == "desktop.set_window_state") {
        const QString requested = payload.value("state").toString();
        const int command = requested == "MINIMIZE" ? SW_SHOWMINNOACTIVE
                          : requested == "MAXIMIZE" ? SW_MAXIMIZE : SW_RESTORE;
        // A successful native request alone is not proof that the target changed.
        ShowWindowAsync(window, command);
        bool minimized = IsIconic(window);
        bool maximized = IsZoomed(window);
        bool verified = requested == "MINIMIZE" ? minimized
                      : requested == "MAXIMIZE" ? maximized : !minimized && !maximized;
        for (int attempt = 0; !verified && attempt < 15; ++attempt) {
            QThread::msleep(20);
            DWORD currentPid = 0;
            const DWORD currentThread = GetWindowThreadProcessId(window, &currentPid);
            if (currentPid != reference.processId || currentThread != reference.threadId
                    || processCreatedAt(currentPid) != reference.processCreatedAt
                    || title(window) != reference.title || windowClass(window) != reference.className)
                return fail("WINDOW_CHANGED", QStringLiteral("等待窗口状态变化时目标身份发生变化"));
            minimized = IsIconic(window);
            maximized = IsZoomed(window);
            verified = requested == "MINIMIZE" ? minimized
                     : requested == "MAXIMIZE" ? maximized : !minimized && !maximized;
        }
        if (!verified)
            return fail("WINDOW_STATE_PENDING", QStringLiteral("窗口状态请求已发出，但尚未观察到目标状态；请重新读取窗口列表"));
        return success({{"windowId", id}, {"state", requested}, {"minimized", minimized},
                        {"maximized", maximized}, {"observedAt", observedAt}});
    }
    // Do not inject keys or change OS foreground-lock settings to bypass denial.
    if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
    if (GetForegroundWindow() != window) SetForegroundWindow(window);
    if (GetForegroundWindow() != window)
        return fail("WINDOW_ACTIVATION_DENIED", QStringLiteral("Windows 未允许切换前台窗口；请在目标设备交互后重试"));
    if (IsIconic(window))
        return fail("WINDOW_RESTORE_PENDING", QStringLiteral("窗口恢复请求尚未完成，请重新读取窗口状态"));
    return success({{"windowId", id}, {"foreground", true}, {"observedAt", observedAt}});
#endif
}
