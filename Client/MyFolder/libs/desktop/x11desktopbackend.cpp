#include "desktopwindowadapter.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QThread>
#include <QUuid>
#include <chrono>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xrandr.h>

namespace {
DesktopOperationResult fail(const char *code, const QString &message) { return {false, QString::fromLatin1(code), message, {}}; }
DesktopOperationResult done(const QJsonObject &data) { return {true, "OK", QStringLiteral("X11 操作已执行；输入效果须通过新观测复查"), data}; }
qint64 clockMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
bool xError = false;
int handleXError(Display *, XErrorEvent *) { xError = true; return 0; }
struct DisplayScope {
    Display *display = XOpenDisplay(nullptr);
    XErrorHandler previous = nullptr;
    DisplayScope() { if (display) { previous = XSetErrorHandler(handleXError); xError = false; } }
    ~DisplayScope() { if (display) { XSync(display, False); XCloseDisplay(display); XSetErrorHandler(previous); } }
};
QByteArray property(Display *display, Window window, const char *name, Atom expected, int *format = nullptr) {
    Atom actual = 0; int bits = 0; unsigned long count = 0, remaining = 0; unsigned char *data = nullptr;
    const int status = XGetWindowProperty(display, window, XInternAtom(display, name, False), 0, 4096, False, expected, &actual, &bits, &count, &remaining, &data);
    QByteArray result;
    if (!status && data && actual == expected && !remaining && count <= 4096 && (bits == 8 || bits == 32)) {
        // Xlib expands format-32 values to native long, including on LP64.
        result = QByteArray(reinterpret_cast<char *>(data), int(count * (bits == 32 ? sizeof(unsigned long) : 1)));
        if (format) *format = bits;
    }
    if (data) XFree(data); return result;
}
unsigned long number(Display *display, Window window, const char *name, Atom type) {
    int format = 0; const auto value = property(display, window, name, type, &format);
    unsigned long result = 0;
    if (format == 32 && value.size() >= int(sizeof(result))) std::memcpy(&result, value.constData(), sizeof(result));
    return result;
}
QString caption(Display *display, Window window) {
    const auto utf8 = property(display, window, "_NET_WM_NAME", XInternAtom(display, "UTF8_STRING", False));
    if (!utf8.isEmpty()) return QString::fromUtf8(utf8).left(1024);
    return QString::fromLocal8Bit(property(display, window, "WM_NAME", XA_STRING)).left(1024);
}
QString className(Display *display, Window window) {
    const auto fields = property(display, window, "WM_CLASS", XA_STRING).split('\0');
    return QString::fromLocal8Bit(fields.value(1, fields.value(0))).left(256);
}
quint64 startedAt(quint32 pid) {
    const auto path = QString("/proc/%1").arg(pid); struct stat metadata{};
    const auto bytes = QFile::encodeName(path);
    if (!pid || ::stat(bytes.constData(), &metadata) || metadata.st_uid != geteuid()) return 0;
    QFile file(path + "/stat"); if (!file.open(QIODevice::ReadOnly)) return 0;
    const auto data = file.read(8192); const int close = data.lastIndexOf(')');
    return close < 0 ? 0 : data.mid(close + 2).simplified().split(' ').value(19).toULongLong();
}
bool unlockedSession() {
    // Conservative baseline: local active logind X11 session only. Unknown lock
    // state is a refusal, never permission to automate a greeter/lock screen.
    QProcess process; auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("LC_ALL", "C"); environment.insert("SYSTEMD_PAGER", "cat"); process.setProcessEnvironment(environment);
    auto session = qEnvironmentVariable("XDG_SESSION_ID");
    if (!QRegularExpression("^[A-Za-z0-9_-]{1,64}$").match(session).hasMatch()) return false;
    process.start("/usr/bin/loginctl", {"show-session", session, "--no-pager", "--property=Active", "--property=LockedHint", "--property=Type", "--property=Remote"});
    if (!process.waitForStarted(500) || !process.waitForFinished(1000)) { process.kill(); process.waitForFinished(200); return false; }
    const auto output = process.readAllStandardOutput();
    const auto lines = output.split('\n');
    return process.exitCode() == 0 && output.size() < 4096 && lines.contains("Active=yes") && lines.contains("LockedHint=no") && lines.contains("Type=x11") && lines.contains("Remote=no");
}
QJsonObject bounds(int x, int y, int w, int h) { return {{"x", x}, {"y", y}, {"width", w}, {"height", h}}; }
QJsonObject windowBounds(Display *display, Window window, XWindowAttributes *attributes = nullptr) {
    XWindowAttributes info{}; if (!XGetWindowAttributes(display, window, &info)) return {};
    int x = 0, y = 0; Window child = 0;
    if (!XTranslateCoordinates(display, window, info.root, 0, 0, &x, &y, &child)) return {};
    if (attributes) *attributes = info;
    return bounds(x, y, info.width, info.height);
}
bool activate(Display *display, Window root, Window window) {
    XEvent event{}; event.xclient.type = ClientMessage; event.xclient.window = window;
    event.xclient.message_type = XInternAtom(display, "_NET_ACTIVE_WINDOW", False); event.xclient.format = 32;
    event.xclient.data.l[0] = 2; event.xclient.data.l[1] = CurrentTime;
    if (!XSendEvent(display, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &event)) return false;
    XFlush(display);
    for (int i = 0; i < 10; ++i) {
        if (number(display, root, "_NET_ACTIVE_WINDOW", XA_WINDOW) == window) return true;
        QThread::msleep(20);
    }
    return false;
}
}

DesktopOperationResult DesktopWindowAdapter::executeX11(const QString &action, const QJsonObject &payload) {
    if (qEnvironmentVariable("XDG_SESSION_TYPE").compare("wayland", Qt::CaseInsensitive) == 0 || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
        return fail("WAYLAND_BACKEND_UNAVAILABLE", QStringLiteral("当前为 Wayland；未取得 Portal/合成器授权，不使用 XWayland 假装支持全桌面"));
    if (geteuid() == 0 || !QRegularExpression("^(unix)?:[0-9]+(\\.[0-9]+)?$").match(qEnvironmentVariable("DISPLAY")).hasMatch() || !unlockedSession()) {
        m_windows.clear(); return fail("DESKTOP_SESSION_UNAVAILABLE", QStringLiteral("需要本用户已解锁的本地 X11/logind 会话；root、后台、远程或锁屏状态不执行"));
    }
    DisplayScope scope; Display *display = scope.display;
    if (!display) return fail("X11_CONNECTION_FAILED", QStringLiteral("无法连接当前用户的 X11 显示服务"));
    const auto root = DefaultRootWindow(display); const auto at = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); const auto now = clockMs();
    if (action.startsWith("ui.")) return fail("PLATFORM_CAPABILITY_UNAVAILABLE", QStringLiteral("Linux X11 基线不包含 Windows UIA；需单独接入 AT-SPI"));
    if (action == "desktop.list_displays" || action == "desktop.capture_display") {
        int count = 0; auto monitors = XRRGetMonitors(display, root, True, &count); QJsonArray rows;
        for (int i = 0; monitors && i < count && i < 64; ++i) {
            char *native = XGetAtomName(display, monitors[i].name); const auto name = native ? QString::fromLocal8Bit(native) : QString::number(i); if (native) XFree(native);
            rows.append(QJsonObject{{"displayId", name}, {"primary", bool(monitors[i].primary)},
                {"bounds", bounds(monitors[i].x, monitors[i].y, monitors[i].width, monitors[i].height)}});
        }
        if (monitors) XRRFreeMonitors(monitors);
        if (rows.isEmpty()) return fail("DISPLAY_ENUMERATION_FAILED", QStringLiteral("X11 RandR 未返回显示器"));
        if (action == "desktop.list_displays") return done({{"displays", rows}, {"coordinateSpace", "PHYSICAL_PIXELS"}, {"observedAt", at}, {"truncated", count > 64}});
        QJsonObject selected;
        for (const auto &value : rows) if (value.toObject().value("displayId") == payload.value("displayId")) selected = value.toObject();
        if (selected.isEmpty()) return fail("DISPLAY_CHANGED", QStringLiteral("显示器已变化，请重新观察"));
        const auto geometry = selected.value("bounds").toObject(); const int width = geometry.value("width").toInt(), height = geometry.value("height").toInt();
        if (width < 1 || height < 1 || width > 16384 || height > 16384 || qint64(width) * height > 32LL * 1024 * 1024) return fail("DISPLAY_CAPTURE_UNSUPPORTED", QStringLiteral("显示器超过单帧上限"));
        XImage *native = XGetImage(display, root, geometry.value("x").toInt(), geometry.value("y").toInt(), width, height, AllPlanes, ZPixmap);
        if (!native) return fail("DISPLAY_CAPTURE_FAILED", QStringLiteral("X11 读取显示器画面失败"));
        QImage image(width, height, QImage::Format_RGB32);
        auto component = [](unsigned long pixel, unsigned long mask) { if (!mask) return 0; unsigned int shift = 0; while (!(mask & 1)) { mask >>= 1; ++shift; } return int(((pixel >> shift) & mask) * 255 / mask); };
        for (int y = 0; y < height; ++y) { auto line = reinterpret_cast<QRgb *>(image.scanLine(y)); for (int x = 0; x < width; ++x) {
            const auto pixel = XGetPixel(native, x, y); line[x] = qRgb(component(pixel, native->red_mask), component(pixel, native->green_mask), component(pixel, native->blue_mask));
        } }
        XDestroyImage(native);
        if (!unlockedSession()) return fail("DESKTOP_SESSION_UNAVAILABLE", QStringLiteral("截图期间会话状态变化，未返回画面"));
        if (image.width() > payload.value("maxWidth").toInt(960)) image = image.scaledToWidth(payload.value("maxWidth").toInt(960), Qt::SmoothTransformation);
        QByteArray jpeg;
        for (int i = 0; i < 6; ++i) { jpeg.clear(); QBuffer buffer(&jpeg); buffer.open(QIODevice::WriteOnly);
            if (!image.save(&buffer, "JPEG", qMax(35, 78 - i * 9))) return fail("DISPLAY_ENCODING_FAILED", QStringLiteral("JPEG 编码失败"));
            if (jpeg.size() <= 128 * 1024) break; image = image.scaledToWidth(qMax(320, image.width() * 3 / 4), Qt::SmoothTransformation);
        }
        if (jpeg.size() > 128 * 1024) return fail("DISPLAY_FRAME_TOO_LARGE", QStringLiteral("截图超过传输上限"));
        return done({{"displayId", payload.value("displayId")}, {"bounds", geometry}, {"coordinateSpace", "PHYSICAL_PIXELS"}, {"capturedAt", at},
            {"width", image.width()}, {"height", image.height()}, {"mimeType", "image/jpeg"}, {"bytes", jpeg.size()},
            {"sha256", QString::fromLatin1(QCryptographicHash::hash(jpeg, QCryptographicHash::Sha256).toHex())}, {"imageBase64", QString::fromLatin1(jpeg.toBase64())}});
    }
    if (action == "desktop.list_windows") {
        m_windows.clear(); const auto clients = property(display, root, "_NET_CLIENT_LIST_STACKING", XA_WINDOW); QJsonArray rows;
        const int count = clients.size() / int(sizeof(unsigned long)), limit = payload.value("limit").toInt(128); bool truncated = false;
        for (int i = 0; i < count; ++i) {
            unsigned long window = 0; std::memcpy(&window, clients.constData() + i * sizeof(window), sizeof(window));
            XWindowAttributes info{}; const auto geometry = windowBounds(display, window, &info);
            if (geometry.isEmpty() || info.override_redirect) continue;
            const auto name = caption(display, window), klass = className(display, window), query = payload.value("query").toString();
            if (!query.isEmpty() && !name.contains(query, Qt::CaseInsensitive) && !klass.contains(query, Qt::CaseInsensitive)) continue;
            const auto pid = quint32(number(display, window, "_NET_WM_PID", XA_CARDINAL)); const auto start = startedAt(pid); if (!start) continue;
            if (rows.size() >= limit) { truncated = true; break; }
            const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            WindowReference reference; reference.handle = window; reference.processId = pid; reference.processCreatedAt = start;
            reference.title = name; reference.className = klass; reference.expiresAt = now + 15000; reference.geometry = geometry; m_windows.insert(id, reference);
            rows.append(QJsonObject{{"windowId", id}, {"title", name}, {"className", klass}, {"processId", qint64(pid)}, {"bounds", geometry},
                {"minimized", info.map_state != IsViewable}, {"foreground", number(display, root, "_NET_ACTIVE_WINDOW", XA_WINDOW) == window}});
        }
        return done({{"windows", rows}, {"observedAt", at}, {"truncated", truncated}, {"coordinateSpace", "PHYSICAL_PIXELS"}, {"referenceTtlMs", 15000}});
    }
    const auto id = payload.value("windowId").toString(); const auto reference = m_windows.value(id);
    if (!m_windows.contains(id) || now > reference.expiresAt) return fail("WINDOW_REFERENCE_EXPIRED", QStringLiteral("窗口引用已失效，请重新观察"));
    const auto window = Window(reference.handle); XWindowAttributes info{}; const auto geometry = windowBounds(display, window, &info);
    if (geometry.isEmpty() || reference.processId != number(display, window, "_NET_WM_PID", XA_CARDINAL) || reference.processCreatedAt != startedAt(reference.processId)
        || reference.title != caption(display, window) || reference.className != className(display, window)) return fail("WINDOW_CHANGED", QStringLiteral("目标窗口身份变化，请重新观察"));
    if (action == "desktop.set_window_state") {
        const auto state = payload.value("state").toString();
        if (state == "MINIMIZE") XIconifyWindow(display, window, DefaultScreen(display));
        else {
            XMapWindow(display, window); XEvent event{}; event.xclient.type = ClientMessage; event.xclient.window = window; event.xclient.format = 32;
            event.xclient.message_type = XInternAtom(display, "_NET_WM_STATE", False); event.xclient.data.l[0] = state == "MAXIMIZE" ? 1 : 0;
            event.xclient.data.l[1] = XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_VERT", False); event.xclient.data.l[2] = XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
            event.xclient.data.l[3] = 2; XSendEvent(display, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &event);
        }
        XSync(display, False);
        for (int attempt = 0; attempt < 12; ++attempt) {
            XWindowAttributes observed{};
            if (!XGetWindowAttributes(display, window, &observed) || reference.processCreatedAt != startedAt(reference.processId)
                || reference.title != caption(display, window) || reference.className != className(display, window))
                return fail("WINDOW_CHANGED", QStringLiteral("等待窗口状态时目标身份已变化"));
            const auto states = property(display, window, "_NET_WM_STATE", XA_ATOM);
            const auto vertical = XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_VERT", False), horizontal = XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
            bool hasVertical = false, hasHorizontal = false;
            for (int offset = 0; offset + int(sizeof(unsigned long)) <= states.size(); offset += sizeof(unsigned long)) {
                unsigned long atom = 0; std::memcpy(&atom, states.constData() + offset, sizeof(atom)); hasVertical |= atom == vertical; hasHorizontal |= atom == horizontal;
            }
            const bool minimized = observed.map_state != IsViewable, maximized = hasVertical && hasHorizontal;
            const bool verified = state == "MINIMIZE" ? minimized : state == "MAXIMIZE" ? !minimized && maximized : !minimized && !hasVertical && !hasHorizontal;
            if (verified) return done({{"windowId", id}, {"state", state}, {"minimized", minimized}, {"maximized", maximized}, {"effectVerified", true}, {"observedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}});
            QThread::msleep(20); XSync(display, False);
        }
        return {false, "WINDOW_STATE_PENDING", QStringLiteral("状态请求已发送，请重新观察确认；未将发送成功当成窗口已改变"), {{"windowId", id}, {"requestedState", state}}};
    }
    if (action == "desktop.activate_window") return activate(display, root, window) ? done({{"windowId", id}, {"foreground", true}, {"observedAt", at}}) : fail("WINDOW_ACTIVATION_DENIED", QStringLiteral("窗口管理器未允许激活目标"));
    if (geometry != reference.geometry || info.map_state != IsViewable) return fail("WINDOW_GEOMETRY_CHANGED", QStringLiteral("窗口已移动/缩放/隐藏，请重新观察后再输入"));
    if (number(display, root, "_NET_ACTIVE_WINDOW", XA_WINDOW) != window) return fail("WINDOW_NOT_FOREGROUND", QStringLiteral("输入前必须先激活观察到的窗口"));
    int eventBase = 0, errorBase = 0, major = 0, minor = 0;
    if (!XTestQueryExtension(display, &eventBase, &errorBase, &major, &minor)) return fail("XTEST_UNAVAILABLE", QStringLiteral("X11 未提供 XTEST 输入扩展"));
    const auto key = [&](KeySym symbol, bool press) { const auto code = XKeysymToKeycode(display, symbol); return code && XTestFakeKeyEvent(display, code, press, CurrentTime); };
    Window pointerRoot = 0, pointerChild = 0; int rootX = 0, rootY = 0, childX = 0, childY = 0; unsigned int modifiers = 0;
    unsigned int ignoredModifiers = 0;
    if (auto mapping = XGetModifierMapping(display)) {
        const auto numLock = XKeysymToKeycode(display, XK_Num_Lock);
        for (int modifier = 0; numLock && modifier < 8; ++modifier)
            for (int index = 0; index < mapping->max_keypermod; ++index)
                if (mapping->modifiermap[modifier * mapping->max_keypermod + index] == numLock) ignoredModifiers |= (1U << modifier);
        XFreeModifiermap(mapping);
    }
    if (!XQueryPointer(display, root, &pointerRoot, &pointerChild, &rootX, &rootY, &childX, &childY, &modifiers)
        || (modifiers & ~ignoredModifiers & (ShiftMask | LockMask | ControlMask | Mod1Mask | Mod2Mask | Mod3Mask | Mod4Mask | Mod5Mask | Button1Mask | Button2Mask | Button3Mask)))
        return fail("DESKTOP_INPUT_BUSY", QStringLiteral("检测到按住的修饰键或鼠标按键，请释放后重试"));
    if (action == "desktop.press_key") {
        const QHash<QString, KeySym> keys{{"ENTER", XK_Return}, {"TAB", XK_Tab}, {"ESCAPE", XK_Escape}, {"BACKSPACE", XK_BackSpace}, {"DELETE", XK_Delete},
            {"UP", XK_Up}, {"DOWN", XK_Down}, {"LEFT", XK_Left}, {"RIGHT", XK_Right}, {"HOME", XK_Home}, {"END", XK_End}, {"PAGE_UP", XK_Page_Up}, {"PAGE_DOWN", XK_Page_Down}};
        const auto symbol = keys.value(payload.value("key").toString()); if (!key(symbol, true) || !key(symbol, false)) return fail("KEY_MAPPING_UNAVAILABLE", QStringLiteral("当前键盘映射缺少此按键"));
    } else if (action == "desktop.type_text") {
        // Use existing layout mappings only: do not rewrite the user's global
        // keyboard map or clipboard. Unmapped Unicode is explicitly unsupported.
        struct Stroke { KeyCode code; bool shift; }; QList<Stroke> strokes;
        for (auto point : payload.value("text").toString().toUcs4()) {
            const KeySym symbol = point <= 0xff ? KeySym(point) : KeySym(0x01000000 | point); const auto code = XKeysymToKeycode(display, symbol);
            bool found = false;
            for (int level = 0; code && level < 2; ++level) if (XkbKeycodeToKeysym(display, code, 0, level) == symbol) { strokes.append({code, level == 1}); found = true; break; }
            if (!found) return fail("TEXT_LAYOUT_UNSUPPORTED", QStringLiteral("当前 X11 键盘布局无法直接输入该 Unicode 字符；未修改系统键盘映射"));
        }
        for (const auto &stroke : strokes) { if (stroke.shift) key(XK_Shift_L, true); XTestFakeKeyEvent(display, stroke.code, True, CurrentTime); XTestFakeKeyEvent(display, stroke.code, False, CurrentTime); if (stroke.shift) key(XK_Shift_L, false); }
    } else {
        const int x = payload.value("x").toInt(), y = payload.value("y").toInt();
        if (x >= info.width || y >= info.height) return fail("WINDOW_POINT_OUTSIDE", QStringLiteral("坐标不在观察到的客户区内"));
        XTestFakeMotionEvent(display, DefaultScreen(display), geometry.value("x").toInt() + x, geometry.value("y").toInt() + y, CurrentTime);
        XSync(display, False);
        // Confirm the pointer is over this top-level WM frame, not an overlay.
        Window outer = window;
        for (int i = 0; i < 32; ++i) {
            Window ownerRoot = 0, parent = 0, *children = nullptr; unsigned int childrenCount = 0;
            const bool queried = XQueryTree(display, outer, &ownerRoot, &parent, &children, &childrenCount);
            if (children) XFree(children);
            if (!queried || parent == 0) return fail("WINDOW_CHANGED", QStringLiteral("鼠标目标层级已变化"));
            if (parent == root) break; outer = parent;
        }
        if (!XQueryPointer(display, root, &pointerRoot, &pointerChild, &rootX, &rootY, &childX, &childY, &modifiers) || pointerChild != outer)
            return fail("WINDOW_OCCLUDED", QStringLiteral("目标坐标被其他窗口遮挡，未点击"));
        const auto kind = payload.value("kind").toString();
        if (action == "desktop.click_window" || kind == "DOUBLE_CLICK") {
            const int clicks = kind == "DOUBLE_CLICK" ? 2 : 1; for (int i = 0; i < clicks; ++i) { XTestFakeButtonEvent(display, 1, True, CurrentTime); XTestFakeButtonEvent(display, 1, False, CurrentTime); }
        } else if (kind == "SCROLL") {
            const int steps = payload.value("steps").toInt(), button = steps > 0 ? 4 : 5;
            for (int i = 0; i < qAbs(steps); ++i) { XTestFakeButtonEvent(display, button, True, CurrentTime); XTestFakeButtonEvent(display, button, False, CurrentTime); }
        }
    }
    XSync(display, False);
    if (xError) return fail("X11_OPERATION_FAILED", QStringLiteral("X11 拒绝了输入请求"));
    return done({{"windowId", id}, {"inputSent", true}, {"effectVerified", false}, {"observedAt", at}});
}
