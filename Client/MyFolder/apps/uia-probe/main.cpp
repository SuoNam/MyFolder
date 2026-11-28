#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#ifdef Q_OS_WIN
#include <windows.h>
#include <uiautomationclient.h>
#include <wtsapi32.h>
#include <deque>
#endif

#include <cstdio>

namespace {
void respond(const QJsonObject &value)
{
    QFile output;
    if (output.open(stdout, QIODevice::WriteOnly)) {
        output.write(QJsonDocument(value).toJson(QJsonDocument::Compact));
        output.flush();
    }
}
QJsonObject failure(const char *code, const QString &message)
{ return {{"ok", false}, {"code", code}, {"message", message}}; }

#ifdef Q_OS_WIN
QString windowTitle(HWND window)
{
    wchar_t buffer[1025]{};
    GetWindowTextW(window, buffer, 1025);
    return QString::fromWCharArray(buffer);
}
QString windowClass(HWND window)
{
    wchar_t buffer[257]{};
    GetClassNameW(window, buffer, 257);
    return QString::fromWCharArray(buffer);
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
QString objectName(HANDLE object)
{
    wchar_t name[256]{};
    DWORD bytes = 0;
    return GetUserObjectInformationW(object, UOI_NAME, name, sizeof(name), &bytes)
            ? QString::fromWCharArray(name) : QString();
}
bool interactiveDesktop()
{
    DWORD sessionId = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) || !sessionId) return false;
    LPWSTR state = nullptr;
    DWORD bytes = 0;
    const bool queried = WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId,
                                                      WTSConnectState, &state, &bytes);
    const bool active = queried && bytes >= sizeof(WTS_CONNECTSTATE_CLASS)
            && *reinterpret_cast<WTS_CONNECTSTATE_CLASS *>(state) == WTSActive;
    if (state) WTSFreeMemory(state);
    if (!active || objectName(GetProcessWindowStation()).compare("WinSta0", Qt::CaseInsensitive)) return false;
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return false;
    const QString name = objectName(input);
    CloseDesktop(input);
    return name.compare("Default", Qt::CaseInsensitive) == 0
            && name == objectName(GetThreadDesktop(GetCurrentThreadId()));
}
QString readBstr(HRESULT (STDMETHODCALLTYPE IUIAutomationElement::*getter)(BSTR *),
                 IUIAutomationElement *element)
{
    BSTR value = nullptr;
    const HRESULT hr = (element->*getter)(&value);
    const QString result = SUCCEEDED(hr) && value
            ? QString::fromWCharArray(value, int(SysStringLen(value))).left(128) : QString();
    if (value) SysFreeString(value);
    return result;
}
QJsonObject describe(IUIAutomationElement *element, int index, int parent, int depth)
{
    CONTROLTYPEID type = 0;
    WINBOOL enabled = FALSE;
    WINBOOL offscreen = FALSE;
    RECT bounds{};
    element->get_CurrentControlType(&type);
    element->get_CurrentIsEnabled(&enabled);
    element->get_CurrentIsOffscreen(&offscreen);
    const bool hasBounds = SUCCEEDED(element->get_CurrentBoundingRectangle(&bounds));
    QJsonObject item{{"index", index}, {"parentIndex", parent}, {"depth", depth},
                     {"name", readBstr(&IUIAutomationElement::get_CurrentName, element)},
                     {"automationId", readBstr(&IUIAutomationElement::get_CurrentAutomationId, element)},
                     {"controlType", int(type)}, {"enabled", bool(enabled)}, {"offscreen", bool(offscreen)}};
    if (hasBounds) item.insert("bounds", QJsonObject{{"x", int(bounds.left)}, {"y", int(bounds.top)},
                                                  {"width", int(bounds.right - bounds.left)},
                                                  {"height", int(bounds.bottom - bounds.top)}});
    return item;
}
#endif
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
#ifndef Q_OS_WIN
    respond(failure("PLATFORM_UNSUPPORTED", QStringLiteral("UI Automation 仅支持 Windows")));
    return 0;
#else
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly)) return 1;
    const QByteArray raw = input.read(8193);
    if (raw.size() > 8192) {
        respond(failure("UIA_REQUEST_INVALID", QStringLiteral("UIA 请求超过大小上限")));
        return 0;
    }
    const QJsonDocument document = QJsonDocument::fromJson(raw);
    if (!document.isObject()) {
        respond(failure("UIA_REQUEST_INVALID", QStringLiteral("UIA 请求格式无效")));
        return 0;
    }
    const QJsonObject request = document.object();
    bool handleOk = false, createdOk = false;
    const quintptr rawHandle = quintptr(request.value("handle").toString().toULongLong(&handleOk, 16));
    const quint64 created = request.value("createdAt").toString().toULongLong(&createdOk, 10);
    const DWORD expectedPid = DWORD(request.value("processId").toInteger());
    const int maxDepth = request.value("maxDepth").toInt();
    const int maxNodes = request.value("maxNodes").toInt();
    const bool findMode = request.value("mode").toString() == "find";
    const QString wantedName = request.value("name").toString();
    const QString wantedId = request.value("automationId").toString();
    const int wantedType = request.value("controlType").toInt();
    const int maxMatches = request.value("maxMatches").toInt();
    HWND window = reinterpret_cast<HWND>(rawHandle);
    DWORD actualPid = 0;
    GetWindowThreadProcessId(window, &actualPid);
    if (!handleOk || !createdOk || !rawHandle || !expectedPid || actualPid != expectedPid
            || !created || processCreatedAt(actualPid) != created
            || !IsWindowVisible(window) || windowTitle(window) != request.value("title").toString()
            || windowClass(window) != request.value("className").toString()
            || maxDepth < 0 || maxDepth > (findMode ? 8 : 3)
            || maxNodes < 1 || maxNodes > (findMode ? 256 : 64)
            || (findMode && (maxMatches < 1 || maxMatches > 8
                || (wantedName.isEmpty() && wantedId.isEmpty())
                || wantedName.size() > 128 || wantedId.size() > 128
                || wantedName.contains(QChar::Null) || wantedId.contains(QChar::Null)
                || (request.contains("controlType") && (wantedType < 50000 || wantedType > 50200))))) {
        respond(failure("WINDOW_CHANGED", QStringLiteral("UIA 查询前窗口身份或参数已变化")));
        return 0;
    }
    if (!interactiveDesktop()) {
        respond(failure("PLATFORM_SECURE_DESKTOP_UNAVAILABLE", QStringLiteral("当前桌面不可访问")));
        return 0;
    }
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized)) {
        respond(failure("UIA_UNAVAILABLE", QStringLiteral("无法初始化 UI Automation COM 环境")));
        return 0;
    }
    IUIAutomation *automation = nullptr;
    IUIAutomationTreeWalker *walker = nullptr;
    IUIAutomationElement *root = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IUIAutomation, reinterpret_cast<void **>(&automation));
    if (SUCCEEDED(hr)) hr = automation->ElementFromHandle(window, &root);
    if (SUCCEEDED(hr)) hr = automation->get_ControlViewWalker(&walker);
    if (FAILED(hr) || !root || !walker) {
        if (root) root->Release();
        if (walker) walker->Release();
        if (automation) automation->Release();
        CoUninitialize();
        respond(failure("UIA_UNAVAILABLE", QStringLiteral("目标窗口未提供可读取的 UI Automation 控件树")));
        return 0;
    }
    struct Pending { IUIAutomationElement *element; int parent; int depth; };
    std::deque<Pending> pending{{root, -1, 0}};
    QJsonArray nodes;
    bool truncated = false;
    int visited = 0;
    while (!pending.empty() && visited < maxNodes) {
        Pending current = pending.front();
        pending.pop_front();
        const int index = visited++;
        const QJsonObject item = describe(current.element, index, current.parent, current.depth);
        if (!findMode || ((wantedName.isEmpty() || item.value("name").toString() == wantedName)
                && (wantedId.isEmpty() || item.value("automationId").toString() == wantedId)
                && (!wantedType || item.value("controlType").toInt() == wantedType)))
            nodes.append(item);
        if (current.depth < maxDepth) {
            IUIAutomationElement *child = nullptr;
            if (SUCCEEDED(walker->GetFirstChildElement(current.element, &child))) {
                while (child) {
                    if (visited + int(pending.size()) >= maxNodes) {
                        truncated = true;
                        child->Release();
                        break;
                    }
                    IUIAutomationElement *next = nullptr;
                    walker->GetNextSiblingElement(child, &next);
                    pending.push_back({child, index, current.depth + 1});
                    child = next;
                }
            }
        }
        current.element->Release();
        if (findMode && nodes.size() >= maxMatches) {
            if (!pending.empty()) truncated = true;
            break;
        }
    }
    if (!pending.empty()) truncated = true;
    for (const Pending &item : pending) item.element->Release();
    walker->Release();
    automation->Release();
    CoUninitialize();
    if (!interactiveDesktop() || !IsWindow(window) || processCreatedAt(actualPid) != created
            || windowTitle(window) != request.value("title").toString()) {
        respond(failure("WINDOW_CHANGED", QStringLiteral("UIA 查询期间桌面或目标窗口发生变化")));
        return 0;
    }
    QJsonObject data{{findMode ? "matches" : "nodes", nodes}, {"truncated", truncated},
                     {"maxDepth", maxDepth}, {"maxNodes", maxNodes}, {"visitedNodes", visited}};
    respond({{"ok", true}, {"code", "OK"},
             {"message", findMode ? QStringLiteral("已完成有界 UIA 控件查找")
                                  : QStringLiteral("已读取有限 UIA 控件树")},
             {"data", data}});
    return 0;
#endif
}
