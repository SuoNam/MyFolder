#include "desktopagenthost.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QSysInfo>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

DesktopAgentHost::DesktopAgentHost(QObject *parent)
    : QObject(parent)
{
    connect(&m_ipc, &AgentIpcServer::requestReceived,
            this, &DesktopAgentHost::handleRequest);
}

bool DesktopAgentHost::start(const QString &serverName, const QByteArray &secret)
{
    return m_ipc.start(serverName, secret);
}

void DesktopAgentHost::handleRequest(QLocalSocket *socket, const QString &requestId,
                                     const QString &action, const QJsonObject &payload)
{
    if (action == "desktop.session.info" || action == "desktop.ping") {
        m_ipc.sendResponse(socket, requestId, true, "OK",
                           tr("Desktop Agent 图形会话正常"), sessionInfo());
        return;
    }
    if (action == "desktop.list_displays" || action == "desktop.capture_display" || action == "desktop.list_windows"
            || action == "desktop.activate_window" || action == "desktop.set_window_state"
            || action == "desktop.click_window" || action == "desktop.type_text"
            || action == "desktop.press_key" || action == "desktop.mouse_action"
            || action == "ui.snapshot_tree" || action == "ui.find_controls") {
        const auto result = m_windows.execute(action, payload);
        m_ipc.sendResponse(socket, requestId, result.ok, result.code, result.message, result.data);
        return;
    }
    if (action == "desktop.open") {
        const QString targetType = payload.value("targetType").toString().trimmed().toUpper();
        const QString target = payload.value("target").toString().trimmed();
        const QString application = payload.value("application").toString().trimmed();
        const QString workingDirectory = payload.value("workingDirectory").toString().trimmed();
        const QString harnessPolicy = payload.value("harnessPolicy").toString().trimmed().toUpper();
        const QJsonArray argumentValues = payload.value("arguments").toArray();
        const bool customApplication = !application.isEmpty();
        if (!QSet<QString>{"FILE", "DIRECTORY", "URL"}.contains(targetType)
                || target.isEmpty() || target.size() > 2048
                || target.contains(QChar::Null) || target.contains('\r') || target.contains('\n')
                || application.size() > 1024 || application.contains(QChar::Null)
                || argumentValues.size() > 128
                || (customApplication && harnessPolicy != "FULL_ACCESS")
                || (!customApplication && (!argumentValues.isEmpty() || !workingDirectory.isEmpty()))) {
            m_ipc.sendResponse(socket, requestId, false, "DESKTOP_OPEN_INVALID",
                               tr("Desktop Agent 拒绝了无效或越权的打开请求"));
            return;
        }
        if (targetType == "FILE" && (!QFileInfo(target).isFile() || QFileInfo(target).isSymLink())) {
            m_ipc.sendResponse(socket, requestId, false, "DESKTOP_TARGET_INVALID",
                               tr("要打开的文件不存在、不是普通文件或是符号链接"));
            return;
        }
        if (targetType == "FILE" && harnessPolicy != "FULL_ACCESS") {
            const QSet<QString> standardFileExtensions{
                "txt", "md", "log", "json", "yaml", "yml", "xml", "csv", "tsv", "pdf",
                "png", "jpg", "jpeg", "gif", "webp", "bmp", "doc", "docx", "xls", "xlsx",
                "ppt", "pptx", "odt", "ods", "odp", "c", "cc", "cpp", "h", "hpp", "java",
                "go", "rs", "toml", "ini", "conf"
            };
            if (!standardFileExtensions.contains(QFileInfo(target).suffix().toLower())) {
                m_ipc.sendResponse(socket, requestId, false, "FILE_TYPE_POLICY_DENIED",
                                   tr("Standard 模式拒绝通过默认关联打开可执行、脚本或未知文件类型"));
                return;
            }
        }
        if (targetType == "DIRECTORY" && (!QFileInfo(target).isDir() || QFileInfo(target).isSymLink())) {
            m_ipc.sendResponse(socket, requestId, false, "DESKTOP_TARGET_INVALID",
                               tr("要打开的目录不存在、不是目录或是符号链接"));
            return;
        }
        if (targetType == "URL") {
            const QUrl url(target, QUrl::StrictMode);
            const QString scheme = url.scheme().toLower();
            if (!url.isValid() || scheme.isEmpty()
                    || ((scheme == "http" || scheme == "https") && url.host().isEmpty())
                    || (harnessPolicy != "FULL_ACCESS" && scheme != "http" && scheme != "https")
                    || scheme == "file" || scheme == "data" || scheme == "javascript") {
                m_ipc.sendResponse(socket, requestId, false, "URL_POLICY_DENIED",
                                   tr("Desktop Agent 拒绝了无效或不受策略允许的 URL"));
                return;
            }
        }
        if (!workingDirectory.isEmpty() && !QFileInfo(workingDirectory).isDir()) {
            m_ipc.sendResponse(socket, requestId, false, "WORKING_DIRECTORY_INVALID",
                               tr("指定应用的工作目录不存在"));
            return;
        }
        QStringList arguments;
        for (const QJsonValue &value : argumentValues) {
            const QString argument = value.toString();
            if (!value.isString() || argument.size() > 4096 || argument.contains(QChar::Null)) {
                m_ipc.sendResponse(socket, requestId, false, "DESKTOP_OPEN_INVALID",
                                   tr("指定应用的参数无效"));
                return;
            }
            arguments.append(argument);
        }
        qint64 processId = 0;
        bool launched = false;
        QString launchError;
        if (customApplication) {
            arguments.append(target);
            launched = QProcess::startDetached(application, arguments,
                    workingDirectory.isEmpty() ? QDir::homePath() : workingDirectory, &processId);
            if (!launched) launchError = tr("指定应用未能启动");
        } else {
#ifdef Q_OS_WIN
            const std::wstring nativeTarget = target.toStdWString();
            SHELLEXECUTEINFOW info{};
            info.cbSize = sizeof(info);
            info.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
            info.lpVerb = L"open";
            info.lpFile = nativeTarget.c_str();
            info.nShow = SW_SHOWNORMAL;
            launched = ShellExecuteExW(&info);
            if (launched && info.hProcess) {
                processId = static_cast<qint64>(GetProcessId(info.hProcess));
                CloseHandle(info.hProcess);
            }
            if (!launched) launchError = tr("系统默认应用打开失败（Windows 错误 %1）").arg(GetLastError());
#else
            launched = QProcess::startDetached("xdg-open", {target}, QDir::homePath(), &processId);
            if (!launched) launchError = tr("无法启动 xdg-open；请确认图形会话和桌面工具可用");
#endif
        }
        if (!launched) {
            m_ipc.sendResponse(socket, requestId, false, "DESKTOP_OPEN_FAILED", launchError,
                               QJsonObject{{"targetType", targetType}, {"target", target}});
            return;
        }
        m_ipc.sendResponse(socket, requestId, true, "OK", tr("已在交互式桌面发起打开"),
                           QJsonObject{{"targetType", targetType}, {"target", target},
                                       {"application", application},
                                       {"defaultApplication", !customApplication},
                                       {"processId", processId}, {"launched", true}});
        return;
    }
    m_ipc.sendResponse(socket, requestId, false, "IPC_ACTION_UNSUPPORTED",
                       tr("Desktop Agent 不支持该动作"));
}

QJsonObject DesktopAgentHost::sessionInfo() const
{
    const QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    QString sessionType;
    bool interactive = true;
#ifdef Q_OS_WIN
    sessionType = QStringLiteral("WINDOWS_INTERACTIVE");
#else
    sessionType = environment.value("XDG_SESSION_TYPE").trimmed().toUpper();
    if (sessionType.isEmpty()) sessionType = environment.contains("WAYLAND_DISPLAY")
            ? QStringLiteral("WAYLAND") : QStringLiteral("X11");
    interactive = geteuid() != 0 && (!environment.value("DISPLAY").isEmpty() || !environment.value("WAYLAND_DISPLAY").isEmpty());
    if (!interactive) sessionType = QStringLiteral("BACKGROUND");
#endif
    return QJsonObject{
        {"state", "ONLINE"},
        {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
        {"sessionId", currentSessionId()},
        {"sessionType", sessionType},
        {"interactive", interactive},
        {"osExecutor", actualOsExecutor()},
        {"kernelType", QSysInfo::kernelType()},
        {"startedAt", m_startedAt.toString(Qt::ISODateWithMs)},
        {"capabilities", QJsonArray::fromStringList(interactive ? QStringList{"desktop.open"}
                                                  + DesktopWindowAdapter::capabilities() : QStringList())}
    };
}

QString DesktopAgentHost::actualOsExecutor()
{
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return QStringLiteral("UNKNOWN");
    DWORD size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    QByteArray storage(static_cast<qsizetype>(size), Qt::Uninitialized);
    if (!GetTokenInformation(token, TokenIntegrityLevel, storage.data(), size, &size)) {
        CloseHandle(token);
        return QStringLiteral("UNKNOWN");
    }
    const auto label = reinterpret_cast<TOKEN_MANDATORY_LABEL *>(storage.data());
    const DWORD count = *GetSidSubAuthorityCount(label->Label.Sid);
    const DWORD rid = *GetSidSubAuthority(label->Label.Sid, count - 1);
    CloseHandle(token);
    if (rid >= SECURITY_MANDATORY_SYSTEM_RID) return QStringLiteral("SYSTEM_SERVICE");
    if (rid >= SECURITY_MANDATORY_HIGH_RID) return QStringLiteral("ADMIN_SESSION");
    return QStringLiteral("USER");
#else
    return geteuid() == 0 ? QStringLiteral("ROOT_SESSION") : QStringLiteral("USER");
#endif
}

QString DesktopAgentHost::currentSessionId()
{
#ifdef Q_OS_WIN
    DWORD sessionId = 0;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId)) return QString::number(sessionId);
    return QStringLiteral("UNKNOWN");
#else
    const QString id = qEnvironmentVariable("XDG_SESSION_ID");
    return id.isEmpty() ? QString::number(getsid(0)) : id;
#endif
}
