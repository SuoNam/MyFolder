#include "agentruntime.h"
#include "libs/desktop/desktopwindowadapter.h"
#include "libs/execution/taskprocess.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QSysInfo>
#include <QThread>
#include <QUrl>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <functional>

#ifdef Q_OS_WIN
#include <windows.h>
#include <softpub.h>
#include <wintrust.h>
#include <tlhelp32.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <unistd.h>
#endif

namespace {
QString statePath()
{
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(directory);
    return QDir(directory).filePath("agent-runtime-v2.json");
}

QByteArray quoted(const QString &value)
{
    QByteArray json = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return json.mid(1, json.size() - 2);
}

#ifdef Q_OS_WIN
struct GracefulCloseContext
{
    DWORD pid = 0;
    bool requested = false;
};

BOOL CALLBACK requestWindowClose(HWND window, LPARAM value)
{
    auto *context = reinterpret_cast<GracefulCloseContext *>(value);
    DWORD ownerPid = 0;
    GetWindowThreadProcessId(window, &ownerPid);
    if (ownerPid != context->pid || !IsWindow(window)) return TRUE;
    PostMessageW(window, WM_CLOSE, 0, 0);
    context->requested = true;
    return TRUE;
}
#endif

QJsonArray listSystemProcesses(const QString &nameFilter, int limit, QString *error)
{
    QJsonArray result;
#ifdef Q_OS_WIN
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        *error = QObject::tr("无法创建系统进程快照（Windows 错误 %1）").arg(GetLastError());
        return result;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot, &entry)) {
        *error = QObject::tr("无法读取系统进程快照（Windows 错误 %1）").arg(GetLastError());
        CloseHandle(snapshot);
        return result;
    }
    do {
        const QString name = QString::fromWCharArray(entry.szExeFile);
        if (!nameFilter.isEmpty() && !name.contains(nameFilter, Qt::CaseInsensitive)) continue;
        result.append(QJsonObject{{"pid", static_cast<double>(entry.th32ProcessID)},
                                  {"parentPid", static_cast<double>(entry.th32ParentProcessID)},
                                  {"name", name},
                                  {"current", entry.th32ProcessID == GetCurrentProcessId()}});
    } while (result.size() < limit && Process32NextW(snapshot, &entry));
    CloseHandle(snapshot);
#else
    QDir proc("/proc");
    const QFileInfoList entries = proc.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot,
                                                      QDir::Name);
    for (const QFileInfo &entry : entries) {
        bool numeric = false;
        const qint64 pid = entry.fileName().toLongLong(&numeric);
        if (!numeric || pid <= 0) continue;
        QFile status(entry.filePath() + "/status");
        if (!status.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        QString name;
        qint64 parentPid = 0;
        const QStringList lines = QString::fromUtf8(status.readAll()).split('\n');
        for (const QString &line : lines) {
            if (line.startsWith("Name:")) name = line.mid(5).trimmed();
            else if (line.startsWith("PPid:")) parentPid = line.mid(5).trimmed().toLongLong();
        }
        if (!nameFilter.isEmpty() && !name.contains(nameFilter, Qt::CaseInsensitive)) continue;
        QString executable = QFileInfo(entry.filePath() + "/exe").symLinkTarget();
        result.append(QJsonObject{{"pid", static_cast<double>(pid)},
                                  {"parentPid", static_cast<double>(parentPid)},
                                  {"name", name}, {"executable", executable},
                                  {"current", pid == static_cast<qint64>(getpid())}});
        if (result.size() >= limit) break;
    }
#endif
    return result;
}

bool terminateSystemProcess(qint64 pid, bool force, QString *code, QString *message)
{
    if (pid <= 0 || pid == QCoreApplication::applicationPid()
#ifdef Q_OS_WIN
            || pid <= 4
#else
            || pid == 1
#endif
    ) {
        *code = "PROTECTED_PROCESS";
        *message = QObject::tr("拒绝终止 Agent 自身或系统关键进程");
        return false;
    }
#ifdef Q_OS_WIN
    if (!force) {
        GracefulCloseContext context{static_cast<DWORD>(pid), false};
        EnumWindows(requestWindowClose, reinterpret_cast<LPARAM>(&context));
        if (context.requested) return true;
        *code = "GRACEFUL_TERMINATION_UNAVAILABLE";
        *message = QObject::tr("目标进程没有可请求关闭的顶层窗口；可选择强制结束");
        return false;
    }
    HANDLE process = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, static_cast<DWORD>(pid));
    if (!process) {
        *code = GetLastError() == ERROR_ACCESS_DENIED ? "PROCESS_ACCESS_DENIED" : "PROCESS_NOT_FOUND";
        *message = QObject::tr("无法打开目标进程（Windows 错误 %1）").arg(GetLastError());
        return false;
    }
    const BOOL terminated = TerminateProcess(process, 1);
    const DWORD lastError = terminated ? ERROR_SUCCESS : GetLastError();
    CloseHandle(process);
    if (!terminated) {
        *code = "PROCESS_TERMINATE_FAILED";
        *message = QObject::tr("强制结束进程失败（Windows 错误 %1）").arg(lastError);
        return false;
    }
    return true;
#else
    const int signal = force ? SIGKILL : SIGTERM;
    if (::kill(static_cast<pid_t>(pid), signal) == 0) return true;
    *code = errno == EPERM ? "PROCESS_ACCESS_DENIED"
                           : errno == ESRCH ? "PROCESS_NOT_FOUND" : "PROCESS_TERMINATE_FAILED";
    *message = QObject::tr("结束进程失败：%1").arg(QString::fromLocal8Bit(std::strerror(errno)));
    return false;
#endif
}

struct ServiceOperationResult
{
    bool ok = false;
    QString code;
    QString message;
    QJsonObject data;
};

const QStringList &supportedEnvironmentTools()
{
    static const QStringList tools{
        "GIT", "CMAKE", "NINJA", "MAKE", "MSBUILD", "DOTNET", "JAVA", "JAVAC",
        "NODE", "NPM", "PYTHON", "CARGO", "RUSTC", "GO", "MAVEN", "GRADLE", "QMAKE"
    };
    return tools;
}

QStringList buildToolCandidates(const QString &tool)
{
    const QString normalized = tool.toUpper();
#ifdef Q_OS_WIN
    if (normalized == "MAKE") return {"mingw32-make.exe", "nmake.exe", "make.exe"};
    if (normalized == "MSBUILD") return {"MSBuild.exe", "msbuild.exe"};
    if (normalized == "MAVEN") return {"mvn.cmd", "mvn.exe"};
    if (normalized == "GRADLE") return {"gradle.bat", "gradle.exe"};
    if (normalized == "NPM") return {"npm.cmd", "npm.exe"};
    const QHash<QString, QString> executables{
        {"GIT", "git.exe"}, {"CMAKE", "cmake.exe"}, {"NINJA", "ninja.exe"},
        {"DOTNET", "dotnet.exe"}, {"JAVA", "java.exe"}, {"JAVAC", "javac.exe"},
        {"NODE", "node.exe"}, {"PYTHON", "python.exe"}, {"CARGO", "cargo.exe"},
        {"RUSTC", "rustc.exe"}, {"GO", "go.exe"}, {"QMAKE", "qmake.exe"}
    };
#else
    if (normalized == "MAKE") return {"make", "gmake"};
    if (normalized == "MSBUILD") return {"msbuild"};
    if (normalized == "MAVEN") return {"mvn"};
    if (normalized == "GRADLE") return {"gradle"};
    const QHash<QString, QString> executables{
        {"GIT", "git"}, {"CMAKE", "cmake"}, {"NINJA", "ninja"}, {"DOTNET", "dotnet"},
        {"JAVA", "java"}, {"JAVAC", "javac"}, {"NODE", "node"}, {"NPM", "npm"},
        {"PYTHON", "python3"}, {"CARGO", "cargo"}, {"RUSTC", "rustc"}, {"GO", "go"},
        {"QMAKE", "qmake"}
    };
#endif
    const QString candidate = executables.value(normalized);
    return candidate.isEmpty() ? QStringList{} : QStringList{candidate};
}

QStringList buildToolVersionArguments(const QString &tool)
{
    const QString normalized = tool.toUpper();
    if (normalized == "JAVA") return {"-version"};
    if (normalized == "GO") return {"version"};
    if (normalized == "MSBUILD") return {"-version"};
    if (normalized == "QMAKE") return {"-query", "QT_VERSION"};
    return {"--version"};
}

QString locateBuildTool(const QString &tool)
{
    for (const QString &candidate : buildToolCandidates(tool)) {
        const QString executable = QStandardPaths::findExecutable(candidate);
        if (!executable.isEmpty()) return QFileInfo(executable).absoluteFilePath();
    }
    return {};
}

bool isDirectlyExecutableBuildTool(const QString &path)
{
#ifdef Q_OS_WIN
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix != "cmd" && suffix != "bat";
#else
    Q_UNUSED(path);
    return true;
#endif
}

ServiceOperationResult captureBuildEnvironment(const QString &workingDirectory,
                                               const QStringList &requestedTools,
                                               int probeTimeoutMs,
                                               const QString &authorityPreset,
                                               const QString &harnessPolicy,
                                               const QString &osExecutor)
{
    ServiceOperationResult result;
    QJsonArray tools;
    for (const QString &name : requestedTools) {
        const QString executable = locateBuildTool(name);
        QJsonObject item{{"name", name}, {"available", !executable.isEmpty()},
                         {"executable", executable},
                         {"directExecutionSupported", !executable.isEmpty()
                                 && isDirectlyExecutableBuildTool(executable)}};
        if (!executable.isEmpty() && isDirectlyExecutableBuildTool(executable)) {
            QProcess process;
            process.setProcessChannelMode(QProcess::MergedChannels);
            if (!workingDirectory.isEmpty()) process.setWorkingDirectory(workingDirectory);
            process.start(executable, buildToolVersionArguments(name), QIODevice::ReadOnly);
            if (!process.waitForStarted(std::min(probeTimeoutMs, 2000))) {
                item.insert("versionError", process.errorString());
            } else if (!process.waitForFinished(probeTimeoutMs)) {
                process.kill();
                process.waitForFinished(1000);
                item.insert("versionTimedOut", true);
            } else {
                const QString version = QString::fromLocal8Bit(process.readAll()).trimmed();
                item.insert("version", version.left(4096));
                item.insert("versionExitCode", process.exitCode());
            }
        }
        tools.append(item);
    }
    const QProcessEnvironment systemEnvironment = QProcessEnvironment::systemEnvironment();
    QJsonObject environment;
    for (const QString &name : {QStringLiteral("CC"), QStringLiteral("CXX"),
                                QStringLiteral("JAVA_HOME"), QStringLiteral("CMAKE_GENERATOR"),
                                QStringLiteral("VCPKG_ROOT"), QStringLiteral("QT_ROOT"),
                                QStringLiteral("NODE_ENV")}) {
        if (systemEnvironment.contains(name)) environment.insert(name, systemEnvironment.value(name));
    }
    result.ok = true;
    result.code = "OK";
    result.message = QObject::tr("构建环境快照采集完成");
    result.data = QJsonObject{
        {"capturedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"hostName", QHostInfo::localHostName()}, {"osName", QSysInfo::prettyProductName()},
        {"kernelType", QSysInfo::kernelType()}, {"kernelVersion", QSysInfo::kernelVersion()},
        {"cpuArchitecture", QSysInfo::currentCpuArchitecture()}, {"buildAbi", QSysInfo::buildAbi()},
        {"idealThreadCount", QThread::idealThreadCount()}, {"locale", QLocale::system().name()},
        {"workingDirectory", workingDirectory}, {"tools", tools}, {"environment", environment},
        {"authorityPreset", authorityPreset}, {"harnessPolicy", harnessPolicy},
        {"osExecutor", osExecutor}
    };
    return result;
}

struct ArtifactManifestInput
{
    QString relativePath;
    QString absolutePath;
    qint64 size = 0;
    qint64 modifiedMs = 0;
};

QJsonObject inspectArtifactSignature(const QString &path, bool enabled)
{
    if (!enabled) return QJsonObject{{"type", "NOT_CHECKED"}, {"status", "NOT_CHECKED"}};
    const QString suffix = QFileInfo(path).suffix().toLower();
#ifdef Q_OS_WIN
    const QSet<QString> authenticodeTypes{
        "exe", "dll", "sys", "msi", "msix", "msixbundle", "appx", "appxbundle", "cab", "cat"
    };
    if (!authenticodeTypes.contains(suffix)) {
        return QJsonObject{{"type", "NONE"}, {"status", "NOT_APPLICABLE"},
                           {"verifier", "WINDOWS_WINTRUST"}};
    }
    const std::wstring nativePath = QDir::toNativeSeparators(path).toStdWString();
    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = nativePath.c_str();
    WINTRUST_DATA trustData{};
    trustData.cbStruct = sizeof(trustData);
    trustData.dwUIChoice = WTD_UI_NONE;
    trustData.fdwRevocationChecks = WTD_REVOKE_NONE;
    trustData.dwUnionChoice = WTD_CHOICE_FILE;
    trustData.pFile = &fileInfo;
    trustData.dwStateAction = WTD_STATEACTION_VERIFY;
    trustData.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_SAFER_FLAG;
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG nativeStatus = WinVerifyTrust(nullptr, &policy, &trustData);
    trustData.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policy, &trustData);
    QString status;
    if (nativeStatus == ERROR_SUCCESS) status = "VALID";
    else if (nativeStatus == TRUST_E_NOSIGNATURE || nativeStatus == TRUST_E_SUBJECT_FORM_UNKNOWN
             || nativeStatus == TRUST_E_PROVIDER_UNKNOWN) status = "UNSIGNED";
    else status = "INVALID";
    return QJsonObject{{"type", "AUTHENTICODE"}, {"status", status},
                       {"verifier", "WINDOWS_WINTRUST_OFFLINE"},
                       {"nativeStatus", QString("0x%1").arg(
                            static_cast<quint32>(nativeStatus), 8, 16, QChar('0')).toUpper()}};
#else
    if (suffix == "deb" || suffix == "rpm" || suffix == "appimage"
            || QFileInfo(path + ".sig").exists() || QFileInfo(path + ".asc").exists()) {
        return QJsonObject{{"type", "PACKAGE_OR_DETACHED"}, {"status", "UNVERIFIED"},
                           {"verifier", "UNAVAILABLE"},
                           {"message", QObject::tr("当前 Linux Agent 尚未配置发行版包签名或公钥验证器")}};
    }
    return QJsonObject{{"type", "NONE"}, {"status", "NOT_APPLICABLE"},
                       {"verifier", "UNAVAILABLE"}};
#endif
}

ServiceOperationResult createArtifactManifest(
        const QString &rootDirectory, const QVector<ArtifactManifestInput> &inputs,
        bool includeSignature, bool requireValidSignature,
        const std::shared_ptr<std::atomic_bool> &cancelled,
        const std::function<void(qint64, qint64, const QString &)> &progress)
{
    ServiceOperationResult result;
    qint64 totalBytes = 0;
    for (const ArtifactManifestInput &input : inputs) totalBytes += input.size;
    qint64 processedBytes = 0;
    qint64 lastReportedBytes = 0;
    QJsonArray artifacts;
    for (const ArtifactManifestInput &input : inputs) {
        if (cancelled->load()) {
            result.code = "CANCELLED_BY_CONTROLLER";
            result.message = QObject::tr("制品清单任务已取消");
            result.data = QJsonObject{{"processedBytes", static_cast<double>(processedBytes)},
                                      {"totalBytes", static_cast<double>(totalBytes)},
                                      {"completedArtifacts", artifacts.size()}};
            return result;
        }
        QFile file(input.absolutePath);
        if (!file.open(QIODevice::ReadOnly)) {
            result.code = "ARTIFACT_READ_FAILED";
            result.message = QObject::tr("无法读取制品 %1：%2")
                    .arg(input.relativePath, file.errorString());
            return result;
        }
        QCryptographicHash hash(QCryptographicHash::Sha256);
        while (!file.atEnd()) {
            if (cancelled->load()) {
                file.close();
                result.code = "CANCELLED_BY_CONTROLLER";
                result.message = QObject::tr("制品清单任务已取消");
                result.data = QJsonObject{{"processedBytes", static_cast<double>(processedBytes)},
                                          {"totalBytes", static_cast<double>(totalBytes)},
                                          {"completedArtifacts", artifacts.size()}};
                return result;
            }
            const QByteArray chunk = file.read(1024 * 1024);
            if (chunk.isEmpty() && file.error() != QFile::NoError) {
                result.code = "ARTIFACT_READ_FAILED";
                result.message = QObject::tr("读取制品 %1 失败：%2")
                        .arg(input.relativePath, file.errorString());
                return result;
            }
            hash.addData(chunk);
            processedBytes += chunk.size();
            if (processedBytes - lastReportedBytes >= 8LL * 1024 * 1024) {
                lastReportedBytes = processedBytes;
                progress(processedBytes, totalBytes, input.relativePath);
            }
        }
        file.close();
        const QFileInfo after(input.absolutePath);
        if (!after.exists() || after.size() != input.size
                || after.lastModified().toMSecsSinceEpoch() != input.modifiedMs) {
            result.code = "ARTIFACT_CHANGED_DURING_HASH";
            result.message = QObject::tr("制品 %1 在计算哈希期间发生变化，清单未生成")
                    .arg(input.relativePath);
            return result;
        }
        const QJsonObject signature = inspectArtifactSignature(input.absolutePath, includeSignature);
        QJsonObject artifact{{"relativePath", input.relativePath},
                             {"absolutePath", input.absolutePath},
                             {"name", after.fileName()}, {"extension", after.suffix().toLower()},
                             {"size", static_cast<double>(input.size)},
                             {"modifiedAt", after.lastModified().toUTC().toString(Qt::ISODateWithMs)},
                             {"sha256", QString::fromLatin1(hash.result().toHex())},
                             {"signature", signature}};
        artifacts.append(artifact);
        progress(processedBytes, totalBytes, input.relativePath);
        if (requireValidSignature && signature.value("status").toString() != "VALID") {
            result.code = "ARTIFACT_SIGNATURE_REQUIRED";
            result.message = QObject::tr("制品 %1 没有通过有效签名验证").arg(input.relativePath);
            result.data = QJsonObject{{"artifact", artifact},
                                      {"completedArtifacts", artifacts.size()}};
            return result;
        }
    }
    QJsonObject digestSource{{"rootDirectory", rootDirectory}, {"artifacts", artifacts}};
    const QByteArray manifestDigest = QCryptographicHash::hash(
            QJsonDocument(digestSource).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256);
    result.ok = true;
    result.code = "OK";
    result.message = QObject::tr("制品清单生成完成");
    result.data = QJsonObject{{"manifestVersion", 1},
                              {"manifestSha256", QString::fromLatin1(manifestDigest.toHex())},
                              {"capturedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                              {"rootDirectory", rootDirectory}, {"artifacts", artifacts},
                              {"artifactCount", artifacts.size()},
                              {"totalBytes", static_cast<double>(totalBytes)},
                              {"signatureVerificationRequested", includeSignature},
                              {"validSignatureRequired", requireValidSignature}};
    return result;
}

QString normalizedServiceState(const QString &nativeState, const QString &subState = {})
{
    const QString active = nativeState.toLower();
    const QString sub = subState.toLower();
    if (active == "active") return "RUNNING";
    if (active == "inactive") return "STOPPED";
    if (active == "failed") return "FAILED";
    if (active == "activating") return "START_PENDING";
    if (active == "deactivating") return "STOP_PENDING";
    if (active == "reloading") return "RUNNING";
    if (sub == "paused") return "PAUSED";
    return active.isEmpty() ? QStringLiteral("UNKNOWN") : active.toUpper();
}

#ifdef Q_OS_WIN
QString windowsServiceState(DWORD state)
{
    switch (state) {
    case SERVICE_STOPPED: return "STOPPED";
    case SERVICE_START_PENDING: return "START_PENDING";
    case SERVICE_STOP_PENDING: return "STOP_PENDING";
    case SERVICE_RUNNING: return "RUNNING";
    case SERVICE_CONTINUE_PENDING: return "CONTINUE_PENDING";
    case SERVICE_PAUSE_PENDING: return "PAUSE_PENDING";
    case SERVICE_PAUSED: return "PAUSED";
    default: return "UNKNOWN";
    }
}

bool queryWindowsServiceStatus(SC_HANDLE service, SERVICE_STATUS_PROCESS *status,
                               QString *code, QString *message)
{
    DWORD bytesNeeded = 0;
    if (QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                             reinterpret_cast<LPBYTE>(status), sizeof(*status), &bytesNeeded)) {
        return true;
    }
    const DWORD error = GetLastError();
    *code = error == ERROR_ACCESS_DENIED ? "SERVICE_ACCESS_DENIED" : "SERVICE_QUERY_FAILED";
    *message = QObject::tr("查询 Windows 服务状态失败（错误 %1）").arg(error);
    return false;
}

bool waitForWindowsServiceState(SC_HANDLE service, DWORD expectedState, int timeoutMs,
                                SERVICE_STATUS_PROCESS *status, QString *code, QString *message)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (true) {
        if (!queryWindowsServiceStatus(service, status, code, message)) return false;
        if (status->dwCurrentState == expectedState) return true;
        if (elapsed.elapsed() >= timeoutMs) {
            *code = "SERVICE_CONTROL_TIMEOUT";
            *message = QObject::tr("等待 Windows 服务状态变化超时；当前状态为 %1")
                    .arg(windowsServiceState(status->dwCurrentState));
            return false;
        }
        const DWORD waitHint = status->dwWaitHint == 0 ? 200 : status->dwWaitHint / 10;
        QThread::msleep(std::clamp<DWORD>(waitHint, 100, 1000));
    }
}
#endif

ServiceOperationResult querySystemServices(const QString &query, const QString &stateFilter,
                                           const QString &scope, int limit)
{
    ServiceOperationResult result;
    QJsonArray services;
#ifdef Q_OS_WIN
    if (scope == "USER") {
        result.code = "SERVICE_SCOPE_UNSUPPORTED";
        result.message = QObject::tr("Windows SCM 不支持 USER scope；请使用 SYSTEM");
        return result;
    }
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (!manager) {
        const DWORD error = GetLastError();
        result.code = error == ERROR_ACCESS_DENIED ? "SERVICE_ACCESS_DENIED"
                                                   : "SERVICE_MANAGER_UNAVAILABLE";
        result.message = QObject::tr("无法打开 Windows 服务管理器（错误 %1）").arg(error);
        return result;
    }
    DWORD bytesNeeded = 0;
    DWORD serviceCount = 0;
    DWORD resumeHandle = 0;
    EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                          nullptr, 0, &bytesNeeded, &serviceCount, &resumeHandle, nullptr);
    const DWORD firstError = GetLastError();
    if (firstError != ERROR_MORE_DATA || bytesNeeded == 0) {
        CloseServiceHandle(manager);
        if (firstError == ERROR_SUCCESS) {
            result.ok = true;
            result.code = "OK";
            result.message = QObject::tr("Windows 服务列表为空");
            result.data = QJsonObject{{"services", services}, {"count", 0},
                                      {"truncated", false}, {"platform", "WINDOWS"}};
            return result;
        }
        result.code = "SERVICE_LIST_FAILED";
        result.message = QObject::tr("读取 Windows 服务列表大小失败（错误 %1）").arg(firstError);
        return result;
    }
    QByteArray buffer(static_cast<qsizetype>(bytesNeeded), Qt::Uninitialized);
    resumeHandle = 0;
    if (!EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                               reinterpret_cast<LPBYTE>(buffer.data()), bytesNeeded,
                               &bytesNeeded, &serviceCount, &resumeHandle, nullptr)) {
        const DWORD error = GetLastError();
        CloseServiceHandle(manager);
        result.code = "SERVICE_LIST_FAILED";
        result.message = QObject::tr("枚举 Windows 服务失败（错误 %1）").arg(error);
        return result;
    }
    auto *entries = reinterpret_cast<ENUM_SERVICE_STATUS_PROCESSW *>(buffer.data());
    int matched = 0;
    for (DWORD index = 0; index < serviceCount; ++index) {
        const QString name = QString::fromWCharArray(entries[index].lpServiceName);
        const QString displayName = QString::fromWCharArray(entries[index].lpDisplayName);
        const QString state = windowsServiceState(entries[index].ServiceStatusProcess.dwCurrentState);
        if (!query.isEmpty() && !name.contains(query, Qt::CaseInsensitive)
                && !displayName.contains(query, Qt::CaseInsensitive)) continue;
        if (stateFilter != "ALL" && state != stateFilter) continue;
        matched++;
        if (services.size() >= limit) continue;
        const DWORD controls = entries[index].ServiceStatusProcess.dwControlsAccepted;
        services.append(QJsonObject{{"name", name}, {"displayName", displayName},
                                    {"state", state},
                                    {"nativeState", static_cast<int>(entries[index].ServiceStatusProcess.dwCurrentState)},
                                    {"processId", static_cast<double>(entries[index].ServiceStatusProcess.dwProcessId)},
                                    {"scope", "SYSTEM"}, {"platform", "WINDOWS"},
                                    {"canStop", (controls & SERVICE_ACCEPT_STOP) != 0},
                                    {"canPause", (controls & SERVICE_ACCEPT_PAUSE_CONTINUE) != 0},
                                    {"protected", name.compare("MyFolderAgentService", Qt::CaseInsensitive) == 0}});
    }
    CloseServiceHandle(manager);
    result.ok = true;
    result.code = "OK";
    result.message = QObject::tr("Windows 服务列表采集完成");
    result.data = QJsonObject{{"services", services}, {"count", matched},
                              {"truncated", matched > services.size()}, {"platform", "WINDOWS"},
                              {"scope", "SYSTEM"}, {"query", query}, {"stateFilter", stateFilter}};
#else
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("LANG", "C.UTF-8");
    environment.insert("LC_ALL", "C.UTF-8");
    environment.insert("SYSTEMD_COLORS", "0");
    environment.insert("SYSTEMD_PAGER", "cat");
    process.setProcessEnvironment(environment);
    QStringList arguments;
    if (scope == "USER") arguments.append("--user");
    arguments.append({"list-units", "--type=service", "--all", "--no-pager",
                      "--no-legend", "--plain"});
    process.start("systemctl", arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(3000) || !process.waitForFinished(15000)) {
        if (process.state() != QProcess::NotRunning) process.kill();
        result.code = "SERVICE_MANAGER_UNAVAILABLE";
        result.message = QObject::tr("无法启动或等待 systemctl：%1").arg(process.errorString());
        return result;
    }
    const QByteArray output = process.readAllStandardOutput();
    const QString errorText = QString::fromUtf8(process.readAllStandardError()).trimmed();
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        result.code = "SERVICE_LIST_FAILED";
        result.message = QObject::tr("systemctl 查询失败：%1").arg(errorText.left(1000));
        return result;
    }
    if (output.size() > 4 * 1024 * 1024) {
        result.code = "SERVICE_OUTPUT_TOO_LARGE";
        result.message = QObject::tr("systemctl 服务列表超过 4 MiB 上限");
        return result;
    }
    const QRegularExpression linePattern(R"(^(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s*(.*)$)");
    int matched = 0;
    const QStringList lines = QString::fromUtf8(output).split('\n', Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const QRegularExpressionMatch match = linePattern.match(line.trimmed());
        if (!match.hasMatch()) continue;
        const QString name = match.captured(1);
        const QString loadState = match.captured(2);
        const QString activeState = match.captured(3);
        const QString subState = match.captured(4);
        const QString description = match.captured(5);
        const QString state = normalizedServiceState(activeState, subState);
        if (!query.isEmpty() && !name.contains(query, Qt::CaseInsensitive)
                && !description.contains(query, Qt::CaseInsensitive)) continue;
        if (stateFilter != "ALL" && state != stateFilter) continue;
        matched++;
        if (services.size() >= limit) continue;
        const QString lowerName = name.toLower();
        services.append(QJsonObject{{"name", name}, {"displayName", description},
                                    {"state", state}, {"nativeState", activeState},
                                    {"subState", subState}, {"loadState", loadState},
                                    {"processId", 0}, {"scope", scope}, {"platform", "LINUX"},
                                    {"canStop", state == "RUNNING"}, {"canPause", false},
                                    {"protected", lowerName == "myfolder-agent.service"
                                        || lowerName == "myfolder-agent-service.service"}});
    }
    result.ok = true;
    result.code = "OK";
    result.message = QObject::tr("systemd 服务列表采集完成");
    result.data = QJsonObject{{"services", services}, {"count", matched},
                              {"truncated", matched > services.size()}, {"platform", "LINUX"},
                              {"scope", scope}, {"query", query}, {"stateFilter", stateFilter}};
#endif
    return result;
}

ServiceOperationResult controlSystemService(const QString &name, const QString &action,
                                            const QString &scope, int timeoutMs)
{
    ServiceOperationResult result;
    const QString lowerName = name.toLower();
    if (lowerName == "myfolderagentservice" || lowerName == "myfolder-agent.service"
            || lowerName == "myfolder-agent-service.service") {
        result.code = "PROTECTED_SERVICE";
        result.message = QObject::tr("拒绝从当前任务停止或重启 MyFolder Agent 自身服务");
        return result;
    }
#ifdef Q_OS_WIN
    if (scope == "USER") {
        result.code = "SERVICE_SCOPE_UNSUPPORTED";
        result.message = QObject::tr("Windows SCM 不支持 USER scope；请使用 SYSTEM");
        return result;
    }
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        const DWORD error = GetLastError();
        result.code = error == ERROR_ACCESS_DENIED ? "SERVICE_ACCESS_DENIED"
                                                   : "SERVICE_MANAGER_UNAVAILABLE";
        result.message = QObject::tr("无法打开 Windows 服务管理器（错误 %1）").arg(error);
        return result;
    }
    const std::wstring nativeName = name.toStdWString();
    SC_HANDLE service = OpenServiceW(manager, nativeName.c_str(),
                                     SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_STOP);
    if (!service) {
        const DWORD error = GetLastError();
        CloseServiceHandle(manager);
        result.code = error == ERROR_SERVICE_DOES_NOT_EXIST ? "SERVICE_NOT_FOUND"
                      : error == ERROR_ACCESS_DENIED ? "SERVICE_ACCESS_DENIED"
                                                     : "SERVICE_OPEN_FAILED";
        result.message = QObject::tr("无法打开 Windows 服务（错误 %1）").arg(error);
        return result;
    }
    QString code;
    QString message;
    SERVICE_STATUS_PROCESS status{};
    bool changed = false;
    bool success = queryWindowsServiceStatus(service, &status, &code, &message);
    auto stopService = [&]() {
        if (status.dwCurrentState == SERVICE_STOPPED) return true;
        SERVICE_STATUS controlStatus{};
        if (status.dwCurrentState != SERVICE_STOP_PENDING
                && !ControlService(service, SERVICE_CONTROL_STOP, &controlStatus)) {
            const DWORD error = GetLastError();
            code = error == ERROR_ACCESS_DENIED ? "SERVICE_ACCESS_DENIED" : "SERVICE_STOP_FAILED";
            message = QObject::tr("请求停止 Windows 服务失败（错误 %1）").arg(error);
            return false;
        }
        changed = true;
        return waitForWindowsServiceState(service, SERVICE_STOPPED, timeoutMs,
                                          &status, &code, &message);
    };
    auto startService = [&]() {
        if (status.dwCurrentState == SERVICE_RUNNING) return true;
        if (status.dwCurrentState != SERVICE_START_PENDING
                && !StartServiceW(service, 0, nullptr)) {
            const DWORD error = GetLastError();
            if (error != ERROR_SERVICE_ALREADY_RUNNING) {
                code = error == ERROR_ACCESS_DENIED ? "SERVICE_ACCESS_DENIED" : "SERVICE_START_FAILED";
                message = QObject::tr("请求启动 Windows 服务失败（错误 %1）").arg(error);
                return false;
            }
        }
        changed = true;
        return waitForWindowsServiceState(service, SERVICE_RUNNING, timeoutMs,
                                          &status, &code, &message);
    };
    if (success) {
        if (action == "START") success = startService();
        else if (action == "STOP") success = stopService();
        else success = stopService() && startService();
    }
    if (success) queryWindowsServiceStatus(service, &status, &code, &message);
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    if (!success) {
        result.code = code;
        result.message = message;
        return result;
    }
    result.ok = true;
    result.code = "OK";
    result.message = QObject::tr("Windows 服务%1完成").arg(
            action == "START" ? QObject::tr("启动") : action == "STOP" ? QObject::tr("停止")
                                                                        : QObject::tr("重启"));
    result.data = QJsonObject{{"name", name}, {"action", action}, {"scope", "SYSTEM"},
                              {"state", windowsServiceState(status.dwCurrentState)},
                              {"nativeState", static_cast<int>(status.dwCurrentState)},
                              {"processId", static_cast<double>(status.dwProcessId)},
                              {"changed", changed}, {"platform", "WINDOWS"}};
#else
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("LANG", "C.UTF-8");
    environment.insert("LC_ALL", "C.UTF-8");
    environment.insert("SYSTEMD_COLORS", "0");
    environment.insert("SYSTEMD_PAGER", "cat");
    process.setProcessEnvironment(environment);
    QStringList arguments;
    if (scope == "USER") arguments.append("--user");
    arguments.append({action.toLower(), name, "--no-ask-password", "--no-pager"});
    process.start("systemctl", arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(3000) || !process.waitForFinished(timeoutMs)) {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(1000);
        }
        result.code = process.state() == QProcess::Starting ? "SERVICE_MANAGER_UNAVAILABLE"
                                                            : "SERVICE_CONTROL_TIMEOUT";
        result.message = QObject::tr("systemctl %1 未能在时限内完成：%2")
                .arg(action.toLower(), process.errorString());
        return result;
    }
    const QString errorText = QString::fromUtf8(process.readAllStandardError()).trimmed();
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        result.code = errorText.contains("Access denied", Qt::CaseInsensitive)
                || errorText.contains("authentication", Qt::CaseInsensitive)
                ? "SERVICE_ACCESS_DENIED" : "SERVICE_CONTROL_FAILED";
        result.message = QObject::tr("systemctl %1 失败：%2")
                .arg(action.toLower(), errorText.left(1000));
        return result;
    }
    QString activeState;
    QString subState;
    qint64 processId = 0;
    QProcess query;
    query.setProcessEnvironment(environment);
    QStringList queryArguments;
    if (scope == "USER") queryArguments.append("--user");
    queryArguments.append({"show", name, "--property=ActiveState", "--property=SubState",
                           "--property=MainPID", "--value", "--no-pager"});
    query.start("systemctl", queryArguments, QIODevice::ReadOnly);
    if (query.waitForStarted(3000) && query.waitForFinished(5000) && query.exitCode() == 0) {
        const QStringList values = QString::fromUtf8(query.readAllStandardOutput())
                .split('\n', Qt::SkipEmptyParts);
        if (!values.isEmpty()) activeState = values.value(0).trimmed();
        if (values.size() > 1) subState = values.value(1).trimmed();
        if (values.size() > 2) processId = values.value(2).trimmed().toLongLong();
    }
    result.ok = true;
    result.code = "OK";
    result.message = QObject::tr("systemd 服务%1完成").arg(
            action == "START" ? QObject::tr("启动") : action == "STOP" ? QObject::tr("停止")
                                                                        : QObject::tr("重启"));
    result.data = QJsonObject{{"name", name}, {"action", action}, {"scope", scope},
                              {"state", normalizedServiceState(activeState, subState)},
                              {"nativeState", activeState}, {"subState", subState},
                              {"processId", static_cast<double>(processId)},
                              {"changed", true}, {"platform", "LINUX"}};
#endif
    return result;
}

bool copyFileAtomically(const QString &sourcePath, const QString &destinationPath,
                        qint64 *copiedBytes, QString *error)
{
    QFile source(sourcePath);
    if (!source.open(QIODevice::ReadOnly)) {
        *error = source.errorString();
        return false;
    }
    QSaveFile destination(destinationPath);
    destination.setDirectWriteFallback(false);
    if (!destination.open(QIODevice::WriteOnly)) {
        *error = destination.errorString();
        return false;
    }
    qint64 total = 0;
    while (!source.atEnd()) {
        const QByteArray bytes = source.read(1024 * 1024);
        if (bytes.isEmpty() && source.error() != QFile::NoError) {
            *error = source.errorString();
            destination.cancelWriting();
            return false;
        }
        if (destination.write(bytes) != bytes.size()) {
            *error = destination.errorString();
            destination.cancelWriting();
            return false;
        }
        total += bytes.size();
    }
    if (!destination.commit()) {
        *error = destination.errorString();
        return false;
    }
    if (copiedBytes) *copiedBytes = total;
    return true;
}

struct UnifiedPatchLine
{
    QChar kind;
    QString text;
};

struct UnifiedPatchHunk
{
    int oldStart = 0;
    int oldCount = 0;
    int newStart = 0;
    int newCount = 0;
    QList<UnifiedPatchLine> lines;
};

bool applyUnifiedPatch(const QByteArray &originalBytes, const QString &patchText,
                       bool hasFinalNewlineOverride, bool finalNewlineOverride,
                       QByteArray *patchedBytes, QJsonObject *summary,
                       QString *code, QString *message, QJsonObject *details)
{
    if (originalBytes.contains('\0')) {
        *code = "BINARY_FILE_UNSUPPORTED";
        *message = QObject::tr("unified diff 只能应用到 UTF-8 文本文件");
        return false;
    }
    QStringDecoder decoder(QStringDecoder::Utf8);
    QString original = decoder.decode(originalBytes);
    if (decoder.hasError()) {
        *code = "TEXT_ENCODING_UNSUPPORTED";
        *message = QObject::tr("目标文件不是有效 UTF-8 文本");
        return false;
    }
    const bool useCrLf = original.contains("\r\n");
    original.replace("\r\n", "\n");
    original.replace('\r', '\n');
    const bool originalFinalNewline = original.endsWith('\n');
    if (originalFinalNewline) original.chop(1);
    QStringList originalLines = original.isEmpty()
            ? QStringList() : original.split('\n', Qt::KeepEmptyParts);

    QString normalizedPatch = patchText;
    normalizedPatch.replace("\r\n", "\n");
    normalizedPatch.replace('\r', '\n');
    const QStringList patchLines = normalizedPatch.split('\n', Qt::KeepEmptyParts);
    const QRegularExpression header(
            R"(^@@\s+-(\d+)(?:,(\d+))?\s+\+(\d+)(?:,(\d+))?\s+@@(?:\s.*)?$)");
    QList<UnifiedPatchHunk> hunks;
    int lineIndex = 0;
    while (lineIndex < patchLines.size()) {
        const QString line = patchLines.at(lineIndex);
        if (line.isEmpty() && lineIndex == patchLines.size() - 1) break;
        const QRegularExpressionMatch match = header.match(line);
        if (!match.hasMatch()) {
            if (hunks.isEmpty() && (line.startsWith("--- ") || line.startsWith("+++ ")
                    || line.startsWith("diff --git ") || line.startsWith("index ")
                    || line.startsWith("new file mode ") || line.startsWith("deleted file mode "))) {
                lineIndex++;
                continue;
            }
            *code = "PATCH_PARSE_ERROR";
            *message = QObject::tr("补丁第 %1 行不是支持的 unified diff 内容").arg(lineIndex + 1);
            return false;
        }
        UnifiedPatchHunk hunk;
        hunk.oldStart = match.captured(1).toInt();
        hunk.oldCount = match.captured(2).isEmpty() ? 1 : match.captured(2).toInt();
        hunk.newStart = match.captured(3).toInt();
        hunk.newCount = match.captured(4).isEmpty() ? 1 : match.captured(4).toInt();
        lineIndex++;
        int observedOld = 0;
        int observedNew = 0;
        while (lineIndex < patchLines.size() && !header.match(patchLines.at(lineIndex)).hasMatch()) {
            const QString patchLine = patchLines.at(lineIndex);
            if (patchLine.isEmpty() && lineIndex == patchLines.size() - 1) {
                lineIndex++;
                break;
            }
            if (patchLine.startsWith("\\ No newline at end of file")) {
                lineIndex++;
                continue;
            }
            if (patchLine.isEmpty() || (patchLine.at(0) != ' '
                    && patchLine.at(0) != '+' && patchLine.at(0) != '-')) {
                *code = "PATCH_PARSE_ERROR";
                *message = QObject::tr("补丁第 %1 行缺少空格、+ 或 - 前缀").arg(lineIndex + 1);
                return false;
            }
            const QChar kind = patchLine.at(0);
            hunk.lines.append({kind, patchLine.mid(1)});
            if (kind == ' ' || kind == '-') observedOld++;
            if (kind == ' ' || kind == '+') observedNew++;
            lineIndex++;
        }
        if (observedOld != hunk.oldCount || observedNew != hunk.newCount) {
            *code = "PATCH_COUNT_MISMATCH";
            *message = QObject::tr("补丁块声明的行数与实际内容不一致");
            *details = QJsonObject{{"hunk", hunks.size() + 1},
                                   {"declaredOld", hunk.oldCount}, {"observedOld", observedOld},
                                   {"declaredNew", hunk.newCount}, {"observedNew", observedNew}};
            return false;
        }
        hunks.append(hunk);
    }
    if (hunks.isEmpty()) {
        *code = "PATCH_PARSE_ERROR";
        *message = QObject::tr("补丁不包含任何 @@ hunk");
        return false;
    }

    QStringList output;
    int cursor = 0;
    int added = 0;
    int removed = 0;
    for (int hunkIndex = 0; hunkIndex < hunks.size(); ++hunkIndex) {
        const UnifiedPatchHunk &hunk = hunks.at(hunkIndex);
        const int target = hunk.oldCount == 0 ? hunk.oldStart : hunk.oldStart - 1;
        if (target < cursor || target < 0 || target > originalLines.size()) {
            *code = "PATCH_CONFLICT";
            *message = QObject::tr("补丁块位置超出文件范围或与前一块重叠");
            *details = QJsonObject{{"hunk", hunkIndex + 1}, {"oldStart", hunk.oldStart},
                                   {"fileLines", originalLines.size()}};
            return false;
        }
        while (cursor < target) output.append(originalLines.at(cursor++));
        const int declaredNewTarget = hunk.newCount == 0 ? hunk.newStart : hunk.newStart - 1;
        if (declaredNewTarget != output.size()) {
            *code = "PATCH_CONFLICT";
            *message = QObject::tr("补丁块的新文件行号与前序变更不一致");
            *details = QJsonObject{{"hunk", hunkIndex + 1},
                                   {"declaredNewStart", hunk.newStart},
                                   {"actualNewStart", output.size() + 1}};
            return false;
        }
        for (const UnifiedPatchLine &line : hunk.lines) {
            if (line.kind == '+') {
                output.append(line.text);
                added++;
                continue;
            }
            if (cursor >= originalLines.size() || originalLines.at(cursor) != line.text) {
                *code = "PATCH_CONFLICT";
                *message = QObject::tr("补丁上下文与目标文件不匹配");
                *details = QJsonObject{{"hunk", hunkIndex + 1}, {"line", cursor + 1},
                                       {"expected", line.text},
                                       {"actual", cursor < originalLines.size()
                                            ? originalLines.at(cursor) : QStringLiteral("<EOF>")}};
                return false;
            }
            if (line.kind == ' ') output.append(originalLines.at(cursor));
            else removed++;
            cursor++;
        }
    }
    while (cursor < originalLines.size()) output.append(originalLines.at(cursor++));
    QString joined = output.join(useCrLf ? "\r\n" : "\n");
    const bool finalNewline = hasFinalNewlineOverride
            ? finalNewlineOverride : (originalFinalNewline && !output.isEmpty());
    if (finalNewline) joined.append(useCrLf ? "\r\n" : "\n");
    const QByteArray encoded = joined.toUtf8();
    if (encoded.size() > 4 * 1024 * 1024) {
        *code = "PATCH_RESULT_TOO_LARGE";
        *message = QObject::tr("补丁结果超过 4 MiB 原子写入上限");
        return false;
    }
    *patchedBytes = encoded;
    *summary = QJsonObject{{"hunks", hunks.size()}, {"linesAdded", added},
                           {"linesRemoved", removed}, {"finalNewline", finalNewline},
                           {"lineEnding", useCrLf ? "CRLF" : "LF"}};
    return true;
}

QJsonObject parseGitStatusResult(const QByteArray &bytes, int maxEntries)
{
    const QList<QByteArray> tokens = bytes.split('\0');
    QJsonArray entries;
    QString branchSummary;
    int totalEntries = 0;
    for (qsizetype index = 0; index < tokens.size(); ++index) {
        const QByteArray token = tokens.at(index);
        if (token.isEmpty()) continue;
        if (token.startsWith("## ")) {
            branchSummary = QString::fromUtf8(token.mid(3));
            continue;
        }
        if (token.size() < 3) continue;
        const char indexState = token.at(0);
        const char workTreeState = token.at(1);
        QJsonObject entry{{"index", QString(QChar::fromLatin1(indexState))},
                          {"workTree", QString(QChar::fromLatin1(workTreeState))},
                          {"path", QString::fromUtf8(token.mid(3))}};
        if (indexState == 'R' || indexState == 'C'
                || workTreeState == 'R' || workTreeState == 'C') {
            if (index + 1 < tokens.size() && !tokens.at(index + 1).isEmpty())
                entry.insert("originalPath", QString::fromUtf8(tokens.at(++index)));
        }
        totalEntries++;
        if (entries.size() < maxEntries) entries.append(entry);
    }
    QString head = branchSummary;
    const qsizetype tracking = head.indexOf("...");
    if (tracking >= 0) head = head.left(tracking);
    if (head.startsWith("No commits yet on ")) head = head.mid(18);
    return QJsonObject{{"branch", head}, {"branchSummary", branchSummary},
                       {"entries", entries}, {"count", totalEntries},
                       {"clean", totalEntries == 0}, {"truncated", totalEntries > entries.size()}};
}

QJsonObject parseGitLogResult(const QByteArray &bytes)
{
    QJsonArray commits;
    for (const QByteArray &record : bytes.split('\x1e')) {
        if (record.trimmed().isEmpty()) continue;
        const QList<QByteArray> fields = record.split('\x1f');
        if (fields.size() < 6) continue;
        QJsonArray parents;
        for (const QByteArray &parent : fields.at(1).split(' '))
            if (!parent.isEmpty()) parents.append(QString::fromLatin1(parent));
        commits.append(QJsonObject{{"hash", QString::fromLatin1(fields.at(0).trimmed())},
                                   {"parents", parents},
                                   {"authorName", QString::fromUtf8(fields.at(2))},
                                   {"authorEmail", QString::fromUtf8(fields.at(3))},
                                   {"authoredAt", QString::fromLatin1(fields.at(4))},
                                   {"subject", QString::fromUtf8(fields.at(5))}});
    }
    return QJsonObject{{"commits", commits}, {"count", commits.size()}};
}

bool readGitHead(const QString &repository, QString *head, QString *error)
{
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("GIT_OPTIONAL_LOCKS", "0");
    environment.insert("LC_ALL", "C.UTF-8");
    environment.insert("LANG", "C.UTF-8");
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(repository);
    process.start("git", {"-C", repository, "rev-parse", "--verify", "HEAD"},
                  QIODevice::ReadOnly);
    if (!process.waitForStarted(3000) || !process.waitForFinished(5000)
            || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        *error = QString::fromUtf8(process.readAllStandardError()).trimmed();
        if (error->isEmpty()) *error = process.errorString();
        return false;
    }
    *head = QString::fromLatin1(process.readAllStandardOutput()).trimmed().toLower();
    return QRegularExpression("^[0-9a-f]{40}([0-9a-f]{24})?$").match(*head).hasMatch();
}
}

struct AgentRuntime::ProcessTask
{
    TaskProcess *process = nullptr;
    QTimer *timeoutTimer = nullptr;
    QByteArray standardOutput;
    QByteArray standardError;
    QByteArray combinedOutput;
    QString idempotencyKey;
    QString capability;
    QJsonObject payload;
    QString program;
    QStringList arguments;
    QString workingDirectory;
    qint64 pid = 0;
    qint64 startedAt = 0;
    int maxOutputBytes = 1024 * 1024;
    bool truncated = false;
    bool timedOut = false;
    bool cancelled = false;
    bool failedToStart = false;
    bool streamOutput = true;
    QString startError;
};

AgentRuntime::AgentRuntime(QObject *parent)
    : QObject(parent)
{
    m_leaseOwner = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_deadlineTimer.setSingleShot(true);
    connect(&m_deadlineTimer, &QTimer::timeout, this, &AgentRuntime::expirePendingTasks);
    m_leaseTimer.setInterval(10000);
    connect(&m_leaseTimer, &QTimer::timeout, this, &AgentRuntime::renewExecutionLeases);
    loadState();
    scheduleDeadlineSweep();
}

AgentRuntime::~AgentRuntime()
{
    ++m_runtimeGeneration;
    for (const auto &cancelled : std::as_const(m_artifactTasks)) cancelled->store(true);
    for (const auto &cancelled : std::as_const(m_applicationTasks)) cancelled->store(true);
    stopProcesses(false);
}

void AgentRuntime::configure(const QString &deviceId, const QString &deviceToken)
{
    configureForServer(QString(), deviceId, deviceToken);
}
void AgentRuntime::configureForServer(const QString &server, const QString &deviceId, const QString &deviceToken)
{
    const bool wasConfigured = configured();
    const QString normalizedDeviceId = deviceId.trimmed();
    const auto realm = QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(QJsonArray{server.trimmed(), normalizedDeviceId, deviceToken}).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    const bool identityChanged = !normalizedDeviceId.isEmpty()
            && (!m_stateDeviceId.isEmpty() || !m_workspaces.isEmpty() || !m_finalEvents.isEmpty())
            && (m_stateDeviceId != normalizedDeviceId || m_stateTrustRealm != realm);
    if (identityChanged) {
        ++m_runtimeGeneration;
        for (const auto &cancelled : std::as_const(m_artifactTasks)) cancelled->store(true);
        for (const auto &cancelled : std::as_const(m_applicationTasks)) cancelled->store(true);
        stopProcesses(false);
        discardLocalState();
        m_serviceTasks.clear();
        m_desktopTasks.clear();
        m_environmentTasks.clear();
        m_artifactTasks.clear();
        m_artifactTaskKeys.clear();
        m_artifactTransferTasks.clear();
        m_applicationTasks.clear();
        m_applicationTaskKeys.clear();
        m_pending.clear();
        m_workspaces.clear();
        m_workspaceLocks.clear();
        m_finalEvents.clear();
        m_nonces.clear();
        m_lastTaskId.clear();
        m_lastTaskState.clear();
        m_leasedTasks.clear();
        updateLeaseTimer();
        emit tasksChanged();
    }
    m_deviceId = normalizedDeviceId;
    m_deviceToken = deviceToken;
    if (!normalizedDeviceId.isEmpty()) m_stateDeviceId = normalizedDeviceId;
    m_stateTrustRealm = realm;
    saveState();
    scheduleDeadlineSweep();
    if (wasConfigured != configured()) emit configuredChanged();
}

void AgentRuntime::clearCredentials()
{
    const bool wasConfigured = configured();
    ++m_runtimeGeneration;
    for (const auto &cancelled : std::as_const(m_artifactTasks)) cancelled->store(true);
    for (const auto &cancelled : std::as_const(m_applicationTasks)) cancelled->store(true);
    stopProcesses(false);
    discardLocalState();
    m_serviceTasks.clear();
    m_desktopTasks.clear();
    m_environmentTasks.clear();
    m_artifactTasks.clear();
    m_artifactTaskKeys.clear();
    m_artifactTransferTasks.clear();
    m_applicationTasks.clear();
    m_applicationTaskKeys.clear();
    m_deviceId.clear();
    m_deviceToken.clear();
    m_pending.clear();
    m_workspaceLocks.clear();
    m_leasedTasks.clear();
    updateLeaseTimer();
    saveState();
    scheduleDeadlineSweep();
    if (wasConfigured) emit configuredChanged();
    emit tasksChanged();
}

void AgentRuntime::setAuthorityPreset(const QString &preset)
{
    const QString normalized = preset.trimmed().toUpper();
    if (m_authorityPreset == normalized) return;
    m_authorityPreset = normalized;
    emit authorityPresetChanged();
}

void AgentRuntime::setAuthorityState(const QString &preset, const QString &harnessPolicy,
                                     const QString &osExecutor, const QString &activationState)
{
    const QString normalizedPreset = preset.trimmed().toUpper();
    const QString normalizedHarness = harnessPolicy.trimmed().toUpper();
    const QString normalizedExecutor = osExecutor.trimmed().toUpper();
    const QString normalizedActivation = activationState.trimmed().toUpper();
    if (m_authorityPreset == normalizedPreset
            && m_authorityHarnessPolicy == normalizedHarness
            && m_authorityOsExecutor == normalizedExecutor
            && m_authorityActivationState == normalizedActivation) return;
    m_authorityPreset = normalizedPreset;
    m_authorityHarnessPolicy = normalizedHarness;
    m_authorityOsExecutor = normalizedExecutor;
    m_authorityActivationState = normalizedActivation;
    emit authorityPresetChanged();
}

void AgentRuntime::setDesktopSessionStatus(const QJsonObject &status)
{
    m_desktopSessionStatus = status;
}

void AgentRuntime::discardLocalState()
{
    for (const auto &id : std::as_const(m_localTasks)) { m_finalEvents.remove(id); m_pending.remove(id); }
    m_localTasks.clear(); m_localReadRoots.clear(); m_currentLocalTask.clear();
}
bool AgentRuntime::submitLocalTool(const QString &taskId, const QString &capability, const QJsonObject &payload,
                                  const QStringList &readRoots, const QString &traceId, int timeoutMs, bool requireApproval)
{
    if (!configured() || QUuid(taskId).isNull() || capability.isEmpty() || capability.size() > 128 || readRoots.size() > 16
            || m_finalEvents.contains(taskId) || m_pending.contains(taskId) || m_processes.contains(taskId)
            || m_localTasks.contains(taskId) || QJsonDocument(payload).toJson(QJsonDocument::Compact).size() > 128 * 1024) return false;
    QStringList roots;
    for (const auto &root : readRoots) {
        if (!QDir::isAbsolutePath(root) || root.size() > 2048) return false;
        const auto canonical = QFileInfo(root).canonicalFilePath();
        if (canonical.isEmpty() || !QFileInfo(canonical).isDir()) return false;
        roots.append(QDir::cleanPath(QDir::fromNativeSeparators(canonical)));
    }
    for (const auto &id : m_localTasks.values())
        if (!m_finalEvents.contains(id) && !m_pending.contains(id) && !m_processes.contains(id) && !m_desktopTasks.contains(id)
            && !m_serviceTasks.contains(id) && !m_environmentTasks.contains(id) && !m_artifactTasks.contains(id)
            && !m_artifactTransferTasks.contains(id) && !m_applicationTasks.contains(id)) m_localTasks.remove(id);
    if (m_localTasks.size() >= 1024) return false;
    m_localTasks.insert(taskId); m_localReadRoots.insert(taskId, roots);
    const auto now = QDateTime::currentDateTimeUtc();
    QJsonObject envelope{{"protocolVersion", 2}, {"taskId", taskId}, {"idempotencyKey", "local:" + taskId},
        {"traceId", traceId.left(128)}, {"accountId", "LOCAL_OWNER"}, {"deviceId", m_deviceId},
        {"capability", capability}, {"capabilityVersion", "1.0"},
        {"riskLevel", capability == "process.start" || capability == "terminal.execute" ? "HIGH" : "LOW"},
        {"approvalPolicy", requireApproval ? "ASK_EVERY_TIME" : "AUTO"},
        {"createdBy", QJsonObject{{"type", "LOCAL_SESSION"}, {"id", "device-owner"}}},
        {"createdAt", now.toString(Qt::ISODateWithMs)}, {"deadline", now.addMSecs(qBound(1000, timeoutMs, 300000)).toString(Qt::ISODateWithMs)},
        {"payload", payload}, {"nonce", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"signatureKeyId", "local-session-v1"}};
    envelope.insert("signature", QString::fromLatin1(hmacSha256(m_deviceToken.toUtf8(), canonicalJson(envelope))
        .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)));
    if (handleEnvelope(envelope)) return true;
    m_localTasks.remove(taskId); m_localReadRoots.remove(taskId); return false;
}

bool AgentRuntime::verifyEnvelope(const QJsonObject &envelope) const
{
    if (!configured() || envelope.value("protocolVersion").toInt() != 2
            || envelope.value("deviceId").toString() != m_deviceId) return false;
    const QByteArray supplied = QByteArray::fromBase64(
            envelope.value("signature").toString().toLatin1(), QByteArray::Base64UrlEncoding);
    if (supplied.size() != 32) return false;
    QJsonObject unsignedEnvelope = envelope;
    unsignedEnvelope.remove("signature");
    const QByteArray expected = hmacSha256(m_deviceToken.toUtf8(), canonicalJson(unsignedEnvelope));
    return expected.size() == supplied.size()
            && QCryptographicHash::hash(expected, QCryptographicHash::Sha256)
               == QCryptographicHash::hash(supplied, QCryptographicHash::Sha256);
}

bool AgentRuntime::handleEnvelope(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    if (!verifyEnvelope(envelope)) {
        emit protocolRejected("SIGNATURE_INVALID", tr("任务签名、目标设备或协议版本无效"));
        return false;
    }
    if (taskId.isEmpty() || envelope.value("idempotencyKey").toString().isEmpty()) {
        emit protocolRejected("INVALID_ENVELOPE", tr("任务信封缺少标识"));
        return false;
    }
    if (m_finalEvents.contains(taskId)) {
        emit sendAgentMessage("agent.task.event", m_finalEvents.value(taskId));
        return true;
    }
    if (m_pending.contains(taskId)) {
        if (m_pending.value(taskId).value("idempotencyKey").toString()
                != envelope.value("idempotencyKey").toString()) {
            emit protocolRejected("TASK_ID_CONFLICT", tr("同一任务 ID 对应了不同的幂等键"));
            return false;
        }
        emitEvent(taskId, "WAITING_APPROVAL", "WAITING_APPROVAL", QJsonObject(),
                  QString(), tr("等待设备所有者批准"));
        return true;
    }
    if (m_processes.contains(taskId)) {
        ProcessTask *running = m_processes.value(taskId);
        if (running->idempotencyKey != envelope.value("idempotencyKey").toString()) {
            emit protocolRejected("TASK_ID_CONFLICT", tr("同一任务 ID 对应了不同的幂等键"));
            return false;
        }
        emitEvent(taskId, "PROGRESS", "RUNNING",
                  QJsonObject{{"pid", static_cast<double>(running->process->processId())}},
                  QString(), tr("任务仍在执行"));
        return true;
    }
    if (m_serviceTasks.contains(taskId)) {
        if (m_serviceTasks.value(taskId) != envelope.value("idempotencyKey").toString()) {
            emit protocolRejected("TASK_ID_CONFLICT", tr("同一任务 ID 对应了不同的幂等键"));
            return false;
        }
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(), QString(), tr("系统服务任务仍在执行"));
        return true;
    }
    if (m_desktopTasks.contains(taskId)) {
        if (m_desktopTasks.value(taskId) != envelope.value("idempotencyKey").toString()) {
            emit protocolRejected("TASK_ID_CONFLICT", tr("同一任务 ID 对应了不同的幂等键"));
            return false;
        }
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(), QString(),
                  tr("交互式桌面操作仍在执行"));
        return true;
    }
    if (m_environmentTasks.contains(taskId)) {
        if (m_environmentTasks.value(taskId) != envelope.value("idempotencyKey").toString()) {
            emit protocolRejected("TASK_ID_CONFLICT", tr("同一任务 ID 对应了不同的幂等键"));
            return false;
        }
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(), QString(),
                  tr("构建环境探测仍在执行"));
        return true;
    }
    if (m_artifactTasks.contains(taskId)) {
        if (m_artifactTaskKeys.value(taskId) != envelope.value("idempotencyKey").toString()) {
            emit protocolRejected("TASK_ID_CONFLICT", tr("同一任务 ID 对应了不同的幂等键"));
            return false;
        }
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(), QString(),
                  tr("制品清单仍在生成"));
        return true;
    }
    if (m_applicationTasks.contains(taskId)) {
        if (m_applicationTaskKeys.value(taskId) != envelope.value("idempotencyKey").toString()) {
            emit protocolRejected("TASK_ID_CONFLICT", tr("同一任务 ID 对应了不同的幂等键"));
            return false;
        }
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(), QString(),
                  tr("应用安装包仍在进行完整性检查"));
        return true;
    }
    const QString nonce = envelope.value("nonce").toString();
    if (nonce.isEmpty() || m_nonces.contains(nonce)) {
        emit protocolRejected("REPLAY_DETECTED", tr("检测到重复任务 nonce"));
        return false;
    }
    if (deadlineExpired(envelope)) {
        emitEvent(taskId, "TIMED_OUT", "TIMED_OUT", QJsonObject(),
                  "DEADLINE_EXPIRED", tr("任务到达设备时已经超过截止时间"));
        return true;
    }

    if (!m_localTasks.contains(taskId)) {
        m_nonces.insert(nonce);
        while (m_nonces.size() > 1024) m_nonces.erase(m_nonces.begin());
        saveState();
    }
    emitEvent(taskId, "RECEIVED", "RECEIVED");
    if (envelope.value("approvalPolicy").toString() != "AUTO") {
        m_pending.insert(taskId, envelope);
        saveState();
        scheduleDeadlineSweep();
        emitEvent(taskId, "WAITING_APPROVAL", "WAITING_APPROVAL", QJsonObject(),
                  QString(), tr("等待设备所有者批准"));
        emit tasksChanged();
        return true;
    }
    execute(envelope);
    return true;
}

void AgentRuntime::approveTask(const QString &taskId)
{
    if (!m_pending.contains(taskId)) return;
    const QJsonObject envelope = m_pending.take(taskId);
    saveState();
    scheduleDeadlineSweep();
    emit tasksChanged();
    if (deadlineExpired(envelope)) {
        emitEvent(taskId, "TIMED_OUT", "TIMED_OUT", QJsonObject(),
                  "DEADLINE_EXPIRED", tr("任务在批准前已超过截止时间"));
        return;
    }
    execute(envelope, false);
}

void AgentRuntime::cancelTask(const QString &taskId)
{
    if (m_finalEvents.contains(taskId)) return;
    if (ProcessTask *running = m_processes.value(taskId, nullptr)) {
        if (running->capability.startsWith("app.")) {
            emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(),
                      "CANCELLATION_UNSUPPORTED",
                      tr("安装事务已经交给操作系统，强制终止可能破坏安装状态；将等待系统返回最终结果"));
            return;
        }
        running->cancelled = true;
        running->timeoutTimer->stop();
        running->process->terminateTree();
        QTimer::singleShot(1500, this, [this, taskId] {
            if (ProcessTask *current = m_processes.value(taskId, nullptr)) {
                current->process->killTree();
            }
        });
        return;
    }
    if (m_serviceTasks.contains(taskId)) {
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(),
                  "CANCELLATION_UNSUPPORTED",
                  tr("系统服务状态切换已经交给操作系统，不能安全中途取消；将等待最终结果"));
        return;
    }
    if (m_desktopTasks.contains(taskId)) {
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(),
                  "CANCELLATION_UNSUPPORTED",
                  tr("桌面打开请求已经交给交互会话，不能可靠撤销"));
        return;
    }
    if (m_environmentTasks.contains(taskId)) {
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(),
                  "CANCELLATION_UNSUPPORTED",
                  tr("环境探测正在读取本机工具信息，不能安全中途取消；将等待最终结果"));
        return;
    }
    if (const auto cancelled = m_artifactTasks.value(taskId); cancelled) {
        if (m_artifactTransferTasks.remove(taskId)) {
            emit artifactTransferCancellationRequested(taskId);
            m_artifactTasks.remove(taskId);
            m_artifactTaskKeys.remove(taskId);
            emitEvent(taskId, "CANCELLED", "CANCELLED", QJsonObject(),
                      "CANCELLED_BY_CONTROLLER", tr("制品传输任务已由控制端取消"));
            emit tasksChanged();
            return;
        }
        cancelled->store(true);
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(),
                  "CANCELLATION_REQUESTED", tr("正在停止制品哈希计算"));
        return;
    }
    if (const auto cancelled = m_applicationTasks.value(taskId); cancelled) {
        cancelled->store(true);
        emitEvent(taskId, "PROGRESS", "RUNNING", QJsonObject(),
                  "CANCELLATION_REQUESTED", tr("正在停止安装包完整性检查"));
        return;
    }
    m_pending.remove(taskId);
    scheduleDeadlineSweep();
    emitEvent(taskId, "CANCELLED", "CANCELLED", QJsonObject(),
              "CANCELLED_BY_CONTROLLER", tr("任务已由控制端取消"));
    emit tasksChanged();
}

void AgentRuntime::execute(const QJsonObject &envelope, bool shouldEmitAccepted)
{
    const QString taskId = envelope.value("taskId").toString();
    QScopedValueRollback<QString> localContext(m_currentLocalTask, m_localTasks.contains(taskId) ? taskId : QString());
    const QString capability = envelope.value("capability").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    if (shouldEmitAccepted) emitEvent(taskId, "ACCEPTED", "ACCEPTED");
    if (capability == "terminal.execute") {
        executeTerminal(envelope);
        return;
    }
    if (capability == "process.list") {
        executeProcessList(envelope);
        return;
    }
    if (capability == "process.start") {
        executeProcessStart(envelope);
        return;
    }
    if (capability == "process.probe") {
        if (!m_localTasks.contains(taskId) || m_authorityOsExecutor != "USER" || m_authorityActivationState != "ACTIVE") {
            emitEvent(taskId, "FAILED", "FAILED", {}, "LOCAL_USER_PROBE_REQUIRED", tr("软件运行检测仅允许本机普通用户会话"));
            return;
        }
        const auto payload = envelope.value("payload").toObject();
        const auto program = payload.value("program").toString();
        QStringList arguments;
        for (const auto &arg : payload.value("arguments").toArray()) arguments.append(arg.toString());
        startProcess(envelope, program, arguments);
        return;
    }
    if (capability == "process.terminate") {
        executeProcessTerminate(envelope);
        return;
    }
    if (capability == "service.list") {
        executeServiceList(envelope);
        return;
    }
    if (capability == "service.control") {
        executeServiceControl(envelope);
        return;
    }
    if (capability == "desktop.list_displays" || capability == "desktop.capture_display"
            || capability == "desktop.list_windows"
            || capability == "desktop.activate_window" || capability == "desktop.set_window_state"
            || capability == "desktop.click_window" || capability == "desktop.type_text"
            || capability == "desktop.press_key" || capability == "desktop.mouse_action"
            || capability == "ui.snapshot_tree" || capability == "ui.find_controls") {
        executeDesktopObservation(envelope);
        return;
    }
    if (capability == "desktop.open") {
        executeDesktopOpen(envelope);
        return;
    }
    if (capability == "build.environment.snapshot") {
        executeBuildEnvironmentSnapshot(envelope);
        return;
    }
    if (capability == "build.execute") {
        executeBuild(envelope);
        return;
    }
    if (capability == "artifact.manifest") {
        executeArtifactManifest(envelope);
        return;
    }
    if (capability == "artifact.send") {
        executeArtifactSend(envelope);
        return;
    }
    if (capability == "app.install") {
        executeApplicationInstall(envelope);
        return;
    }
    if (capability == "app.uninstall") {
        executeApplicationUninstall(envelope);
        return;
    }
    if (capability == "app.repair") {
        executeApplicationRepair(envelope);
        return;
    }
    if (capability == "workspace.authorize") {
        executeWorkspaceAuthorize(envelope);
        return;
    }
    if (capability == "workspace.revoke") {
        executeWorkspaceRevoke(envelope);
        return;
    }
    if (capability == "workspace.list") {
        executeWorkspaceList(envelope);
        return;
    }
    if (capability == "workspace.lock.acquire") {
        executeWorkspaceLockAcquire(envelope);
        return;
    }
    if (capability == "workspace.lock.release") {
        executeWorkspaceLockRelease(envelope);
        return;
    }
    if (capability == "workspace.lock.list") {
        executeWorkspaceLockList(envelope);
        return;
    }
    if (capability == "file.list") {
        executeFileList(envelope);
        return;
    }
    if (capability == "file.read") {
        executeFileRead(envelope);
        return;
    }
    if (capability == "file.hash") {
        executeFileHash(envelope);
        return;
    }
    if (capability == "file.search") {
        executeFileSearch(envelope);
        return;
    }
    if (capability == "file.write") {
        executeFileWrite(envelope);
        return;
    }
    if (capability == "file.apply_patch") {
        executeFileApplyPatch(envelope);
        return;
    }
    if (capability == "file.mkdir") {
        executeFileMkdir(envelope);
        return;
    }
    if (capability == "file.copy") {
        executeFileCopy(envelope);
        return;
    }
    if (capability == "file.move") {
        executeFileMove(envelope);
        return;
    }
    if (capability == "file.delete") {
        executeFileDelete(envelope);
        return;
    }
    if (capability == "git.status") {
        executeGitStatus(envelope);
        return;
    }
    if (capability == "git.diff") {
        executeGitDiff(envelope);
        return;
    }
    if (capability == "git.log") {
        executeGitLog(envelope);
        return;
    }
    if (capability == "git.branch.create") {
        executeGitBranchCreate(envelope);
        return;
    }
    if (capability == "git.commit") {
        executeGitCommit(envelope);
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");

    if (capability == "task.echo") {
        const QJsonValue message = payload.value("message");
        if (!message.isString() || message.toString().size() > 4096) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                      "VALIDATION_FAILED", tr("task.echo 需要不超过 4096 字符的 message"));
            return;
        }
        QJsonObject result;
        result.insert("echo", message.toString());
        result.insert("deviceId", m_deviceId);
        result.insert("authorityPreset", m_authorityPreset);
        result.insert("authorityHarnessPolicy", m_authorityHarnessPolicy);
        result.insert("authorityOsExecutor", m_authorityOsExecutor);
        result.insert("authorityActivationState", m_authorityActivationState);
        emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", result, "OK", tr("回显任务完成"));
        return;
    }
    if (capability == "device.get_profile") {
        QJsonObject result;
        result.insert("hostName", QHostInfo::localHostName());
        result.insert("osName", QSysInfo::prettyProductName());
        result.insert("kernelType", QSysInfo::kernelType());
        result.insert("kernelVersion", QSysInfo::kernelVersion());
        result.insert("cpuArchitecture", QSysInfo::currentCpuArchitecture());
        result.insert("buildAbi", QSysInfo::buildAbi());
        result.insert("locale", QLocale::system().name());
        result.insert("agentVersion", QCoreApplication::applicationVersion());
        result.insert("authorityPreset", m_authorityPreset);
        result.insert("authorityHarnessPolicy", m_authorityHarnessPolicy);
        result.insert("authorityOsExecutor", m_authorityOsExecutor);
        result.insert("authorityActivationState", m_authorityActivationState);
        result.insert("desktopAgent", m_desktopSessionStatus);
        emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", result, "OK", tr("设备画像采集完成"));
        return;
    }
    emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
              "CAPABILITY_UNSUPPORTED", tr("当前 Agent 不支持该任务能力"));
}

void AgentRuntime::executeTerminal(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    if (!fullAccessHarnessActive()) {
        emitEvent(taskId, "FAILED", "FAILED",
                  QJsonObject{{"requiredHarnessPolicy", "FULL_ACCESS"},
                              {"actualHarnessPolicy", m_authorityHarnessPolicy},
                              {"activationState", m_authorityActivationState},
                              {"osExecutor", m_authorityOsExecutor}},
                  "HARNESS_POLICY_DENIED",
                  tr("任意 Shell 仅在 Full Access Harness 实际激活后可用"));
        return;
    }
    const QString command = payload.value("command").toString();
    const QString shell = payload.value("shell").toString("AUTO").trimmed().toUpper();
    QString workingDirectory = payload.value("workingDirectory").toString().trimmed();
    const int timeoutMs = payload.value("timeoutMs").toInt(60000);
    const int maxOutputBytes = payload.value("maxOutputBytes").toInt(1024 * 1024);
    if (command.trimmed().isEmpty() || command.size() > 32768
            || timeoutMs < 1000 || timeoutMs > 600000
            || maxOutputBytes < 4096 || maxOutputBytes > 4 * 1024 * 1024
            || workingDirectory.size() > 1024) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("终端任务参数无效：命令、超时、输出上限或工作目录超出允许范围"));
        return;
    }
    if (!workingDirectory.isEmpty()) {
        const QFileInfo directory(QDir::cleanPath(QDir::fromNativeSeparators(workingDirectory)));
        workingDirectory = directory.canonicalFilePath();
        if (workingDirectory.isEmpty() || !directory.exists() || !directory.isDir()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "WORKING_DIRECTORY_NOT_FOUND",
                      tr("指定的工作目录不存在或不是目录"));
            return;
        }
    }

    QString program;
    QStringList arguments;
#ifdef Q_OS_WIN
    if (shell == "AUTO" || shell == "POWERSHELL") {
        program = "powershell.exe";
        arguments = {"-NoLogo", "-NoProfile", "-NonInteractive", "-Command", command};
    } else if (shell == "CMD") {
        program = "cmd.exe";
        arguments = {"/D", "/S", "/C", command};
    } else {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "SHELL_UNSUPPORTED",
                  tr("Windows Agent 仅支持 AUTO、POWERSHELL 和 CMD"));
        return;
    }
#else
    if (shell == "AUTO" || shell == "BASH") {
        program = "/bin/bash";
        arguments = {"--noprofile", "--norc", "-lc", command};
    } else if (shell == "SH") {
        program = "/bin/sh";
        arguments = {"-c", command};
    } else if (shell == "POWERSHELL") {
        program = "pwsh";
        arguments = {"-NoLogo", "-NoProfile", "-NonInteractive", "-Command", command};
    } else {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "SHELL_UNSUPPORTED",
                  tr("Linux Agent 仅支持 AUTO、BASH、SH 和 POWERSHELL"));
        return;
    }
#endif

    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("workingDirectory", workingDirectory);
    adjusted.insert("payload", options);
    startProcess(adjusted, program, arguments);
}

void AgentRuntime::executeProcessList(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString nameFilter = payload.value("name").toString().trimmed();
    const int limit = payload.value("limit").toInt(256);
    if (nameFilter.size() > 256 || limit < 1 || limit > 1024) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("进程查询参数无效"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    QString error;
    const QJsonArray processes = listSystemProcesses(nameFilter, limit, &error);
    if (!error.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "PROCESS_LIST_FAILED", error);
        return;
    }
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"processes", processes}, {"count", processes.size()},
                          {"filter", nameFilter}, {"truncated", processes.size() >= limit}},
              "OK", tr("进程列表采集完成"));
}

void AgentRuntime::executeProcessStart(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    if (!fullAccessHarnessActive()) {
        emitEvent(taskId, "FAILED", "FAILED",
                  QJsonObject{{"requiredHarnessPolicy", "FULL_ACCESS"},
                              {"actualHarnessPolicy", m_authorityHarnessPolicy},
                              {"activationState", m_authorityActivationState},
                              {"osExecutor", m_authorityOsExecutor}},
                  "HARNESS_POLICY_DENIED",
                  tr("任意程序启动仅在 Full Access Harness 实际激活后可用"));
        return;
    }
    const QString program = payload.value("program").toString().trimmed();
    const QJsonArray argumentValues = payload.value("arguments").toArray();
    QStringList arguments;
    for (const QJsonValue &value : argumentValues) {
        if (!value.isString() || value.toString().size() > 4096 || arguments.size() >= 256) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                      tr("结构化程序参数无效"));
            return;
        }
        arguments.append(value.toString());
    }
    QString workingDirectory = payload.value("workingDirectory").toString().trimmed();
    const int timeoutMs = payload.value("timeoutMs").toInt(60000);
    const int maxOutputBytes = payload.value("maxOutputBytes").toInt(1024 * 1024);
    if (program.isEmpty() || program.size() > 1024 || workingDirectory.size() > 1024
            || timeoutMs < 1000 || timeoutMs > 600000
            || maxOutputBytes < 4096 || maxOutputBytes > 4 * 1024 * 1024) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("结构化程序启动参数无效"));
        return;
    }
    if (!workingDirectory.isEmpty()) {
        const QFileInfo directory(QDir::cleanPath(QDir::fromNativeSeparators(workingDirectory)));
        workingDirectory = directory.canonicalFilePath();
        if (workingDirectory.isEmpty() || !directory.exists() || !directory.isDir()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "WORKING_DIRECTORY_NOT_FOUND",
                      tr("指定的工作目录不存在或不是目录"));
            return;
        }
    }
    if (!payload.value("waitForExit").toBool(true)) {
        QProcess detached;
        if (!workingDirectory.isEmpty()) detached.setWorkingDirectory(workingDirectory);
        if (payload.value("environment").isObject()) {
            QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
            const QJsonObject values = payload.value("environment").toObject();
            for (auto it = values.begin(); it != values.end(); ++it) {
                if (it.value().isString()) environment.insert(it.key(), it.value().toString());
            }
            detached.setProcessEnvironment(environment);
        }
        detached.setProgram(program);
        detached.setArguments(arguments);
        qint64 pid = 0;
        emitEvent(taskId, "RUNNING", "RUNNING");
        if (!detached.startDetached(&pid)) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "PROCESS_START_FAILED",
                      tr("无法启动独立进程：%1").arg(detached.errorString()));
            return;
        }
        emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
                  QJsonObject{{"pid", static_cast<double>(pid)}, {"program", program},
                              {"arguments", argumentValues}, {"detached", true}},
                  "OK", tr("独立进程已启动"));
        return;
    }
    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("workingDirectory", workingDirectory);
    adjusted.insert("payload", options);
    startProcess(adjusted, program, arguments);
}

void AgentRuntime::executeProcessTerminate(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const qint64 pid = static_cast<qint64>(payload.value("pid").toDouble());
    const bool force = payload.value("force").toBool(false);
    emitEvent(taskId, "RUNNING", "RUNNING");
    QString code;
    QString message;
    if (!terminateSystemProcess(pid, force, &code, &message)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"pid", static_cast<double>(pid)},
                                                           {"force", force}}, code, message);
        return;
    }
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"pid", static_cast<double>(pid)}, {"force", force},
                          {"signal", force ? "FORCE" : "GRACEFUL"}},
              "OK", force ? tr("进程已被强制结束") : tr("已向进程发送正常关闭请求"));
}

void AgentRuntime::executeServiceList(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString query = payload.value("query").toString().trimmed();
    const QString state = payload.value("state").toString("ALL").trimmed().toUpper();
    const QString scope = payload.value("scope").toString("SYSTEM").trimmed().toUpper();
    const int limit = payload.value("limit").toInt(256);
    const QSet<QString> states{"ALL", "RUNNING", "STOPPED", "FAILED",
                               "START_PENDING", "STOP_PENDING", "PAUSED"};
    if (query.size() > 256 || !states.contains(state)
            || (scope != "SYSTEM" && scope != "USER") || limit < 1 || limit > 1024) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("系统服务查询参数无效"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    m_serviceTasks.insert(taskId, envelope.value("idempotencyKey").toString());
    const quint64 generation = m_runtimeGeneration;
    auto *watcher = new QFutureWatcher<ServiceOperationResult>(this);
    connect(watcher, &QFutureWatcher<ServiceOperationResult>::finished, this,
            [this, watcher, taskId, generation] {
        const ServiceOperationResult result = watcher->result();
        watcher->deleteLater();
        if (generation != m_runtimeGeneration) return;
        m_serviceTasks.remove(taskId);
        if (result.ok) {
            emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", result.data,
                      result.code, result.message);
        } else {
            emitEvent(taskId, "FAILED", "FAILED", result.data,
                      result.code, result.message);
        }
        emit tasksChanged();
    });
    watcher->setFuture(QtConcurrent::run([query, state, scope, limit] {
        return querySystemServices(query, state, scope, limit);
    }));
    emit tasksChanged();
}

void AgentRuntime::executeServiceControl(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString name = payload.value("name").toString().trimmed();
    const QString action = payload.value("action").toString().trimmed().toUpper();
    const QString scope = payload.value("scope").toString("SYSTEM").trimmed().toUpper();
    const int timeoutMs = payload.value("waitTimeoutMs").toInt(30000);
    if (name.isEmpty() || name.size() > 256 || name.contains(QChar::Null)
            || name.contains('\r') || name.contains('\n')
            || (action != "START" && action != "STOP" && action != "RESTART")
            || (scope != "SYSTEM" && scope != "USER")
            || timeoutMs < 1000 || timeoutMs > 60000) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("系统服务控制参数无效"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING",
              QJsonObject{{"name", name}, {"action", action}, {"scope", scope}});
    m_serviceTasks.insert(taskId, envelope.value("idempotencyKey").toString());
    const quint64 generation = m_runtimeGeneration;
    auto *watcher = new QFutureWatcher<ServiceOperationResult>(this);
    connect(watcher, &QFutureWatcher<ServiceOperationResult>::finished, this,
            [this, watcher, taskId, generation] {
        const ServiceOperationResult result = watcher->result();
        watcher->deleteLater();
        if (generation != m_runtimeGeneration) return;
        m_serviceTasks.remove(taskId);
        if (result.ok) {
            emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", result.data,
                      result.code, result.message);
        } else {
            emitEvent(taskId, "FAILED", "FAILED", result.data,
                      result.code, result.message);
        }
        emit tasksChanged();
    });
    watcher->setFuture(QtConcurrent::run([name, action, scope, timeoutMs] {
        return controlSystemService(name, action, scope, timeoutMs);
    }));
    emit tasksChanged();
}

void AgentRuntime::executeDesktopOpen(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString targetType = payload.value("targetType").toString().trimmed().toUpper();
    const QString rawTarget = payload.value("target").toString().trimmed();
    const QString application = payload.value("application").toString().trimmed();
    const QString rawWorkingDirectory = payload.value("workingDirectory").toString().trimmed();
    const QJsonArray argumentValues = payload.value("arguments").toArray();
    const bool customApplication = !application.isEmpty();
    const bool fullAccess = fullAccessHarnessActive();
    const QSet<QString> targetTypes{"FILE", "DIRECTORY", "URL"};
    auto containsSeparator = [](const QString &value) {
        return value.contains(QChar::Null) || value.contains('\r') || value.contains('\n');
    };
    if (!targetTypes.contains(targetType) || rawTarget.isEmpty() || rawTarget.size() > 2048
            || containsSeparator(rawTarget) || application.size() > 1024
            || containsSeparator(application) || argumentValues.size() > 128
            || (!customApplication && (!argumentValues.isEmpty() || !rawWorkingDirectory.isEmpty()))) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("桌面打开参数无效"));
        return;
    }
    QJsonArray arguments;
    for (const QJsonValue &value : argumentValues) {
        const QString argument = value.toString();
        if (!value.isString() || argument.size() > 4096 || argument.contains(QChar::Null)) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                      tr("应用参数必须是最多 4096 字符的字符串"));
            return;
        }
        arguments.append(argument);
    }
    if (customApplication && !fullAccess) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "APPLICATION_POLICY_DENIED",
                  tr("Standard 模式只能使用系统默认应用；指定任意应用需要 Full Access Harness"));
        return;
    }

    QString target = rawTarget;
    QString code;
    QString message;
    if (targetType == "FILE") {
        target = resolveAuthorizedExistingPath(rawTarget, false, &code, &message);
        const QSet<QString> standardFileExtensions{
            "txt", "md", "log", "json", "yaml", "yml", "xml", "csv", "tsv", "pdf",
            "png", "jpg", "jpeg", "gif", "webp", "bmp", "doc", "docx", "xls", "xlsx",
            "ppt", "pptx", "odt", "ods", "odp", "c", "cc", "cpp", "h", "hpp", "java",
            "go", "rs", "toml", "ini", "conf"
        };
        if (!target.isEmpty() && !fullAccess
                && !standardFileExtensions.contains(QFileInfo(target).suffix().toLower())) {
            code = "FILE_TYPE_POLICY_DENIED";
            message = tr("Standard 模式不允许通过默认关联打开可执行、脚本或未知文件类型");
            target.clear();
        }
    } else if (targetType == "DIRECTORY") {
        target = resolveAuthorizedExistingPath(rawTarget, true, &code, &message);
    } else {
        const QUrl url(rawTarget, QUrl::StrictMode);
        const QString scheme = url.scheme().toLower();
        const bool standardScheme = scheme == "https" || scheme == "http";
        if (!url.isValid() || scheme.isEmpty()
                || ((scheme == "https" || scheme == "http") && url.host().isEmpty())
                || (!fullAccess && !standardScheme)
                || scheme == "file" || scheme == "data" || scheme == "javascript") {
            code = "URL_POLICY_DENIED";
            message = fullAccess
                    ? tr("URL 无效，或使用了 file/data/javascript 禁止协议")
                    : tr("Standard 模式只允许由系统默认应用打开 HTTP/HTTPS URL");
            target.clear();
        } else {
            target = url.toString(QUrl::FullyEncoded);
        }
    }
    if (target.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"targetType", targetType}},
                  code.isEmpty() ? QStringLiteral("TARGET_INVALID") : code,
                  message.isEmpty() ? tr("打开目标无效") : message);
        return;
    }

    QString workingDirectory;
    if (!rawWorkingDirectory.isEmpty()) {
        workingDirectory = resolveAuthorizedExistingPath(rawWorkingDirectory, true, &code, &message);
        if (workingDirectory.isEmpty()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
            return;
        }
    }
    QJsonObject request{{"targetType", targetType}, {"target", target},
                        {"application", application}, {"arguments", arguments},
                        {"workingDirectory", workingDirectory},
                        {"authorityPreset", m_authorityPreset},
                        {"harnessPolicy", m_authorityHarnessPolicy}};
    emitEvent(taskId, "RUNNING", "RUNNING",
              QJsonObject{{"targetType", targetType}, {"target", target},
                          {"defaultApplication", !customApplication}});
    m_desktopTasks.insert(taskId, envelope.value("idempotencyKey").toString());
    emit tasksChanged();
    emit desktopActionRequested(taskId, "desktop.open", request);
}

void AgentRuntime::executeDesktopObservation(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QString action = envelope.value("capability").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString validation = DesktopWindowAdapter::validate(action, payload);
    if (!validation.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", {}, "VALIDATION_FAILED", validation);
        return;
    }
    if (!DesktopWindowAdapter::capabilities().contains(action)) {
        emitEvent(taskId, "FAILED", "FAILED", {}, "PLATFORM_UNSUPPORTED",
                  tr("当前平台尚未接入此桌面能力"));
        return;
    }
    if ((action == "desktop.activate_window" || action == "desktop.set_window_state"
            || action == "desktop.click_window" || action == "desktop.type_text"
            || action == "desktop.press_key" || action == "desktop.mouse_action"
            || action == "desktop.capture_display" || action == "ui.snapshot_tree"
            || action == "ui.find_controls")
            && envelope.value("approvalPolicy").toString() == "AUTO") {
        emitEvent(taskId, "FAILED", "FAILED", {}, "APPROVAL_POLICY_REQUIRED",
                  tr("窗口操作任务需要明确批准"));
        return;
    }
    if (m_desktopSessionStatus.value("state").toString() != "ONLINE"
            || !m_desktopSessionStatus.value("capabilities").toArray().contains(action)) {
        emitEvent(taskId, "FAILED", "FAILED", {}, "DESKTOP_CAPABILITY_UNAVAILABLE",
                  tr("交互式 Desktop Agent 离线或尚未提供此能力；SYSTEM/提权桌面桥接仍待接入"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    m_desktopTasks.insert(taskId, envelope.value("idempotencyKey").toString());
    emit tasksChanged();
    emit desktopActionRequested(taskId, action, payload);
}

void AgentRuntime::completeDesktopAction(const QString &taskId, bool ok,
                                         const QString &code, const QString &message,
                                         const QJsonObject &data)
{
    if (!m_desktopTasks.remove(taskId)) return;
    emitEvent(taskId, ok ? "SUCCEEDED" : "FAILED", ok ? "SUCCEEDED" : "FAILED", data,
              code.isEmpty() ? (ok ? QStringLiteral("OK")
                                   : QStringLiteral("DESKTOP_ACTION_FAILED")) : code,
              message.isEmpty() ? (ok ? tr("交互式桌面操作已执行")
                                      : tr("交互式桌面操作失败")) : message);
    emit tasksChanged();
}

void AgentRuntime::executeBuildEnvironmentSnapshot(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString rawWorkingDirectory = payload.value("workingDirectory").toString().trimmed();
    const int probeTimeoutMs = payload.value("probeTimeoutMs").toInt(3000);
    const QJsonArray requestedValues = payload.value("tools").toArray();
    const QSet<QString> supported(supportedEnvironmentTools().begin(),
                                  supportedEnvironmentTools().end());
    QStringList requestedTools;
    if (requestedValues.isEmpty()) {
        requestedTools = supportedEnvironmentTools();
    } else {
        for (const QJsonValue &value : requestedValues) {
            const QString name = value.toString().trimmed().toUpper();
            if (!value.isString() || !supported.contains(name)
                    || requestedTools.contains(name) || requestedTools.size() >= 32) {
                emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                          tr("环境快照的工具列表包含未知、重复或过多项目"));
                return;
            }
            requestedTools.append(name);
        }
    }
    if (probeTimeoutMs < 500 || probeTimeoutMs > 5000 || rawWorkingDirectory.size() > 1024) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("环境快照的探测超时或工作目录无效"));
        return;
    }
    QString workingDirectory;
    if (!rawWorkingDirectory.isEmpty()) {
        QString code;
        QString message;
        workingDirectory = resolveAuthorizedExistingPath(rawWorkingDirectory, true, &code, &message);
        if (workingDirectory.isEmpty()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
            return;
        }
    }
    emitEvent(taskId, "RUNNING", "RUNNING",
              QJsonObject{{"workingDirectory", workingDirectory},
                          {"toolCount", requestedTools.size()}});
    m_environmentTasks.insert(taskId, envelope.value("idempotencyKey").toString());
    const quint64 generation = m_runtimeGeneration;
    const QString authorityPreset = m_authorityPreset;
    const QString harnessPolicy = m_authorityHarnessPolicy;
    const QString osExecutor = m_authorityOsExecutor;
    auto *watcher = new QFutureWatcher<ServiceOperationResult>(this);
    connect(watcher, &QFutureWatcher<ServiceOperationResult>::finished, this,
            [this, watcher, taskId, generation] {
        const ServiceOperationResult result = watcher->result();
        watcher->deleteLater();
        if (generation != m_runtimeGeneration) return;
        m_environmentTasks.remove(taskId);
        emitEvent(taskId, result.ok ? "SUCCEEDED" : "FAILED",
                  result.ok ? "SUCCEEDED" : "FAILED", result.data,
                  result.code, result.message);
        emit tasksChanged();
    });
    watcher->setFuture(QtConcurrent::run([workingDirectory, requestedTools, probeTimeoutMs,
                                          authorityPreset, harnessPolicy, osExecutor] {
        return captureBuildEnvironment(workingDirectory, requestedTools, probeTimeoutMs,
                                       authorityPreset, harnessPolicy, osExecutor);
    }));
    emit tasksChanged();
}

void AgentRuntime::executeBuild(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString buildSystem = payload.value("buildSystem").toString().trimmed().toUpper();
    const QString rawProgram = payload.value("program").toString().trimmed();
    const QString rawWorkingDirectory = payload.value("workingDirectory").toString().trimmed();
    const int timeoutMs = payload.value("timeoutMs").toInt(600000);
    const int maxOutputBytes = payload.value("maxOutputBytes").toInt(1024 * 1024);
    const QSet<QString> buildSystems{
        "CMAKE", "NINJA", "MAKE", "MSBUILD", "DOTNET", "MAVEN", "GRADLE",
        "NPM", "CARGO", "GO", "QMAKE", "CUSTOM"
    };
    if (!buildSystems.contains(buildSystem) || rawWorkingDirectory.isEmpty()
            || rawWorkingDirectory.size() > 1024 || rawProgram.size() > 1024
            || timeoutMs < 1000 || timeoutMs > 3600000
            || maxOutputBytes < 4096 || maxOutputBytes > 4 * 1024 * 1024) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("构建任务类型、目录、超时或输出上限无效"));
        return;
    }
    const bool fullAccess = fullAccessHarnessActive();
    if (buildSystem == "CUSTOM" && (!fullAccess || rawProgram.isEmpty())) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "BUILD_POLICY_DENIED",
                  tr("自定义构建程序只允许在 Full Access Harness 下使用"));
        return;
    }
    if (buildSystem != "CUSTOM" && !rawProgram.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "BUILD_POLICY_DENIED",
                  tr("预置构建系统由 Agent 解析可信工具路径，不接受 program 覆盖"));
        return;
    }
    QString code;
    QString message;
    const QString workingDirectory = resolveAuthorizedExistingPath(
            rawWorkingDirectory, true, &code, &message);
    if (workingDirectory.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    QStringList arguments;
    const QJsonArray argumentValues = payload.value("arguments").toArray();
    for (const QJsonValue &value : argumentValues) {
        if (!value.isString() || value.toString().size() > 4096
                || value.toString().contains(QChar::Null) || arguments.size() >= 256) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                      tr("构建参数必须是最多 256 个结构化字符串"));
            return;
        }
        arguments.append(value.toString());
    }
    const QJsonObject environment = payload.value("environment").toObject();
    if (environment.size() > 64) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("构建环境变量最多允许 64 项"));
        return;
    }
    static const QRegularExpression environmentName("^[A-Za-z_][A-Za-z0-9_]{0,127}$");
    const QSet<QString> standardDeniedEnvironment{
        "PATH", "PATHEXT", "COMSPEC", "LD_PRELOAD", "LD_LIBRARY_PATH",
        "DYLD_INSERT_LIBRARIES", "DYLD_LIBRARY_PATH"
    };
    for (auto it = environment.begin(); it != environment.end(); ++it) {
        if (!environmentName.match(it.key()).hasMatch() || !it.value().isString()
                || it.value().toString().size() > 4096
                || it.value().toString().contains(QChar::Null)
                || (!fullAccess && standardDeniedEnvironment.contains(it.key().toUpper()))) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "BUILD_ENVIRONMENT_DENIED",
                      tr("构建环境变量无效，或 Standard 模式禁止覆盖执行路径/动态加载器"));
            return;
        }
    }
    QString program = buildSystem == "CUSTOM" ? rawProgram : locateBuildTool(buildSystem);
    if (program.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"buildSystem", buildSystem}},
                  "BUILD_TOOL_NOT_FOUND", tr("未在本机 PATH 中找到所选构建工具"));
        return;
    }
    if (!isDirectlyExecutableBuildTool(program)) {
        emitEvent(taskId, "FAILED", "FAILED",
                  QJsonObject{{"buildSystem", buildSystem}, {"program", program}},
                  "BUILD_WRAPPER_UNSUPPORTED",
                  tr("该构建工具只有命令脚本包装器；为避免 shell 注入，请改用结构化可执行程序或受审批终端任务"));
        return;
    }
    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("buildSystem", buildSystem);
    options.insert("resolvedProgram", program);
    options.insert("workingDirectory", workingDirectory);
    options.insert("timeoutMs", timeoutMs);
    options.insert("maxOutputBytes", maxOutputBytes);
    adjusted.insert("payload", options);
    startProcess(adjusted, program, arguments);
}

void AgentRuntime::executeArtifactManifest(const QJsonObject &envelope)
{
    executeArtifactInspection(envelope, false);
}

void AgentRuntime::executeArtifactSend(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString targetDeviceId = payload.value("targetDeviceId").toString().trimmed();
    const QString rawDestinationPath = QDir::fromNativeSeparators(
            payload.value("destinationPath").toString().trimmed());
    const QString destinationPath = QDir::cleanPath(rawDestinationPath);
    const QStringList destinationSegments = rawDestinationPath.split('/', Qt::KeepEmptyParts);
    const QString expectedManifest = payload.value("expectedManifestSha256").toString().trimmed().toLower();
    static const QRegularExpression sha256Pattern(QStringLiteral("^[0-9a-f]{64}$"));
    if (targetDeviceId.isEmpty() || targetDeviceId.size() > 128 || targetDeviceId == m_deviceId
            || rawDestinationPath.isEmpty() || rawDestinationPath.size() > 1024
            || QDir::isAbsolutePath(rawDestinationPath) || rawDestinationPath.startsWith(':')
            || rawDestinationPath.endsWith('/') || rawDestinationPath.contains("//")
            || destinationSegments.contains(QStringLiteral("."))
            || destinationSegments.contains(QStringLiteral("..")) || destinationPath.isEmpty()
            || (!expectedManifest.isEmpty() && !sha256Pattern.match(expectedManifest).hasMatch())
            || payload.value("paths").toArray().size() > 64) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("制品目标设备、目标目录、预期清单哈希或文件数量无效"));
        return;
    }
    executeArtifactInspection(envelope, true);
}

void AgentRuntime::executeArtifactInspection(const QJsonObject &envelope, bool dispatchTransfer)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString rawRoot = payload.value("rootDirectory").toString().trimmed();
    const QJsonArray pathValues = payload.value("paths").toArray();
    const bool includeSignature = payload.value("includeSignature").toBool(true);
    const bool requireValidSignature = payload.value("requireValidSignature").toBool(false);
    const qint64 maximumTotalBytes = static_cast<qint64>(
            payload.value("maximumTotalBytes").toDouble(100.0 * 1024 * 1024 * 1024));
    if (rawRoot.isEmpty() || rawRoot.size() > 2048 || pathValues.isEmpty()
            || pathValues.size() > 256 || maximumTotalBytes < 1
            || maximumTotalBytes > 1024LL * 1024 * 1024 * 1024
            || (requireValidSignature && !includeSignature)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("制品清单根目录、路径数量、总字节上限或签名策略无效"));
        return;
    }
    QString code;
    QString message;
    const QString rootDirectory = resolveAuthorizedExistingPath(rawRoot, true, &code, &message);
    if (rootDirectory.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    auto pathInsideRoot = [&rootDirectory](const QString &path) {
        QString root = QDir::cleanPath(QDir::fromNativeSeparators(rootDirectory));
        QString candidate = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
        root = root.toLower();
        candidate = candidate.toLower();
#endif
        return candidate == root || candidate.startsWith(root + '/');
    };
    QVector<ArtifactManifestInput> inputs;
    QSet<QString> seen;
    qint64 totalBytes = 0;
    for (const QJsonValue &value : pathValues) {
        if (!value.isString()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                      tr("制品路径必须是相对于根目录的字符串"));
            return;
        }
        const QString raw = QDir::fromNativeSeparators(value.toString().trimmed());
        const QString cleaned = QDir::cleanPath(raw);
        const QStringList segments = raw.split('/', Qt::KeepEmptyParts);
        if (raw.isEmpty() || raw.size() > 1024 || QDir::isAbsolutePath(raw)
                || raw.startsWith(':') || cleaned == ".." || cleaned.startsWith("../")
                || segments.contains("..")) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"path", value}},
                      "ARTIFACT_PATH_INVALID",
                      tr("制品路径必须是根目录内不含 .. 的明确相对路径"));
            return;
        }
        const QString joined = QDir(rootDirectory).filePath(cleaned);
        const QFileInfo requested(joined);
        if (requested.isSymLink()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"path", cleaned}},
                      "SYMLINK_NOT_ALLOWED", tr("制品清单不接受符号链接"));
            return;
        }
        const QString absolutePath = resolveAuthorizedExistingPath(joined, false, &code, &message);
        const QFileInfo artifact(absolutePath);
        if (absolutePath.isEmpty() || !pathInsideRoot(absolutePath) || !artifact.isFile()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"path", cleaned}},
                      absolutePath.isEmpty() ? code : QStringLiteral("ARTIFACT_NOT_REGULAR_FILE"),
                      absolutePath.isEmpty() ? message : tr("制品必须是根目录内的普通文件"));
            return;
        }
        QString identity = QDir::cleanPath(QDir::fromNativeSeparators(absolutePath));
#ifdef Q_OS_WIN
        identity = identity.toLower();
#endif
        if (seen.contains(identity)) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"path", cleaned}},
                      "ARTIFACT_DUPLICATE", tr("制品清单包含重复文件"));
            return;
        }
        seen.insert(identity);
        if (artifact.size() > maximumTotalBytes - totalBytes) {
            emitEvent(taskId, "FAILED", "FAILED",
                      QJsonObject{{"maximumTotalBytes", static_cast<double>(maximumTotalBytes)},
                                  {"totalBytesBefore", static_cast<double>(totalBytes)},
                                  {"path", cleaned}, {"size", static_cast<double>(artifact.size())}},
                      "ARTIFACT_SIZE_LIMIT_EXCEEDED", tr("制品总大小超过任务上限"));
            return;
        }
        totalBytes += artifact.size();
        inputs.append(ArtifactManifestInput{cleaned, absolutePath, artifact.size(),
                                             artifact.lastModified().toMSecsSinceEpoch()});
    }
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    m_artifactTasks.insert(taskId, cancelled);
    m_artifactTaskKeys.insert(taskId, envelope.value("idempotencyKey").toString());
    emitEvent(taskId, "RUNNING", "RUNNING",
              QJsonObject{{"rootDirectory", rootDirectory}, {"artifactCount", inputs.size()},
                          {"totalBytes", static_cast<double>(totalBytes)}});
    emit tasksChanged();
    const quint64 generation = m_runtimeGeneration;
    auto progress = [this, taskId, generation](qint64 processed, qint64 total,
                                               const QString &relativePath) {
        QMetaObject::invokeMethod(this, [this, taskId, generation, processed, total, relativePath] {
            if (generation != m_runtimeGeneration || !m_artifactTasks.contains(taskId)) return;
            const double fraction = total == 0 ? 1.0
                                               : static_cast<double>(processed) / static_cast<double>(total);
            emitEvent(taskId, "PROGRESS", "RUNNING",
                      QJsonObject{{"currentArtifact", relativePath},
                                  {"processedBytes", static_cast<double>(processed)},
                                  {"totalBytes", static_cast<double>(total)},
                                  {"fraction", std::clamp(fraction, 0.0, 1.0)}});
        }, Qt::QueuedConnection);
    };
    auto *watcher = new QFutureWatcher<ServiceOperationResult>(this);
    connect(watcher, &QFutureWatcher<ServiceOperationResult>::finished, this,
            [this, watcher, envelope, taskId, generation, dispatchTransfer] {
        const ServiceOperationResult result = watcher->result();
        watcher->deleteLater();
        if (generation != m_runtimeGeneration) return;
        if (result.code == "CANCELLED_BY_CONTROLLER") {
            m_artifactTasks.remove(taskId);
            m_artifactTaskKeys.remove(taskId);
            emitEvent(taskId, "CANCELLED", "CANCELLED", result.data,
                      result.code, result.message);
        } else if (result.ok && dispatchTransfer) {
            const QJsonObject payload = envelope.value("payload").toObject();
            const QString expected = payload.value("expectedManifestSha256").toString().trimmed().toLower();
            const QString actual = result.data.value("manifestSha256").toString().toLower();
            if (!expected.isEmpty() && expected != actual) {
                m_artifactTasks.remove(taskId);
                m_artifactTaskKeys.remove(taskId);
                emitEvent(taskId, "FAILED", "FAILED",
                          QJsonObject{{"expectedManifestSha256", expected},
                                      {"actualManifestSha256", actual}},
                          "ARTIFACT_MANIFEST_MISMATCH",
                          tr("当前制品清单与调用方提供的预期清单不一致"));
            } else {
                QJsonObject request = result.data;
                request.insert("taskId", taskId);
                request.insert("targetDeviceId", payload.value("targetDeviceId").toString().trimmed());
                request.insert("destinationPath", QDir::cleanPath(QDir::fromNativeSeparators(
                        payload.value("destinationPath").toString().trimmed())));
                m_artifactTransferTasks.insert(taskId);
                emitEvent(taskId, "PROGRESS", "RUNNING", request,
                          QString(), tr("制品校验完成，正在交给客户端传输引擎"));
                emit artifactTransferRequested(taskId, request);
            }
        } else {
            m_artifactTasks.remove(taskId);
            m_artifactTaskKeys.remove(taskId);
            emitEvent(taskId, result.ok ? "SUCCEEDED" : "FAILED",
                      result.ok ? "SUCCEEDED" : "FAILED", result.data,
                      result.code, result.message);
        }
        emit tasksChanged();
    });
    watcher->setFuture(QtConcurrent::run([rootDirectory, inputs, includeSignature,
                                          requireValidSignature, cancelled, progress] {
        return createArtifactManifest(rootDirectory, inputs, includeSignature,
                                      requireValidSignature, cancelled, progress);
    }));
}

void AgentRuntime::completeArtifactTransfer(const QString &taskId, const QString &state,
                                            const QString &code, const QString &message,
                                            const QJsonObject &data)
{
    if (!m_artifactTransferTasks.contains(taskId) || !m_artifactTasks.contains(taskId)) return;
    const QString normalized = state.trimmed().toUpper();
    if (normalized == "PROGRESS") {
        emitEvent(taskId, "PROGRESS", "RUNNING", data, code, message);
        return;
    }
    if (normalized != "SUCCEEDED" && normalized != "FAILED") return;
    m_artifactTransferTasks.remove(taskId);
    m_artifactTasks.remove(taskId);
    m_artifactTaskKeys.remove(taskId);
    emitEvent(taskId, normalized, normalized, data, code, message);
    emit tasksChanged();
}

void AgentRuntime::executeApplicationInstall(const QJsonObject &envelope)
{
    executeApplicationPackage(envelope, QStringLiteral("INSTALL"));
}

void AgentRuntime::executeApplicationRepair(const QJsonObject &envelope)
{
    executeApplicationPackage(envelope, QStringLiteral("REPAIR"));
}

void AgentRuntime::executeApplicationPackage(const QJsonObject &envelope,
                                             const QString &operation)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    if (envelope.value("approvalPolicy").toString() != "ASK_EVERY_TIME") {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  "APPROVAL_POLICY_REQUIRED",
                  tr("安装、修复和卸载必须逐次审批，设备端拒绝较弱审批策略"));
        return;
    }
    const QString rawPackagePath = payload.value("packagePath").toString().trimmed();
    const QString expectedSha256 = payload.value("expectedSha256").toString().trimmed().toLower();
    const bool requireValidSignature = payload.value("requireValidSignature").toBool(true);
    const int waitWarningMs = payload.value("waitWarningMs").toInt(600000);
    static const QRegularExpression shaPattern(QStringLiteral("^[0-9a-f]{64}$"));
    if ((operation != "INSTALL" && operation != "REPAIR")
            || rawPackagePath.isEmpty() || rawPackagePath.size() > 2048
            || !shaPattern.match(expectedSha256).hasMatch()
            || waitWarningMs < 30000 || waitWarningMs > 3600000) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("应用安装包路径、SHA-256 或等待告警时间无效"));
        return;
    }
    QString code;
    QString message;
    const QString packagePath = resolveAuthorizedExistingPath(rawPackagePath, false, &code, &message);
    const QFileInfo package(packagePath);
    if (packagePath.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
#ifdef Q_OS_WIN
    const QString expectedSuffix = QStringLiteral("msi");
#else
    const QString expectedSuffix = QStringLiteral("deb");
#endif
    if (!package.isFile() || package.isSymLink() || package.suffix().compare(expectedSuffix,
            Qt::CaseInsensitive) != 0) {
        emitEvent(taskId, "FAILED", "FAILED",
                  QJsonObject{{"packagePath", packagePath}, {"expectedExtension", expectedSuffix}},
                  "PACKAGE_FORMAT_UNSUPPORTED",
                  tr("当前平台的受控应用操作只接受 .%1 本地安装包").arg(expectedSuffix));
        return;
    }

    auto cancelled = std::make_shared<std::atomic_bool>(false);
    m_applicationTasks.insert(taskId, cancelled);
    m_applicationTaskKeys.insert(taskId, envelope.value("idempotencyKey").toString());
    emitEvent(taskId, "RUNNING", "RUNNING",
              QJsonObject{{"phase", "VERIFYING_PACKAGE"}, {"operation", operation},
                          {"packagePath", packagePath},
                          {"totalBytes", static_cast<double>(package.size())}},
              QString(), tr("正在校验安装包完整性和签名状态"));
    emit tasksChanged();
    const quint64 generation = m_runtimeGeneration;
    const QVector<ArtifactManifestInput> inputs{ArtifactManifestInput{
        package.fileName(), packagePath, package.size(),
        package.lastModified().toMSecsSinceEpoch()
    }};
    auto progress = [this, taskId, generation, operation](qint64 processed, qint64 total,
                                                          const QString &) {
        QMetaObject::invokeMethod(this, [this, taskId, generation, operation, processed, total] {
            if (generation != m_runtimeGeneration || !m_applicationTasks.contains(taskId)) return;
            emitEvent(taskId, "PROGRESS", "RUNNING",
                      QJsonObject{{"phase", "VERIFYING_PACKAGE"}, {"operation", operation},
                                  {"processedBytes", static_cast<double>(processed)},
                                  {"totalBytes", static_cast<double>(total)},
                                  {"fraction", total > 0
                                      ? static_cast<double>(processed) / static_cast<double>(total)
                                      : 1.0}},
                      QString(), tr("正在校验安装包"));
        }, Qt::QueuedConnection);
    };
    auto *watcher = new QFutureWatcher<ServiceOperationResult>(this);
    connect(watcher, &QFutureWatcher<ServiceOperationResult>::finished, this,
            [this, watcher, envelope, payload, taskId, generation, operation, packagePath,
             expectedSha256, requireValidSignature, waitWarningMs] {
        const ServiceOperationResult inspection = watcher->result();
        watcher->deleteLater();
        if (generation != m_runtimeGeneration) return;
        m_applicationTasks.remove(taskId);
        m_applicationTaskKeys.remove(taskId);
        if (inspection.code == "CANCELLED_BY_CONTROLLER") {
            emitEvent(taskId, "CANCELLED", "CANCELLED", inspection.data,
                      inspection.code, tr("安装包完整性检查已取消"));
            emit tasksChanged();
            return;
        }
        if (!inspection.ok) {
            emitEvent(taskId, "FAILED", "FAILED", inspection.data,
                      inspection.code, inspection.message);
            emit tasksChanged();
            return;
        }
        const QJsonObject artifact = inspection.data.value("artifacts").toArray().first().toObject();
        const QString actualSha256 = artifact.value("sha256").toString().toLower();
        const QJsonObject signature = artifact.value("signature").toObject();
        if (actualSha256 != expectedSha256) {
            emitEvent(taskId, "FAILED", "FAILED",
                      QJsonObject{{"packagePath", packagePath},
                                  {"expectedSha256", expectedSha256},
                                  {"actualSha256", actualSha256}},
                      "PACKAGE_HASH_MISMATCH", tr("安装包 SHA-256 与任务前置条件不一致"));
            emit tasksChanged();
            return;
        }
        if (requireValidSignature && signature.value("status").toString() != "VALID") {
            emitEvent(taskId, "FAILED", "FAILED",
                      QJsonObject{{"packagePath", packagePath}, {"sha256", actualSha256},
                                  {"signature", signature}},
                      "PACKAGE_SIGNATURE_REQUIRED",
                      tr("安装策略要求有效签名，但本机验证器未确认安装包签名有效"));
            emit tasksChanged();
            return;
        }

        QString program;
        QStringList arguments;
#ifdef Q_OS_WIN
        const QString windowsDirectory = qEnvironmentVariable("WINDIR");
        program = QDir(windowsDirectory).filePath("System32/msiexec.exe");
        arguments = {operation == "INSTALL" ? QStringLiteral("/i") : QStringLiteral("/fa"),
                     QDir::toNativeSeparators(packagePath), QStringLiteral("/qn"),
                     QStringLiteral("/norestart")};
#else
        program = QStringLiteral("/usr/bin/dpkg");
        arguments = {QStringLiteral("--install"), packagePath};
#endif
        if (!QFileInfo(program).isExecutable()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"program", program}},
                      "INSTALLER_BACKEND_UNAVAILABLE", tr("当前平台的系统安装后端不可用"));
            emit tasksChanged();
            return;
        }
        QJsonObject adjusted = envelope;
        QJsonObject options = payload;
        options.insert("operation", operation);
        options.insert("resolvedPackagePath", packagePath);
        options.insert("packageSha256", actualSha256);
        options.insert("signature", signature);
        options.insert("workingDirectory", QFileInfo(packagePath).absolutePath());
        options.insert("timeoutMs", waitWarningMs);
        options.insert("maxOutputBytes", 256 * 1024);
        adjusted.insert("payload", options);
        startProcess(adjusted, program, arguments);
    });
    watcher->setFuture(QtConcurrent::run([inputs, package, cancelled, progress] {
        return createArtifactManifest(package.absolutePath(), inputs, true, false,
                                      cancelled, progress);
    }));
}

void AgentRuntime::executeApplicationUninstall(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    if (envelope.value("approvalPolicy").toString() != "ASK_EVERY_TIME") {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  "APPROVAL_POLICY_REQUIRED",
                  tr("安装、修复和卸载必须逐次审批，设备端拒绝较弱审批策略"));
        return;
    }
    QString packageId = payload.value("packageId").toString().trimmed();
    const int waitWarningMs = payload.value("waitWarningMs").toInt(600000);
#ifdef Q_OS_WIN
    static const QRegularExpression packagePattern(QStringLiteral(
        "^\\{[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\\}$"));
#else
    static const QRegularExpression packagePattern(QStringLiteral("^[a-z0-9][a-z0-9+.-]{0,127}$"));
#endif
    if (!packagePattern.match(packageId).hasMatch()
            || waitWarningMs < 30000 || waitWarningMs > 3600000) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("应用包标识或等待告警时间无效"));
        return;
    }
#ifdef Q_OS_WIN
    packageId = packageId.toUpper();
    const QString windowsDirectory = qEnvironmentVariable("WINDIR");
    const QString program = QDir(windowsDirectory).filePath("System32/msiexec.exe");
    const QStringList arguments{QStringLiteral("/x"), packageId, QStringLiteral("/qn"),
                                QStringLiteral("/norestart")};
#else
    if (packageId == "myfolder-client" || packageId == "myfolder-agent") {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"packageId", packageId}},
                  "PROTECTED_APPLICATION", tr("MyFolder Agent 自身不能通过普通应用卸载能力移除"));
        return;
    }
    const QString program = QStringLiteral("/usr/bin/dpkg");
    const QStringList arguments{QStringLiteral("--remove"), packageId};
#endif
    if (!QFileInfo(program).isExecutable()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"program", program}},
                  "INSTALLER_BACKEND_UNAVAILABLE", tr("当前平台的系统卸载后端不可用"));
        return;
    }
    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("operation", "UNINSTALL");
    options.insert("packageId", packageId);
    options.insert("timeoutMs", waitWarningMs);
    options.insert("maxOutputBytes", 256 * 1024);
    adjusted.insert("payload", options);
    startProcess(adjusted, program, arguments);
}

bool AgentRuntime::fullAccessHarnessActive() const
{
    return m_authorityHarnessPolicy == "FULL_ACCESS"
            && m_authorityActivationState == "ACTIVE";
}

bool AgentRuntime::isAuthorizedPath(const QString &canonicalPath) const
{
    if (!m_currentLocalTask.isEmpty()) {
        QString candidate = QDir::cleanPath(QDir::fromNativeSeparators(canonicalPath));
#ifdef Q_OS_WIN
        candidate = candidate.toCaseFolded();
#endif
        for (QString root : m_localReadRoots.value(m_currentLocalTask)) {
#ifdef Q_OS_WIN
            root = root.toCaseFolded();
#endif
            if (candidate == root || candidate.startsWith(root.endsWith('/') ? root : root + '/')) return true;
        }
        return false;
    }
    if (fullAccessHarnessActive()) return true;
    QString candidate = QDir::cleanPath(QDir::fromNativeSeparators(canonicalPath));
#ifdef Q_OS_WIN
    candidate = candidate.toLower();
#endif
    for (const QJsonObject &workspace : m_workspaces) {
        QString root = QDir::cleanPath(QDir::fromNativeSeparators(workspace.value("path").toString()));
#ifdef Q_OS_WIN
        root = root.toLower();
#endif
        if (candidate == root || candidate.startsWith(root + '/')) return true;
    }
    return false;
}

QString AgentRuntime::resolveAuthorizedExistingPath(const QString &path, bool requireDirectory,
                                                    QString *code, QString *message) const
{
    if (path.trimmed().isEmpty() || path.size() > 2048) {
        *code = "INVALID_PATH";
        *message = tr("路径不能为空或超过 2048 字符");
        return {};
    }
    const QFileInfo info(QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed())));
    const QString canonical = info.canonicalFilePath();
    if (canonical.isEmpty() || !info.exists()) {
        *code = "PATH_NOT_FOUND";
        *message = tr("目标路径不存在");
        return {};
    }
    if (requireDirectory && !info.isDir()) {
        *code = "NOT_A_DIRECTORY";
        *message = tr("目标路径不是目录");
        return {};
    }
    if (!requireDirectory && !info.isFile()) {
        *code = "NOT_A_FILE";
        *message = tr("目标路径不是普通文件");
        return {};
    }
    if (!isAuthorizedPath(canonical)) {
        *code = "PATH_NOT_AUTHORIZED";
        *message = tr("Full Access 尚未实际激活，只能访问已经授权的工作区");
        return {};
    }
    return canonical;
}

QString AgentRuntime::resolveAuthorizedExistingEntry(const QString &path, QString *code,
                                                      QString *message) const
{
    if (path.trimmed().isEmpty() || path.size() > 2048) {
        *code = "INVALID_PATH";
        *message = tr("路径不能为空或超过 2048 字符");
        return {};
    }
    const QFileInfo info(QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed())));
    const QString canonical = info.canonicalFilePath();
    if (canonical.isEmpty() || !info.exists()) {
        *code = "PATH_NOT_FOUND";
        *message = tr("目标路径不存在");
        return {};
    }
    if (!info.isFile() && !info.isDir()) {
        *code = "UNSUPPORTED_ENTRY_TYPE";
        *message = tr("目标不是普通文件或目录");
        return {};
    }
    if (info.isSymLink()) {
        *code = "SYMLINK_MUTATION_FORBIDDEN";
        *message = tr("变更类操作不直接修改符号链接");
        return {};
    }
    if (!isAuthorizedPath(canonical)) {
        *code = "PATH_NOT_AUTHORIZED";
        *message = tr("Full Access 尚未实际激活，只能访问已经授权的工作区");
        return {};
    }
    return canonical;
}

QString AgentRuntime::resolveAuthorizedTargetPath(const QString &path, QString *code,
                                                   QString *message) const
{
    if (path.trimmed().isEmpty() || path.size() > 2048) {
        *code = "INVALID_PATH";
        *message = tr("路径不能为空或超过 2048 字符");
        return {};
    }
    const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed()));
    QFileInfo target(cleaned);
    if (target.fileName().isEmpty() || target.fileName() == "." || target.fileName() == "..") {
        *code = "INVALID_PATH";
        *message = tr("目标路径必须包含有效的文件或目录名称");
        return {};
    }
    QString resolved;
    if (target.exists()) {
        if (target.isSymLink()) {
            *code = "SYMLINK_MUTATION_FORBIDDEN";
            *message = tr("变更类操作不直接修改符号链接");
            return {};
        }
        resolved = target.canonicalFilePath();
    } else {
        const QFileInfo parent(target.absolutePath());
        const QString canonicalParent = parent.canonicalFilePath();
        if (canonicalParent.isEmpty() || !parent.exists() || !parent.isDir()) {
            *code = "PARENT_NOT_FOUND";
            *message = tr("目标路径的父目录不存在");
            return {};
        }
        resolved = QDir::cleanPath(QDir(canonicalParent).filePath(target.fileName()));
    }
    if (resolved.isEmpty() || !isAuthorizedPath(resolved)) {
        *code = "PATH_NOT_AUTHORIZED";
        *message = tr("Standard 模式只能修改已经授权的工作区");
        return {};
    }
    return resolved;
}

bool AgentRuntime::isWorkspaceRoot(const QString &canonicalPath) const
{
    QString candidate = QDir::cleanPath(QDir::fromNativeSeparators(canonicalPath));
#ifdef Q_OS_WIN
    candidate = candidate.toLower();
#endif
    for (const QJsonObject &workspace : m_workspaces) {
        QString root = QDir::cleanPath(QDir::fromNativeSeparators(workspace.value("path").toString()));
#ifdef Q_OS_WIN
        root = root.toLower();
#endif
        if (candidate == root) return true;
    }
    return false;
}

QString AgentRuntime::workspaceRootForPath(const QString &canonicalPath) const
{
    QString candidate = QDir::cleanPath(QDir::fromNativeSeparators(canonicalPath));
#ifdef Q_OS_WIN
    const QString comparable = candidate.toLower();
#else
    const QString comparable = candidate;
#endif
    QString matched;
    qsizetype matchedLength = -1;
    for (const QJsonObject &workspace : m_workspaces) {
        const QString originalRoot = QDir::cleanPath(
                QDir::fromNativeSeparators(workspace.value("path").toString()));
#ifdef Q_OS_WIN
        const QString root = originalRoot.toLower();
#else
        const QString root = originalRoot;
#endif
        if ((comparable == root || comparable.startsWith(root + '/'))
                && root.size() > matchedLength) {
            matched = originalRoot;
            matchedLength = root.size();
        }
    }
    return matched;
}

void AgentRuntime::purgeExpiredWorkspaceLocks()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QStringList expired;
    for (auto it = m_workspaceLocks.constBegin(); it != m_workspaceLocks.constEnd(); ++it) {
        if (static_cast<qint64>(it.value().value("expiresAtEpochMs").toDouble()) <= now)
            expired.append(it.key());
    }
    for (const QString &lockId : expired) m_workspaceLocks.remove(lockId);
}

bool AgentRuntime::validateWorkspaceMutationLock(const QStringList &paths,
                                                  const QJsonObject &payload,
                                                  QString *code, QString *message,
                                                  QJsonObject *details)
{
    purgeExpiredWorkspaceLocks();
    const QString supplied = payload.value("workspaceLockId").toString().trimmed();
    QSet<QString> roots;
    for (const QString &path : paths) {
        const QString root = workspaceRootForPath(path);
        if (!root.isEmpty()) {
            roots.insert(root);
        } else if (!supplied.isEmpty()) {
            *code = "WORKSPACE_LOCK_SCOPE_MISMATCH";
            *message = tr("提供的工作区锁不能用于授权工作区之外的路径");
            if (details) details->insert("path", path);
            return false;
        }
    }
    if (!supplied.isEmpty() && !m_workspaceLocks.contains(supplied)) {
        *code = "WORKSPACE_LOCK_INVALID";
        *message = tr("工作区锁不存在或已经过期");
        return false;
    }
    QSet<QString> suppliedRoots;
    if (!supplied.isEmpty()) {
        for (const QJsonValue &value : m_workspaceLocks.value(supplied).value("paths").toArray())
            suppliedRoots.insert(value.toString());
        for (const QString &root : roots) {
            if (!suppliedRoots.contains(root)) {
                *code = "WORKSPACE_LOCK_SCOPE_MISMATCH";
                *message = tr("提供的工作区锁不覆盖本次变更的全部路径");
                if (details) details->insert("path", root);
                return false;
            }
        }
    }
    for (auto it = m_workspaceLocks.constBegin(); it != m_workspaceLocks.constEnd(); ++it) {
        for (const QJsonValue &value : it.value().value("paths").toArray()) {
            const QString root = value.toString();
            if (roots.contains(root) && it.key() != supplied) {
                *code = "WORKSPACE_LOCKED";
                *message = tr("目标工作区已被另一组 Agent 任务独占锁定");
                if (details) {
                    details->insert("path", root);
                    details->insert("expiresAt", it.value().value("expiresAt"));
                }
                return false;
            }
        }
    }
    return true;
}

QString AgentRuntime::fileSha256(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.errorString();
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        const QByteArray bytes = file.read(1024 * 1024);
        if (bytes.isEmpty() && file.error() != QFile::NoError) {
            *error = file.errorString();
            return {};
        }
        hash.addData(bytes);
    }
    return QString::fromLatin1(hash.result().toHex());
}

void AgentRuntime::executeWorkspaceAuthorize(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString requestedPath = payload.value("path").toString().trimmed();
    const QFileInfo info(QDir::cleanPath(QDir::fromNativeSeparators(requestedPath)));
    const QString canonical = info.canonicalFilePath();
    if (requestedPath.isEmpty() || requestedPath.size() > 2048
            || canonical.isEmpty() || !info.exists() || !info.isDir()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "WORKSPACE_INVALID",
                  tr("授权工作区必须是当前设备上已经存在的目录"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    const QString label = payload.value("label").toString().trimmed().left(128);
    QJsonObject workspace{{"path", canonical},
                          {"label", label.isEmpty() ? info.fileName() : label},
                          {"authorizedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    m_workspaces.insert(canonical, workspace);
    saveState();
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", workspace,
              "OK", tr("工作区已授权"));
}

void AgentRuntime::executeWorkspaceRevoke(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    QString requested = QDir::cleanPath(QDir::fromNativeSeparators(
            envelope.value("payload").toObject().value("path").toString().trimmed()));
    if (requested.isEmpty() || requested.size() > 2048) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "INVALID_PATH",
                  tr("需要撤销的工作区路径无效"));
        return;
    }
    const QString canonical = QFileInfo(requested).canonicalFilePath();
    if (!canonical.isEmpty()) requested = canonical;
#ifdef Q_OS_WIN
    const QString comparable = requested.toLower();
#else
    const QString comparable = requested;
#endif
    QString matchedKey;
    for (auto it = m_workspaces.constBegin(); it != m_workspaces.constEnd(); ++it) {
        QString candidate = QDir::cleanPath(QDir::fromNativeSeparators(it.key()));
#ifdef Q_OS_WIN
        candidate = candidate.toLower();
#endif
        if (candidate == comparable) {
            matchedKey = it.key();
            break;
        }
    }
    if (matchedKey.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "WORKSPACE_NOT_AUTHORIZED",
                  tr("该目录不在授权工作区列表中"));
        return;
    }
    purgeExpiredWorkspaceLocks();
    for (const QJsonObject &lock : m_workspaceLocks) {
        for (const QJsonValue &value : lock.value("paths").toArray()) {
            if (value.toString() == matchedKey) {
                emitEvent(taskId, "FAILED", "FAILED",
                          QJsonObject{{"expiresAt", lock.value("expiresAt")}},
                          "WORKSPACE_LOCKED", tr("工作区仍处于独占锁定状态，请先释放锁"));
                return;
            }
        }
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    const QJsonObject removed = m_workspaces.take(matchedKey);
    saveState();
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"path", removed.value("path")}, {"label", removed.value("label")}},
              "OK", tr("工作区授权已撤销"));
}

void AgentRuntime::executeWorkspaceList(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    emitEvent(taskId, "RUNNING", "RUNNING");
    QJsonArray workspaces;
    QStringList paths = m_workspaces.keys();
    std::sort(paths.begin(), paths.end(), [](const QString &left, const QString &right) {
        return left.compare(right, Qt::CaseInsensitive) < 0;
    });
    for (const QString &path : paths) workspaces.append(m_workspaces.value(path));
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"workspaces", workspaces}, {"count", workspaces.size()},
                          {"harnessPolicy", m_authorityHarnessPolicy}},
              "OK", tr("工作区列表采集完成"));
}

void AgentRuntime::executeWorkspaceLockAcquire(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QJsonArray requestedPaths = payload.value("paths").toArray();
    const int ttlSeconds = payload.value("ttlSeconds").toInt(300);
    if (requestedPaths.isEmpty() || requestedPaths.size() > 16
            || ttlSeconds < 30 || ttlSeconds > 3600) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("工作区锁需要 1 至 16 个路径，租期必须为 30 至 3600 秒"));
        return;
    }
    QSet<QString> roots;
    for (const QJsonValue &value : requestedPaths) {
        if (!value.isString()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                      tr("工作区锁路径必须是字符串"));
            return;
        }
        const QFileInfo info(QDir::cleanPath(QDir::fromNativeSeparators(value.toString().trimmed())));
        const QString canonical = info.canonicalFilePath();
        const QString root = workspaceRootForPath(canonical);
        if (canonical.isEmpty() || !info.isDir() || root.isEmpty()
                || root.compare(canonical,
#ifdef Q_OS_WIN
                                Qt::CaseInsensitive
#else
                                Qt::CaseSensitive
#endif
                                ) != 0) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"path", value}},
                      "WORKSPACE_NOT_AUTHORIZED",
                      tr("独占锁只能作用于当前已授权工作区的根目录"));
            return;
        }
        roots.insert(root);
    }
    purgeExpiredWorkspaceLocks();
    for (const QJsonObject &lock : m_workspaceLocks) {
        for (const QJsonValue &value : lock.value("paths").toArray()) {
            if (roots.contains(value.toString())) {
                emitEvent(taskId, "FAILED", "FAILED",
                          QJsonObject{{"path", value}, {"expiresAt", lock.value("expiresAt")}},
                          "WORKSPACE_LOCKED", tr("至少一个工作区已经被独占锁定"));
                return;
            }
        }
    }
    QStringList ordered = roots.values();
    std::sort(ordered.begin(), ordered.end(), [](const QString &left, const QString &right) {
        return left.compare(right, Qt::CaseInsensitive) < 0;
    });
    QJsonArray paths;
    for (const QString &root : ordered) paths.append(root);
    const QString lockId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QDateTime acquiredAt = QDateTime::currentDateTimeUtc();
    const QDateTime expiresAt = acquiredAt.addSecs(ttlSeconds);
    QJsonObject lock{{"lockId", lockId}, {"paths", paths}, {"ttlSeconds", ttlSeconds},
                     {"acquiredAt", acquiredAt.toString(Qt::ISODateWithMs)},
                     {"expiresAt", expiresAt.toString(Qt::ISODateWithMs)},
                     {"expiresAtEpochMs", static_cast<double>(expiresAt.toMSecsSinceEpoch())}};
    emitEvent(taskId, "RUNNING", "RUNNING");
    m_workspaceLocks.insert(lockId, lock);
    lock.remove("expiresAtEpochMs");
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", lock,
              "OK", tr("工作区独占锁已获取"));
}

void AgentRuntime::executeWorkspaceLockRelease(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QString lockId = envelope.value("payload").toObject()
            .value("lockId").toString().trimmed();
    purgeExpiredWorkspaceLocks();
    if (lockId.isEmpty() || !m_workspaceLocks.contains(lockId)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "WORKSPACE_LOCK_INVALID",
                  tr("工作区锁不存在或已经过期"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    QJsonObject lock = m_workspaceLocks.take(lockId);
    lock.remove("expiresAtEpochMs");
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", lock,
              "OK", tr("工作区独占锁已释放"));
}

void AgentRuntime::executeWorkspaceLockList(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    purgeExpiredWorkspaceLocks();
    QJsonArray locks;
    QStringList ids = m_workspaceLocks.keys();
    std::sort(ids.begin(), ids.end());
    for (const QString &lockId : ids) {
        QJsonObject lock = m_workspaceLocks.value(lockId);
        lock.remove("expiresAtEpochMs");
        locks.append(lock);
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"locks", locks}, {"count", locks.size()}},
              "OK", tr("工作区独占锁列表采集完成"));
}

void AgentRuntime::executeFileList(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const int maxEntries = payload.value("maxEntries").toInt(500);
    QString code;
    QString message;
    const QString path = resolveAuthorizedExistingPath(payload.value("path").toString(), true,
                                                       &code, &message);
    if (path.isEmpty() || maxEntries < 1 || maxEntries > 2000) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  path.isEmpty() ? code : "VALIDATION_FAILED",
                  path.isEmpty() ? message : tr("目录条目上限无效"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    QDirIterator iterator(path, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::NoIteratorFlags);
    QJsonArray entries;
    while (entries.size() < maxEntries && iterator.hasNext()) {
        iterator.next(); const auto info = iterator.fileInfo();
        entries.append(QJsonObject{{"name", info.fileName()}, {"path", info.absoluteFilePath()},
                                   {"type", info.isDir() ? "DIRECTORY" : info.isFile() ? "FILE" : "OTHER"},
                                   {"size", static_cast<double>(info.isFile() ? info.size() : 0)},
                                   {"modifiedAt", info.lastModified().toUTC().toString(Qt::ISODateWithMs)},
                                   {"hidden", info.isHidden()}, {"symbolicLink", info.isSymLink()},
                                   {"readable", info.isReadable()}, {"writable", info.isWritable()}});
    }
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"path", path}, {"entries", entries}, {"count", entries.size()},
                          {"truncated", iterator.hasNext()}, {"order", "FILESYSTEM"}},
              "OK", tr("目录读取完成"));
}

void AgentRuntime::executeFileRead(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const int maxBytes = payload.value("maxBytes").toInt(1024 * 1024);
    QString encoding = payload.value("encoding").toString("AUTO").trimmed().toUpper();
    QString code;
    QString message;
    const QString path = resolveAuthorizedExistingPath(payload.value("path").toString(), false,
                                                       &code, &message);
    if (path.isEmpty() || maxBytes < 1 || maxBytes > 1024 * 1024
            || !QStringList{"AUTO", "TEXT", "BASE64"}.contains(encoding)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  path.isEmpty() ? code : "VALIDATION_FAILED",
                  path.isEmpty() ? message : tr("文件读取参数无效"));
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "FILE_OPEN_FAILED",
                  tr("无法读取文件：%1").arg(file.errorString()));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    const qint64 totalBytes = file.size();
    const QByteArray bytes = file.read(maxBytes);
    if (encoding == "AUTO") encoding = bytes.contains('\0') ? "BASE64" : "TEXT";
    const QString content = encoding == "BASE64"
            ? QString::fromLatin1(bytes.toBase64()) : QString::fromUtf8(bytes);
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"path", path}, {"encoding", encoding}, {"content", content},
                          {"bytesRead", bytes.size()}, {"totalBytes", static_cast<double>(totalBytes)},
                          {"truncated", totalBytes > bytes.size()}},
              "OK", tr("文件读取完成"));
}

void AgentRuntime::executeFileHash(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString path = resolveAuthorizedExistingPath(payload.value("path").toString(), false,
                                                       &code, &message);
    if (path.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "FILE_OPEN_FAILED",
                  tr("无法读取文件：%1").arg(file.errorString()));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 processed = 0;
    qint64 nextProgress = 64LL * 1024 * 1024;
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(1024 * 1024);
        if (chunk.isEmpty() && file.error() != QFile::NoError) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "FILE_READ_FAILED",
                      tr("计算哈希时读取失败：%1").arg(file.errorString()));
            return;
        }
        hash.addData(chunk);
        processed += chunk.size();
        if (processed >= nextProgress) {
            emitEvent(taskId, "PROGRESS", "RUNNING",
                      QJsonObject{{"processedBytes", static_cast<double>(processed)},
                                  {"totalBytes", static_cast<double>(file.size())}});
            nextProgress += 64LL * 1024 * 1024;
        }
    }
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"path", path}, {"algorithm", "SHA256"},
                          {"sha256", QString::fromLatin1(hash.result().toHex())},
                          {"size", static_cast<double>(processed)}},
              "OK", tr("SHA-256 计算完成"));
}

void AgentRuntime::executeFileSearch(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString query = payload.value("query").toString();
    const QString mode = payload.value("mode").toString("BOTH").trimmed().toUpper();
    const bool recursive = payload.value("recursive").toBool(true);
    const int maxResults = payload.value("maxResults").toInt(200);
    const int maxFiles = payload.value("maxFiles").toInt(2000);
    const int maxDepth = payload.value("maxDepth").toInt(16);
    QString code;
    QString message;
    const QString root = resolveAuthorizedExistingPath(payload.value("root").toString(), true,
                                                       &code, &message);
    if (root.isEmpty() || query.trimmed().isEmpty() || query.size() > 256
            || !QStringList{"NAME", "CONTENT", "BOTH"}.contains(mode)
            || maxResults < 1 || maxResults > 500 || maxFiles < 1 || maxFiles > 5000
            || maxDepth < 0 || maxDepth > 32) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  root.isEmpty() ? code : "VALIDATION_FAILED",
                  root.isEmpty() ? message : tr("文件搜索参数无效"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    QJsonArray results;
    QList<QPair<QString, int>> directories{{root, 0}};
    int scannedFiles = 0;
    int scannedEntries = 0;
    bool truncated = false;
    while (!directories.isEmpty() && results.size() < maxResults && scannedFiles < maxFiles) {
        const auto current = directories.takeFirst();
        const QFileInfoList entries = QDir(current.first).entryInfoList(
                QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo &info : entries) {
            if (++scannedEntries > maxFiles * 4 + 1000) { truncated = true; break; }
            if (info.isSymLink()) continue;
            const bool nameMatched = mode != "CONTENT"
                    && info.fileName().contains(query, Qt::CaseInsensitive);
            bool contentMatched = false;
            int lineNumber = 0;
            QString preview;
            if (info.isFile()) {
                scannedFiles++;
                if (mode != "NAME" && info.size() <= 1024 * 1024) {
                    QFile candidate(info.absoluteFilePath());
                    if (candidate.open(QIODevice::ReadOnly)) {
                        const QByteArray bytes = candidate.read(1024 * 1024);
                        if (!bytes.contains('\0')) {
                            const QString text = QString::fromUtf8(bytes);
                            const int index = text.indexOf(query, 0, Qt::CaseInsensitive);
                            if (index >= 0) {
                                contentMatched = true;
                                lineNumber = text.left(index).count('\n') + 1;
                                preview = text.mid(std::max(0, index - 60), 180)
                                        .replace('\r', ' ').replace('\n', ' ');
                            }
                        }
                    }
                }
            } else if (info.isDir() && recursive && current.second < maxDepth) {
                directories.append({info.absoluteFilePath(), current.second + 1});
            }
            if (nameMatched || contentMatched) {
                QJsonArray matchKinds;
                if (nameMatched) matchKinds.append("NAME");
                if (contentMatched) matchKinds.append("CONTENT");
                results.append(QJsonObject{{"path", info.absoluteFilePath()},
                                           {"name", info.fileName()},
                                           {"type", info.isDir() ? "DIRECTORY" : "FILE"},
                                           {"size", static_cast<double>(info.isFile() ? info.size() : 0)},
                                           {"matchKinds", matchKinds}, {"line", lineNumber},
                                           {"preview", preview}});
                if (results.size() >= maxResults) { truncated = true; break; }
            }
            if (scannedFiles >= maxFiles) { truncated = true; break; }
            if (scannedFiles > 0 && scannedFiles % 250 == 0) {
                emitEvent(taskId, "PROGRESS", "RUNNING",
                          QJsonObject{{"scannedFiles", scannedFiles},
                                      {"matches", results.size()}});
            }
        }
        if (truncated && (scannedEntries > maxFiles * 4 + 1000 || scannedFiles >= maxFiles)) break;
    }
    if (!directories.isEmpty()) truncated = true;
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"root", root}, {"query", query}, {"mode", mode},
                          {"results", results}, {"count", results.size()},
                          {"scannedFiles", scannedFiles}, {"truncated", truncated}},
              "OK", tr("文件搜索完成"));
}

void AgentRuntime::executeFileWrite(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString encoding = payload.value("encoding").toString("TEXT").trimmed().toUpper();
    if (!payload.value("content").isString() || !QStringList{"TEXT", "BASE64"}.contains(encoding)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("文件内容或编码无效"));
        return;
    }
    const QString content = payload.value("content").toString();
    QByteArray bytes;
    if (encoding == "TEXT") {
        bytes = content.toUtf8();
    } else {
        const QByteArray encoded = content.toLatin1();
        bytes = QByteArray::fromBase64(encoded);
        if (!encoded.isEmpty() && bytes.isEmpty()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "BASE64_INVALID",
                      tr("Base64 文件内容无法解码"));
            return;
        }
    }
    if (bytes.size() > 4 * 1024 * 1024) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "CONTENT_TOO_LARGE",
                  tr("单次原子写入最多支持 4 MiB"));
        return;
    }
    QString code;
    QString message;
    const QString path = resolveAuthorizedTargetPath(payload.value("path").toString(), &code, &message);
    if (path.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    QJsonObject lockDetails;
    if (!validateWorkspaceMutationLock({path}, payload, &code, &message, &lockDetails)) {
        emitEvent(taskId, "FAILED", "FAILED", lockDetails, code, message);
        return;
    }
    const QFileInfo existing(path);
    const bool overwrite = payload.value("overwrite").toBool(false);
    const QString expected = payload.value("expectedSha256").toString().trimmed().toLower();
    if (existing.exists()) {
        if (!existing.isFile() || existing.isSymLink()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "NOT_A_WRITABLE_FILE",
                      tr("目标已存在但不是可覆盖的普通文件"));
            return;
        }
        if (!overwrite) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "DESTINATION_EXISTS",
                      tr("目标文件已存在；覆盖需要显式 overwrite 与当前 SHA-256"));
            return;
        }
        if (expected.isEmpty()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "PRECONDITION_REQUIRED",
                      tr("覆盖现有文件必须提供 expectedSha256，防止并发覆盖"));
            return;
        }
        QString hashError;
        const QString actual = fileSha256(path, &hashError);
        if (actual.isEmpty() || actual.compare(expected, Qt::CaseInsensitive) != 0) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"actualSha256", actual}},
                      actual.isEmpty() ? "FILE_READ_FAILED" : "PRECONDITION_FAILED",
                      actual.isEmpty() ? tr("读取现有文件失败：%1").arg(hashError)
                                       : tr("文件已在其他操作中发生变化，拒绝覆盖"));
            return;
        }
    } else if (!expected.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "PRECONDITION_FAILED",
                  tr("目标文件不存在，但请求要求匹配已有 SHA-256"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        const QString error = file.errorString();
        file.cancelWriting();
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "ATOMIC_WRITE_FAILED",
                  tr("原子写入失败：%1").arg(error));
        return;
    }
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"path", path}, {"bytesWritten", bytes.size()},
                          {"sha256", QString::fromLatin1(
                               QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())},
                          {"created", !existing.exists()}},
              "OK", existing.exists() ? tr("文件已原子替换") : tr("文件已创建"));
}

void AgentRuntime::executeFileApplyPatch(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString patch = payload.value("patch").toString();
    const QString expected = payload.value("expectedSha256").toString().trimmed().toLower();
    if (!payload.value("patch").isString() || patch.trimmed().isEmpty()
            || patch.size() > 2'000'000
            || !QRegularExpression(QStringLiteral("^[0-9a-fA-F]{64}$")).match(expected).hasMatch()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                  tr("补丁内容或 expectedSha256 无效"));
        return;
    }
    QString code;
    QString message;
    const QString path = resolveAuthorizedExistingEntry(payload.value("path").toString(),
                                                          &code, &message);
    if (path.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    QJsonObject lockDetails;
    if (!validateWorkspaceMutationLock({path}, payload, &code, &message, &lockDetails)) {
        emitEvent(taskId, "FAILED", "FAILED", lockDetails, code, message);
        return;
    }
    const QFileInfo info(path);
    if (!info.isFile() || info.size() > 4 * 1024 * 1024) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  info.isFile() ? "FILE_TOO_LARGE" : "NOT_A_FILE",
                  info.isFile() ? tr("apply_patch 仅支持不超过 4 MiB 的文本文件")
                                : tr("apply_patch 只能修改普通文件"));
        return;
    }
    QString hashError;
    const QString beforeHash = fileSha256(path, &hashError);
    if (beforeHash.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "FILE_READ_FAILED",
                  tr("读取目标文件失败：%1").arg(hashError));
        return;
    }
    if (beforeHash.compare(expected, Qt::CaseInsensitive) != 0) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"actualSha256", beforeHash}},
                  "PRECONDITION_FAILED", tr("目标文件已经变化，拒绝应用补丁"));
        return;
    }
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "FILE_READ_FAILED",
                  tr("读取目标文件失败：%1").arg(source.errorString()));
        return;
    }
    const QByteArray original = source.readAll();
    source.close();
    QByteArray patched;
    QJsonObject summary;
    QJsonObject details;
    if (!applyUnifiedPatch(original, patch, payload.contains("finalNewline"),
                           payload.value("finalNewline").toBool(), &patched, &summary,
                           &code, &message, &details)) {
        emitEvent(taskId, "FAILED", "FAILED", details, code, message);
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    QSaveFile destination(path);
    destination.setDirectWriteFallback(false);
    if (!destination.open(QIODevice::WriteOnly)
            || destination.write(patched) != patched.size() || !destination.commit()) {
        const QString error = destination.errorString();
        destination.cancelWriting();
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "ATOMIC_WRITE_FAILED",
                  tr("补丁结果原子提交失败：%1").arg(error));
        return;
    }
    summary.insert("path", path);
    summary.insert("bytesBefore", original.size());
    summary.insert("bytesAfter", patched.size());
    summary.insert("sha256Before", beforeHash);
    summary.insert("sha256After", QString::fromLatin1(
            QCryptographicHash::hash(patched, QCryptographicHash::Sha256).toHex()));
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", summary,
              "OK", tr("补丁已原子应用"));
}

void AgentRuntime::executeFileMkdir(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString path = resolveAuthorizedTargetPath(
            payload.value("path").toString(), &code, &message);
    if (path.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    QJsonObject lockDetails;
    if (!validateWorkspaceMutationLock({path}, payload, &code, &message, &lockDetails)) {
        emitEvent(taskId, "FAILED", "FAILED", lockDetails, code, message);
        return;
    }
    if (QFileInfo::exists(path)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "DESTINATION_EXISTS",
                  tr("目标路径已经存在"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    const QFileInfo target(path);
    if (!QDir(target.absolutePath()).mkdir(target.fileName())) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "DIRECTORY_CREATE_FAILED",
                  tr("无法创建目录，请检查权限或名称"));
        return;
    }
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", QJsonObject{{"path", path}},
              "OK", tr("目录已创建"));
}

void AgentRuntime::executeFileCopy(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString source = resolveAuthorizedExistingEntry(payload.value("source").toString(),
                                                           &code, &message);
    if (source.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    if (!QFileInfo(source).isFile()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "NOT_A_FILE",
                  tr("file.copy 当前只复制普通文件"));
        return;
    }
    const QString destination = resolveAuthorizedTargetPath(payload.value("destination").toString(),
                                                             &code, &message);
    if (destination.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    QJsonObject lockDetails;
    if (!validateWorkspaceMutationLock({destination}, payload, &code, &message, &lockDetails)) {
        emitEvent(taskId, "FAILED", "FAILED", lockDetails, code, message);
        return;
    }
    if (QDir::cleanPath(source) == QDir::cleanPath(destination)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "SOURCE_EQUALS_DESTINATION",
                  tr("源文件和目标文件不能相同"));
        return;
    }
    const QFileInfo existing(destination);
    const bool overwrite = payload.value("overwrite").toBool(false);
    const QString expected = payload.value("expectedDestinationSha256").toString().trimmed().toLower();
    if (existing.exists()) {
        if (!existing.isFile() || existing.isSymLink()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "NOT_A_WRITABLE_FILE",
                      tr("目标已存在但不是可覆盖的普通文件"));
            return;
        }
        if (!overwrite || expected.isEmpty()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                      overwrite ? "PRECONDITION_REQUIRED" : "DESTINATION_EXISTS",
                      overwrite ? tr("覆盖目标文件必须提供其当前 SHA-256") : tr("目标文件已存在"));
            return;
        }
        QString hashError;
        const QString actual = fileSha256(destination, &hashError);
        if (actual.isEmpty() || actual.compare(expected, Qt::CaseInsensitive) != 0) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"actualSha256", actual}},
                      actual.isEmpty() ? "FILE_READ_FAILED" : "PRECONDITION_FAILED",
                      actual.isEmpty() ? tr("读取目标文件失败：%1").arg(hashError)
                                       : tr("目标文件已经发生变化，拒绝覆盖"));
            return;
        }
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    qint64 copied = 0;
    QString copyError;
    if (!copyFileAtomically(source, destination, &copied, &copyError)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "FILE_COPY_FAILED",
                  tr("复制文件失败：%1").arg(copyError));
        return;
    }
    QString hashError;
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"source", source}, {"destination", destination},
                          {"bytesCopied", static_cast<double>(copied)},
                          {"sha256", fileSha256(destination, &hashError)}},
              "OK", tr("文件已复制"));
}

void AgentRuntime::executeFileMove(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString source = resolveAuthorizedExistingEntry(payload.value("source").toString(),
                                                           &code, &message);
    if (source.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    if (!QFileInfo(source).isFile()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "NOT_A_FILE",
                  tr("file.move 当前只移动或重命名普通文件"));
        return;
    }
    const QString destination = resolveAuthorizedTargetPath(payload.value("destination").toString(),
                                                             &code, &message);
    if (destination.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    QJsonObject lockDetails;
    if (!validateWorkspaceMutationLock({source, destination}, payload,
                                       &code, &message, &lockDetails)) {
        emitEvent(taskId, "FAILED", "FAILED", lockDetails, code, message);
        return;
    }
    if (QDir::cleanPath(source) == QDir::cleanPath(destination)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "SOURCE_EQUALS_DESTINATION",
                  tr("源文件和目标文件不能相同"));
        return;
    }
    if (QFileInfo::exists(destination)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "DESTINATION_EXISTS",
                  tr("移动目标已经存在；为避免覆盖损失，file.move 不覆盖目标"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    bool atomic = QFile::rename(source, destination);
    if (!atomic) {
        qint64 copied = 0;
        QString copyError;
        if (!copyFileAtomically(source, destination, &copied, &copyError)) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "FILE_MOVE_FAILED",
                      tr("跨文件系统移动时复制失败：%1").arg(copyError));
            return;
        }
        if (!QFile::remove(source)) {
            QFile::remove(destination);
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "SOURCE_REMOVE_FAILED",
                      tr("目标副本已经回滚，但无法删除原文件"));
            return;
        }
    }
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"source", source}, {"destination", destination}, {"atomic", atomic}},
              "OK", atomic ? tr("文件已原子移动或重命名") : tr("文件已跨文件系统移动"));
}

void AgentRuntime::executeFileDelete(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString path = resolveAuthorizedExistingEntry(payload.value("path").toString(),
                                                         &code, &message);
    if (path.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), code, message);
        return;
    }
    QJsonObject lockDetails;
    if (!validateWorkspaceMutationLock({path}, payload, &code, &message, &lockDetails)) {
        emitEvent(taskId, "FAILED", "FAILED", lockDetails, code, message);
        return;
    }
    const QFileInfo info(path);
    if (isWorkspaceRoot(path) || QDir(path).isRoot()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "PROTECTED_PATH",
                  tr("不能删除文件系统根目录或授权工作区根目录"));
        return;
    }
    const bool recursive = payload.value("recursive").toBool(false);
    if (info.isDir() && !recursive && !QDir(path).entryList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "DIRECTORY_NOT_EMPTY",
                  tr("目录不是空目录；递归删除必须明确设置 recursive"));
        return;
    }
    emitEvent(taskId, "RUNNING", "RUNNING");
    const bool removed = info.isDir()
            ? (recursive ? QDir(path).removeRecursively()
                         : QDir(info.absolutePath()).rmdir(info.fileName()))
            : QFile::remove(path);
    if (!removed) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "DELETE_FAILED",
                  tr("删除失败，请检查权限、占用状态或目录内容"));
        return;
    }
    emitEvent(taskId, "SUCCEEDED", "SUCCEEDED",
              QJsonObject{{"path", path}, {"type", info.isDir() ? "DIRECTORY" : "FILE"},
                          {"recursive", recursive}},
              "OK", tr("目标已删除"));
}

void AgentRuntime::executeGitStatus(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString repository = resolveAuthorizedExistingPath(
            payload.value("repository").toString(), true, &code, &message);
    const int maxEntries = payload.value("maxEntries").toInt(500);
    if (repository.isEmpty() || maxEntries < 1 || maxEntries > 2000) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  repository.isEmpty() ? code : "VALIDATION_FAILED",
                  repository.isEmpty() ? message : tr("Git 状态条目上限无效"));
        return;
    }
    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("repository", repository);
    options.insert("workingDirectory", repository);
    options.insert("timeoutMs", 30000);
    options.insert("maxOutputBytes", 4 * 1024 * 1024);
    options.insert("environment", QJsonObject{{"GIT_OPTIONAL_LOCKS", "0"},
                                               {"LC_ALL", "C.UTF-8"}, {"LANG", "C.UTF-8"}});
    adjusted.insert("payload", options);
    QStringList arguments{"-c", "core.quotepath=false", "-C", repository,
                          "status", "--porcelain=v1", "-z", "--branch"};
    arguments.append(payload.value("includeUntracked").toBool(true)
                     ? "--untracked-files=all" : "--untracked-files=no");
    startProcess(adjusted, "git", arguments);
}

void AgentRuntime::executeGitDiff(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString repository = resolveAuthorizedExistingPath(
            payload.value("repository").toString(), true, &code, &message);
    const int contextLines = payload.value("contextLines").toInt(3);
    const int maxOutputBytes = payload.value("maxOutputBytes").toInt(1024 * 1024);
    const QJsonArray requestedPaths = payload.value("paths").toArray();
    if (repository.isEmpty() || contextLines < 0 || contextLines > 20
            || maxOutputBytes < 4096 || maxOutputBytes > 4 * 1024 * 1024
            || requestedPaths.size() > 128) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  repository.isEmpty() ? code : "VALIDATION_FAILED",
                  repository.isEmpty() ? message : tr("Git diff 参数超出允许范围"));
        return;
    }
    QStringList paths;
    for (const QJsonValue &value : requestedPaths) {
        if (!value.isString() || value.toString().isEmpty() || value.toString().size() > 1024) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                      tr("Git diff 路径参数无效"));
            return;
        }
        paths.append(value.toString());
    }
    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("repository", repository);
    options.insert("workingDirectory", repository);
    options.insert("timeoutMs", 60000);
    options.insert("maxOutputBytes", maxOutputBytes);
    options.insert("environment", QJsonObject{{"GIT_OPTIONAL_LOCKS", "0"},
                                               {"LC_ALL", "C.UTF-8"}, {"LANG", "C.UTF-8"}});
    adjusted.insert("payload", options);
    QStringList arguments{"-c", "core.quotepath=false", "-C", repository,
                          "--no-pager", "diff", "--no-ext-diff", "--no-color",
                          QString("--unified=%1").arg(contextLines)};
    if (payload.value("staged").toBool(false)) arguments.append("--cached");
    arguments.append("--");
    arguments.append(paths);
    startProcess(adjusted, "git", arguments);
}

void AgentRuntime::executeGitLog(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString repository = resolveAuthorizedExistingPath(
            payload.value("repository").toString(), true, &code, &message);
    const int maxCount = payload.value("maxCount").toInt(20);
    const QString ref = payload.value("ref").toString().trimmed();
    if (repository.isEmpty() || maxCount < 1 || maxCount > 100
            || ref.size() > 256 || ref.startsWith('-')) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  repository.isEmpty() ? code : "VALIDATION_FAILED",
                  repository.isEmpty() ? message : tr("Git log 参数无效"));
        return;
    }
    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("repository", repository);
    options.insert("workingDirectory", repository);
    options.insert("timeoutMs", 30000);
    options.insert("maxOutputBytes", 2 * 1024 * 1024);
    options.insert("environment", QJsonObject{{"GIT_OPTIONAL_LOCKS", "0"},
                                               {"LC_ALL", "C.UTF-8"}, {"LANG", "C.UTF-8"}});
    adjusted.insert("payload", options);
    QStringList arguments{"-C", repository, "--no-pager", "log", "--no-color",
                          QString("--max-count=%1").arg(maxCount),
                          "--format=%H%x1f%P%x1f%an%x1f%ae%x1f%aI%x1f%s%x1e"};
    if (!ref.isEmpty()) arguments.append(ref);
    startProcess(adjusted, "git", arguments);
}

void AgentRuntime::executeGitBranchCreate(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString repository = resolveAuthorizedExistingPath(
            payload.value("repository").toString(), true, &code, &message);
    const QString branch = payload.value("branch").toString().trimmed();
    const QString expectedHead = payload.value("expectedHead").toString().trimmed().toLower();
    const QString lockId = payload.value("workspaceLockId").toString().trimmed();
    const bool validBranch = QRegularExpression("^[A-Za-z0-9][A-Za-z0-9._/-]{0,127}$")
            .match(branch).hasMatch()
            && !branch.contains("..") && !branch.contains("//") && !branch.contains("@{")
            && !branch.endsWith('/') && !branch.endsWith('.') && !branch.endsWith(".lock");
    const bool validHead = QRegularExpression("^[0-9a-f]{40}([0-9a-f]{24})?$")
            .match(expectedHead).hasMatch();
    if (repository.isEmpty() || !validBranch || !validHead || lockId.isEmpty()) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  repository.isEmpty() ? code : lockId.isEmpty()
                  ? "WORKSPACE_LOCK_REQUIRED" : "VALIDATION_FAILED",
                  repository.isEmpty() ? message : lockId.isEmpty()
                  ? tr("创建分支必须携带有效工作区锁") : tr("分支名称或 expectedHead 无效"));
        return;
    }
    QJsonObject lockDetails;
    if (!validateWorkspaceMutationLock({repository}, payload, &code, &message, &lockDetails)) {
        emitEvent(taskId, "FAILED", "FAILED", lockDetails, code, message);
        return;
    }
    QString actualHead;
    QString headError;
    if (!readGitHead(repository, &actualHead, &headError)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "GIT_HEAD_READ_FAILED",
                  tr("读取当前 Git HEAD 失败：%1").arg(headError));
        return;
    }
    if (actualHead != expectedHead) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"actualHead", actualHead}},
                  "PRECONDITION_FAILED", tr("Git HEAD 已经变化，拒绝创建分支"));
        return;
    }
    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("repository", repository);
    options.insert("workingDirectory", repository);
    options.insert("timeoutMs", 30000);
    options.insert("maxOutputBytes", 256 * 1024);
    options.insert("environment", QJsonObject{{"GIT_OPTIONAL_LOCKS", "0"},
                                               {"LC_ALL", "C.UTF-8"}, {"LANG", "C.UTF-8"}});
    adjusted.insert("payload", options);
    startProcess(adjusted, "git", {"-C", repository, "branch", branch, expectedHead});
}

void AgentRuntime::executeGitCommit(const QJsonObject &envelope)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    QString code;
    QString message;
    const QString repository = resolveAuthorizedExistingPath(
            payload.value("repository").toString(), true, &code, &message);
    const QString commitMessage = payload.value("message").toString();
    const QString expectedHead = payload.value("expectedHead").toString().trimmed().toLower();
    const QString lockId = payload.value("workspaceLockId").toString().trimmed();
    const QJsonArray requestedPaths = payload.value("paths").toArray();
    if (repository.isEmpty() || commitMessage.trimmed().isEmpty() || commitMessage.size() > 10000
            || !QRegularExpression("^[0-9a-f]{40}([0-9a-f]{24})?$").match(expectedHead).hasMatch()
            || lockId.isEmpty() || requestedPaths.isEmpty() || requestedPaths.size() > 128) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(),
                  repository.isEmpty() ? code : lockId.isEmpty()
                  ? "WORKSPACE_LOCK_REQUIRED" : "VALIDATION_FAILED",
                  repository.isEmpty() ? message : lockId.isEmpty()
                  ? tr("创建提交必须携带有效工作区锁") : tr("提交消息、路径或 expectedHead 无效"));
        return;
    }
    QJsonObject lockDetails;
    if (!validateWorkspaceMutationLock({repository}, payload, &code, &message, &lockDetails)) {
        emitEvent(taskId, "FAILED", "FAILED", lockDetails, code, message);
        return;
    }
    QStringList paths;
    for (const QJsonValue &value : requestedPaths) {
        if (!value.isString()) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "VALIDATION_FAILED",
                      tr("提交路径必须是字符串"));
            return;
        }
        const QString raw = QDir::fromNativeSeparators(value.toString().trimmed());
        const QString path = QDir::cleanPath(raw);
        const QStringList segments = raw.split('/', Qt::KeepEmptyParts);
        if (raw.isEmpty() || raw.size() > 1024 || raw.startsWith(':')
                || QDir::isAbsolutePath(raw) || segments.contains("..")
                || path == ".." || path.startsWith("../")) {
            emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"path", value}},
                      "VALIDATION_FAILED", tr("提交只接受仓库内的明确相对路径"));
            return;
        }
        paths.append(path);
    }
    QString actualHead;
    QString headError;
    if (!readGitHead(repository, &actualHead, &headError)) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject(), "GIT_HEAD_READ_FAILED",
                  tr("读取当前 Git HEAD 失败：%1").arg(headError));
        return;
    }
    if (actualHead != expectedHead) {
        emitEvent(taskId, "FAILED", "FAILED", QJsonObject{{"actualHead", actualHead}},
                  "PRECONDITION_FAILED", tr("Git HEAD 已经变化，拒绝创建提交"));
        return;
    }
    QJsonObject adjusted = envelope;
    QJsonObject options = payload;
    options.insert("repository", repository);
    options.insert("headBefore", actualHead);
    options.insert("paths", QJsonArray::fromStringList(paths));
    options.insert("workingDirectory", repository);
    options.insert("timeoutMs", 60000);
    options.insert("maxOutputBytes", 1024 * 1024);
    options.insert("environment", QJsonObject{{"GIT_OPTIONAL_LOCKS", "0"},
                                               {"LC_ALL", "C.UTF-8"}, {"LANG", "C.UTF-8"}});
    adjusted.insert("payload", options);
    const QString disabledHooks = QDir(QDir::tempPath()).filePath(
            "myfolder-disabled-git-hooks-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    QStringList arguments{"-c", "core.hooksPath=" + disabledHooks, "-C", repository,
                          "commit", "--only", "--no-verify", "--no-gpg-sign",
                          "-m", commitMessage, "--"};
    arguments.append(paths);
    startProcess(adjusted, "git", arguments);
}

void AgentRuntime::startProcess(const QJsonObject &envelope, const QString &program,
                                const QStringList &arguments)
{
    const QString taskId = envelope.value("taskId").toString();
    const QJsonObject payload = envelope.value("payload").toObject();
    const QString workingDirectory = payload.value("workingDirectory").toString().trimmed();
    const int timeoutMs = payload.value("timeoutMs").toInt(60000);
    const int maxOutputBytes = payload.value("maxOutputBytes").toInt(1024 * 1024);
    auto *task = new ProcessTask;
    task->process = new TaskProcess(!envelope.value("capability").toString().startsWith("app."), this);
    task->timeoutTimer = new QTimer(this);
    task->timeoutTimer->setSingleShot(true);
    task->idempotencyKey = envelope.value("idempotencyKey").toString();
    task->capability = envelope.value("capability").toString();
    task->payload = payload;
    task->streamOutput = !task->capability.startsWith("git.") && task->capability != "process.probe";
    task->program = program;
    task->arguments = arguments;
    task->workingDirectory = workingDirectory;
    task->maxOutputBytes = maxOutputBytes;
    task->startedAt = QDateTime::currentMSecsSinceEpoch();
    task->process->setProcessChannelMode(QProcess::SeparateChannels);
    if (!workingDirectory.isEmpty()) task->process->setWorkingDirectory(workingDirectory);
    if (payload.value("environment").isObject()) {
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        const QJsonObject values = payload.value("environment").toObject();
        for (auto it = values.begin(); it != values.end(); ++it) {
            if (it.value().isString()) environment.insert(it.key(), it.value().toString());
        }
        task->process->setProcessEnvironment(environment);
    }
    m_processes.insert(taskId, task);
    emit tasksChanged();

    connect(task->process, &QProcess::started, this, [this, taskId, timeoutMs] {
        ProcessTask *running = m_processes.value(taskId, nullptr);
        if (!running) return;
        const bool applicationTask = running->capability.startsWith("app.");
        running->pid = running->process->processId();
        if (!running->process->containmentError().isEmpty()) {
            running->failedToStart = true; running->startError = running->process->containmentError(); return;
        }
        running->timeoutTimer->start(timeoutMs);
        emitEvent(taskId, "RUNNING", "RUNNING",
                  QJsonObject{{"pid", static_cast<double>(running->pid)},
                              {"program", running->program},
                              {"workingDirectory", running->workingDirectory}, {"processContainment", running->process->containmentKind()}},
                  QString(), applicationTask ? tr("系统应用操作已启动") : tr("终端命令已启动"));
    });
    connect(task->process, &QProcess::readyReadStandardOutput, this,
            [this, taskId] { readProcessOutput(taskId, false); });
    connect(task->process, &QProcess::readyReadStandardError, this,
            [this, taskId] { readProcessOutput(taskId, true); });
    connect(task->process, &QProcess::errorOccurred, this, [this, taskId](QProcess::ProcessError error) {
        ProcessTask *running = m_processes.value(taskId, nullptr);
        if (!running || error != QProcess::FailedToStart) return;
        running->failedToStart = true;
        running->startError = running->process->errorString();
        completeProcess(taskId, -1, static_cast<int>(QProcess::CrashExit));
    });
    connect(task->process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, taskId](int exitCode, QProcess::ExitStatus exitStatus) {
                completeProcess(taskId, exitCode, static_cast<int>(exitStatus));
            });
    connect(task->timeoutTimer, &QTimer::timeout, this, [this, taskId] {
        ProcessTask *running = m_processes.value(taskId, nullptr);
        if (!running) return;
        if (running->capability.startsWith("app.")) {
            emitEvent(taskId, "PROGRESS", "RUNNING",
                      QJsonObject{{"phase", "INSTALLER_STILL_RUNNING"},
                                  {"operation", running->payload.value("operation")},
                                  {"pid", static_cast<double>(running->pid)}},
                      "INSTALLER_WAIT_EXCEEDED",
                      tr("系统安装器仍在运行；为避免破坏安装事务，MyFolder 不会强制终止它"));
            return;
        }
        running->timedOut = true;
        running->process->terminateTree();
        QTimer::singleShot(1500, this, [this, taskId] {
            if (ProcessTask *current = m_processes.value(taskId, nullptr)) {
                current->process->killTree();
            }
        });
    });
    task->process->start(program, arguments, QIODevice::ReadOnly);
}

void AgentRuntime::readProcessOutput(const QString &taskId, bool standardError)
{
    ProcessTask *task = m_processes.value(taskId, nullptr);
    if (!task) return;
    QByteArray bytes = standardError ? task->process->readAllStandardError()
                                     : task->process->readAllStandardOutput();
    if (bytes.isEmpty()) return;
    QByteArray &target = standardError ? task->standardError : task->standardOutput;
    const int captured = task->standardOutput.size() + task->standardError.size();
    const int remaining = std::max(0, task->maxOutputBytes - captured);
    const QByteArray accepted = bytes.left(remaining);
    target.append(accepted);
    task->combinedOutput.append(accepted);
    if (accepted.size() < bytes.size()) task->truncated = true;
    if (accepted.isEmpty() || task->cancelled || task->timedOut || !task->streamOutput) return;
#ifdef Q_OS_WIN
    const QString chunk = QString::fromLocal8Bit(accepted);
#else
    const QString chunk = QString::fromUtf8(accepted);
#endif
    emitEvent(taskId, "PROGRESS", "RUNNING",
              QJsonObject{{"stream", standardError ? "stderr" : "stdout"},
                          {"chunk", chunk},
                          {"capturedBytes", task->standardOutput.size() + task->standardError.size()},
                          {"truncated", task->truncated}});
}

void AgentRuntime::completeProcess(const QString &taskId, int exitCode, int exitStatus)
{
    ProcessTask *task = m_processes.value(taskId, nullptr);
    if (!task) return;
    readProcessOutput(taskId, false);
    readProcessOutput(taskId, true);
    m_processes.remove(taskId);
    task->process->releaseTree();
    task->timeoutTimer->stop();
    const qint64 durationMs = std::max<qint64>(0, QDateTime::currentMSecsSinceEpoch() - task->startedAt);
    const bool gitTask = task->capability.startsWith("git.");
    const bool buildTask = task->capability == "build.execute";
    const bool applicationTask = task->capability.startsWith("app.");
#ifdef Q_OS_WIN
    const QString standardOutput = gitTask ? QString::fromUtf8(task->standardOutput)
                                           : QString::fromLocal8Bit(task->standardOutput);
    const QString standardError = gitTask ? QString::fromUtf8(task->standardError)
                                          : QString::fromLocal8Bit(task->standardError);
    const QString combinedOutput = gitTask ? QString::fromUtf8(task->combinedOutput)
                                           : QString::fromLocal8Bit(task->combinedOutput);
#else
    const QString standardOutput = QString::fromUtf8(task->standardOutput);
    const QString standardError = QString::fromUtf8(task->standardError);
    const QString combinedOutput = QString::fromUtf8(task->combinedOutput);
#endif
    QJsonObject result{{"pid", static_cast<double>(task->pid)},
                       {"program", task->program},
                       {"arguments", QJsonArray::fromStringList(task->arguments)},
                       {"workingDirectory", task->workingDirectory},
                       {"exitCode", exitCode}, {"exitStatus", exitStatus},
                       {"durationMs", static_cast<double>(durationMs)},
                       {"output", combinedOutput},
                       {"stdout", standardOutput}, {"stderr", standardError},
                       {"stdoutBytes", task->standardOutput.size()},
                       {"stderrBytes", task->standardError.size()},
                       {"truncated", task->truncated}};
    if (buildTask) {
        result.insert("buildSystem", task->payload.value("buildSystem"));
        result.insert("resolvedProgram", task->payload.value("resolvedProgram"));
    }
    if (applicationTask) {
        result.insert("operation", task->payload.value("operation"));
        if (task->payload.contains("packageId"))
            result.insert("packageId", task->payload.value("packageId"));
        if (task->payload.contains("resolvedPackagePath"))
            result.insert("packagePath", task->payload.value("resolvedPackagePath"));
        if (task->payload.contains("packageSha256"))
            result.insert("packageSha256", task->payload.value("packageSha256"));
        if (task->payload.contains("signature"))
            result.insert("signature", task->payload.value("signature"));
#ifdef Q_OS_WIN
        result.insert("rebootRequired", exitCode == 3010);
#else
        result.insert("rebootRequired", false);
#endif
    }
    if (gitTask) {
        result.insert("repository", task->payload.value("repository"));
        if (task->capability == "git.status") {
            result.remove("output");
            result.remove("stdout");
            const QJsonObject status = parseGitStatusResult(
                    task->standardOutput, task->payload.value("maxEntries").toInt(500));
            for (auto it = status.begin(); it != status.end(); ++it) result.insert(it.key(), it.value());
            if (task->truncated) result.insert("truncated", true);
        } else if (task->capability == "git.diff") {
            result.insert("diff", standardOutput);
            result.insert("staged", task->payload.value("staged").toBool(false));
            result.insert("paths", task->payload.value("paths").toArray());
        } else if (task->capability == "git.log") {
            result.remove("output");
            result.remove("stdout");
            const QJsonObject log = parseGitLogResult(task->standardOutput);
            for (auto it = log.begin(); it != log.end(); ++it) result.insert(it.key(), it.value());
            result.insert("ref", task->payload.value("ref").toString());
        } else if (task->capability == "git.branch.create") {
            result.insert("branch", task->payload.value("branch"));
            result.insert("startPoint", task->payload.value("expectedHead"));
        } else if (task->capability == "git.commit") {
            result.insert("message", task->payload.value("message"));
            result.insert("paths", task->payload.value("paths"));
            result.insert("headBefore", task->payload.value("headBefore"));
            if (exitStatus == static_cast<int>(QProcess::NormalExit) && exitCode == 0) {
                QString headAfter;
                QString headError;
                if (readGitHead(task->payload.value("repository").toString(),
                                &headAfter, &headError)) result.insert("headAfter", headAfter);
            }
        }
    }
    if (task->cancelled) {
        emitEvent(taskId, "CANCELLED", "CANCELLED", result,
                  "CANCELLED_BY_CONTROLLER", buildTask ? tr("构建任务已取消") : tr("终端命令已取消"));
    } else if (task->timedOut) {
        emitEvent(taskId, "TIMED_OUT", "TIMED_OUT", result,
                  buildTask ? "BUILD_TIMEOUT" : "PROCESS_TIMEOUT",
                  buildTask ? tr("构建任务执行超时") : tr("终端命令执行超时"));
    } else if (task->failedToStart) {
        emitEvent(taskId, "FAILED", "FAILED", result,
                  applicationTask ? "INSTALLER_START_FAILED"
                                  : buildTask ? "BUILD_START_FAILED" : "PROCESS_START_FAILED",
                  applicationTask ? tr("无法启动系统安装器：%1").arg(task->startError)
                  : buildTask ? tr("无法启动构建工具：%1").arg(task->startError)
                            : tr("无法启动命令：%1").arg(task->startError));
    } else if (exitStatus != static_cast<int>(QProcess::NormalExit)) {
        emitEvent(taskId, "FAILED", "FAILED", result,
                  "PROCESS_CRASHED", tr("终端进程异常退出"));
    } else if (exitCode != 0
#ifdef Q_OS_WIN
               && !(applicationTask && exitCode == 3010)
#endif
               ) {
        if (gitTask) {
            const QString lowerError = standardError.toLower();
            const QString code = lowerError.contains("not a git repository")
                    ? "GIT_NOT_REPOSITORY"
                    : (lowerError.contains("unknown revision")
                       || lowerError.contains("bad revision")
                       || lowerError.contains("ambiguous argument"))
                      ? "GIT_REF_NOT_FOUND" : "GIT_COMMAND_FAILED";
            emitEvent(taskId, "FAILED", "FAILED", result, code,
                      tr("Git 命令执行失败（退出码 %1）：%2")
                      .arg(exitCode).arg(standardError.trimmed().left(1000)));
        } else if (applicationTask) {
            QString code = QStringLiteral("APPLICATION_OPERATION_FAILED");
            QString message = tr("系统应用操作失败（安装器退出码 %1）").arg(exitCode);
#ifdef Q_OS_WIN
            if (exitCode == 1603) {
                code = QStringLiteral("APPLICATION_INSTALL_FAILED");
                message = tr("Windows Installer 报告致命安装错误（1603）");
            } else if (exitCode == 1605) {
                code = QStringLiteral("APPLICATION_NOT_INSTALLED");
                message = tr("目标应用尚未安装（1605）");
            } else if (exitCode == 1618) {
                code = QStringLiteral("INSTALLER_BUSY");
                message = tr("另一项 Windows Installer 操作正在进行（1618）");
            } else if (exitCode == 1620) {
                code = QStringLiteral("PACKAGE_INVALID");
                message = tr("Windows Installer 无法打开此安装包（1620）");
            } else if (exitCode == 1638) {
                code = QStringLiteral("APPLICATION_VERSION_CONFLICT");
                message = tr("已安装另一版本的应用（1638）");
            }
#endif
            emitEvent(taskId, "FAILED", "FAILED", result, code, message);
        } else {
            emitEvent(taskId, "FAILED", "FAILED", result,
                      buildTask ? "BUILD_EXIT_NONZERO" : "PROCESS_EXIT_NONZERO",
                      buildTask ? tr("构建工具返回非零退出码 %1").arg(exitCode)
                                : tr("终端命令返回非零退出码 %1").arg(exitCode));
        }
    } else if (gitTask && task->truncated && task->capability != "git.diff") {
        emitEvent(taskId, "FAILED", "FAILED", result,
                  "GIT_OUTPUT_TRUNCATED", tr("Git 结构化输出超过上限，无法保证结果完整"));
    } else {
        emitEvent(taskId, "SUCCEEDED", "SUCCEEDED", result,
                  "OK", applicationTask
                        ? (result.value("rebootRequired").toBool()
                           ? tr("系统应用操作完成，需要重启设备")
                           : tr("系统应用操作完成"))
                        : gitTask ? tr("Git 操作完成")
                                 : buildTask ? tr("构建任务执行完成")
                                             : tr("终端命令执行完成"));
    }
    task->process->deleteLater();
    task->timeoutTimer->deleteLater();
    delete task;
    emit tasksChanged();
}

void AgentRuntime::stopProcesses(bool reportCancellation)
{
    const QStringList taskIds = m_processes.keys();
    for (const QString &taskId : taskIds) {
        ProcessTask *task = m_processes.take(taskId);
        task->timeoutTimer->stop();
        if (task->capability.startsWith("app.")
                && task->process->state() != QProcess::NotRunning) {
            // Destroying a running QProcess terminates its child. An OS installer transaction must
            // outlive a runtime reconfiguration or UI shutdown rather than being torn in half.
            task->process->disconnect(this);
            task->process->setParent(nullptr);
            connect(task->process,
                    qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                    task->process, [process = task->process] { process->deleteLater(); });
            delete task->timeoutTimer;
            delete task;
            continue;
        }
        task->process->disconnect(this);
        if (task->process->state() != QProcess::NotRunning) {
            task->process->killTree();
            task->process->waitForFinished(1000);
        }
        if (reportCancellation) {
            emitEvent(taskId, "CANCELLED", "CANCELLED", QJsonObject(),
                      "RUNTIME_STOPPED", tr("Agent Runtime 已停止"));
        }
        delete task->process;
        delete task->timeoutTimer;
        delete task;
    }
    updateLeaseTimer();
}

void AgentRuntime::reportPresence()
{
    if (!configured()) return;
    QJsonObject profile;
    profile.insert("hostName", QHostInfo::localHostName());
    profile.insert("osName", QSysInfo::prettyProductName());
    profile.insert("kernelType", QSysInfo::kernelType());
    profile.insert("kernelVersion", QSysInfo::kernelVersion());
    profile.insert("cpuArchitecture", QSysInfo::currentCpuArchitecture());
    profile.insert("buildAbi", QSysInfo::buildAbi());
    profile.insert("locale", QLocale::system().name());
    profile.insert("authorityPreset", m_authorityPreset);
    profile.insert("authorityHarnessPolicy", m_authorityHarnessPolicy);
    profile.insert("authorityOsExecutor", m_authorityOsExecutor);
    profile.insert("authorityActivationState", m_authorityActivationState);
    profile.insert("desktopAgent", m_desktopSessionStatus);
    QJsonObject report;
    report.insert("agentVersion", QCoreApplication::applicationVersion());
    report.insert("desktopSessionState",
                  m_desktopSessionStatus.value("state").toString("UNKNOWN"));
    report.insert("profile", profile);
    emit sendAgentMessage("agent.profile.report", report);

    QJsonArray capabilities;
    for (const QString &name : {QStringLiteral("task.echo"), QStringLiteral("device.get_profile"),
                                QStringLiteral("terminal.execute"), QStringLiteral("process.list"),
                                QStringLiteral("process.start"), QStringLiteral("process.terminate"),
                                QStringLiteral("service.list"), QStringLiteral("service.control"),
                                QStringLiteral("desktop.open"),
                                QStringLiteral("desktop.list_displays"),
                                QStringLiteral("desktop.capture_display"),
                                QStringLiteral("desktop.list_windows"),
                                QStringLiteral("desktop.activate_window"),
                                QStringLiteral("desktop.set_window_state"),
                                QStringLiteral("desktop.click_window"),
                                QStringLiteral("desktop.mouse_action"),
                                QStringLiteral("desktop.type_text"),
                                QStringLiteral("desktop.press_key"),
                                QStringLiteral("ui.snapshot_tree"),
                                QStringLiteral("ui.find_controls"),
                                QStringLiteral("build.environment.snapshot"),
                                QStringLiteral("build.execute"),
                                QStringLiteral("artifact.manifest"),
                                QStringLiteral("artifact.send"),
                                QStringLiteral("app.install"),
                                QStringLiteral("app.uninstall"),
                                QStringLiteral("app.repair"),
                                QStringLiteral("workspace.authorize"), QStringLiteral("workspace.revoke"),
                                QStringLiteral("workspace.list"),
                                QStringLiteral("workspace.lock.acquire"),
                                QStringLiteral("workspace.lock.release"),
                                QStringLiteral("workspace.lock.list"),
                                QStringLiteral("file.list"), QStringLiteral("file.read"),
                                QStringLiteral("file.hash"), QStringLiteral("file.search"),
                                QStringLiteral("file.write"), QStringLiteral("file.apply_patch"),
                                QStringLiteral("file.mkdir"),
                                QStringLiteral("file.copy"), QStringLiteral("file.move"),
                                QStringLiteral("file.delete"),
                                QStringLiteral("git.status"), QStringLiteral("git.diff"),
                                QStringLiteral("git.log"), QStringLiteral("git.branch.create"),
                                QStringLiteral("git.commit")}) {
        QJsonObject capability;
        capability.insert("capability", name);
        capability.insert("capabilityVersion", "1.0");
        capability.insert("available", true);
        QJsonObject metadata{{"runtime", "agent-core-v2"}};
        if (name == "terminal.execute") {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("requiresHarnessPolicy", "FULL_ACCESS");
            metadata.insert("osExecutor", "CURRENT_IDENTITY");
            metadata.insert("workspaceBoundary", "OS_ACL");
            metadata.insert("supportsStreaming", true);
            metadata.insert("supportsCancellation", true);
            metadata.insert("maximumTimeoutMs", 600000);
        } else if (name == "process.list") {
            metadata.insert("approvalPolicy", "AUTO");
            metadata.insert("maximumResults", 1024);
        } else if (name == "process.start") {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("requiresHarnessPolicy", "FULL_ACCESS");
            metadata.insert("osExecutor", "CURRENT_IDENTITY");
            metadata.insert("workspaceBoundary", "OS_ACL");
            metadata.insert("structuredArguments", true);
            metadata.insert("supportsDetached", true);
        } else if (name == "process.terminate") {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("supportsForce", true);
        } else if (name == "service.list") {
            metadata.insert("approvalPolicy", "AUTO");
            metadata.insert("readOnly", true);
            metadata.insert("maximumResults", 1024);
#ifdef Q_OS_WIN
            metadata.insert("platformBackend", "WINDOWS_SCM");
#else
            metadata.insert("platformBackend", "SYSTEMD");
#endif
        } else if (name == "service.control") {
            metadata.insert("approvalPolicy", "ASK_EVERY_TIME");
            metadata.insert("readOnly", false);
            metadata.insert("actions", QJsonArray{"START", "STOP", "RESTART"});
            metadata.insert("selfServiceProtected", true);
        } else if (name == "desktop.list_displays" || name == "desktop.capture_display"
                   || name == "desktop.list_windows"
                   || name == "desktop.activate_window" || name == "desktop.set_window_state"
                   || name == "desktop.click_window" || name == "desktop.type_text"
                   || name == "desktop.press_key" || name == "desktop.mouse_action"
                   || name == "ui.snapshot_tree" || name == "ui.find_controls") {
            capability.insert("available", DesktopWindowAdapter::capabilities().contains(name)
                    && m_desktopSessionStatus.value("state").toString() == "ONLINE"
                    && m_desktopSessionStatus.value("capabilities").toArray().contains(name));
            metadata.insert("approvalPolicy", (name == "desktop.activate_window"
                                               || name == "desktop.set_window_state"
                                               || name == "desktop.click_window"
                                               || name == "desktop.type_text"
                                               || name == "desktop.press_key"
                                               || name == "desktop.mouse_action"
                                               || name == "ui.snapshot_tree" || name == "ui.find_controls"
                                               || name == "desktop.capture_display") ? "ASK_ONCE" : "AUTO");
            metadata.insert("requiresInteractiveDesktop", true);
            metadata.insert("platformBackend", "WINDOWS_USER32");
            metadata.insert("readOnly", name != "desktop.activate_window" && name != "desktop.set_window_state"
                                           && name != "desktop.click_window" && name != "desktop.type_text"
                                           && name != "desktop.press_key" && name != "desktop.mouse_action");
            metadata.insert("coordinateSpace", "PHYSICAL_PIXELS");
            metadata.insert("windowIdTtlMs", 60000);
            if (name == "desktop.click_window") metadata.insert("coordinateOrigin", "WINDOW_CLIENT");
            if (name == "desktop.mouse_action") metadata.insert("coordinateOrigin", "WINDOW_CLIENT");
            if (name == "desktop.type_text") metadata.insert("maximumUtf16Units", 256);
            if (name == "desktop.press_key") metadata.insert("modifierChordsSupported", false);
            if (name == "ui.snapshot_tree") {
                metadata.insert("platformBackend", "WINDOWS_UI_AUTOMATION");
                metadata.insert("maximumDepth", 3);
                metadata.insert("maximumNodes", 64);
                metadata.insert("helperTimeoutMs", 5000);
            }
            if (name == "ui.find_controls") {
                metadata.insert("platformBackend", "WINDOWS_UI_AUTOMATION");
                metadata.insert("maximumDepth", 8);
                metadata.insert("maximumVisitedNodes", 256);
                metadata.insert("maximumMatches", 8);
                metadata.insert("helperTimeoutMs", 5000);
            }
            if (name == "desktop.capture_display") {
                metadata.insert("mimeType", "image/jpeg");
                metadata.insert("maximumFrameBytes", 128 * 1024);
            }
        } else if (name == "desktop.open") {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("requiresInteractiveDesktop", true);
            metadata.insert("standardUrlSchemes", QJsonArray{"http", "https"});
            metadata.insert("standardUsesDefaultApplication", true);
            metadata.insert("fullAccessAllowsCustomApplication", true);
            metadata.insert("shell", false);
        } else if (name == "build.environment.snapshot") {
            metadata.insert("approvalPolicy", "AUTO");
            metadata.insert("readOnly", true);
            metadata.insert("redactsSecretEnvironment", true);
            metadata.insert("supportedTools", QJsonArray::fromStringList(supportedEnvironmentTools()));
        } else if (name == "build.execute") {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("requiresAuthorizedWorkspace", true);
            metadata.insert("structuredArguments", true);
            metadata.insert("supportsStreaming", true);
            metadata.insert("supportsCancellation", true);
            metadata.insert("maximumTimeoutMs", 3600000);
            metadata.insert("standardBuildSystems", QJsonArray{
                "CMAKE", "NINJA", "MAKE", "MSBUILD", "DOTNET", "MAVEN", "GRADLE",
                "NPM", "CARGO", "GO", "QMAKE"
            });
            metadata.insert("customProgramRequiresFullAccess", true);
        } else if (name == "artifact.manifest") {
            metadata.insert("approvalPolicy", "AUTO");
            metadata.insert("readOnly", true);
            metadata.insert("requiresAuthorizedWorkspace", true);
            metadata.insert("maximumArtifacts", 256);
            metadata.insert("maximumTotalBytes", static_cast<double>(1024LL * 1024 * 1024 * 1024));
            metadata.insert("hashAlgorithm", "SHA-256");
            metadata.insert("supportsCancellation", true);
#ifdef Q_OS_WIN
            metadata.insert("signatureVerifier", "WINDOWS_WINTRUST_OFFLINE");
#else
            metadata.insert("signatureVerifier", "UNAVAILABLE");
#endif
        } else if (name == "artifact.send") {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("requiresAuthorizedWorkspace", true);
            metadata.insert("requiresInteractiveTransferEngine", true);
            metadata.insert("supportsCancellation", true);
            metadata.insert("maximumArtifacts", 64);
            metadata.insert("maximumTotalBytes", static_cast<double>(1024LL * 1024 * 1024 * 1024));
            metadata.insert("channels", QJsonArray{"LAN", "P2P", "RELAY"});
            metadata.insert("receiverSha256Verification", true);
        } else if (name.startsWith("app.")) {
            metadata.insert("approvalPolicy", "ASK_EVERY_TIME");
            metadata.insert("risk", "CRITICAL");
            metadata.insert("structuredOperation", true);
            metadata.insert("supportsCancellation", false);
            metadata.insert("requiresAdministrator", true);
            metadata.insert("maximumWaitWarningMs", 3600000);
            if (name == "app.install" || name == "app.repair") {
                metadata.insert("requiresAuthorizedWorkspace", true);
                metadata.insert("requiresSha256", true);
                metadata.insert("supportsSignatureVerification", true);
#ifdef Q_OS_WIN
                metadata.insert("packageFormats", QJsonArray{"MSI"});
#else
                metadata.insert("packageFormats", QJsonArray{"DEB"});
#endif
            } else {
                metadata.insert("requiresStructuredPackageId", true);
            }
        } else if (name == "workspace.authorize" || name == "workspace.revoke") {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("persistent", true);
        } else if (name == "workspace.list") {
            metadata.insert("approvalPolicy", "AUTO");
        } else if (name == "workspace.lock.acquire") {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("ephemeral", true);
            metadata.insert("maximumTtlSeconds", 3600);
            metadata.insert("maximumWorkspaces", 16);
        } else if (name == "workspace.lock.release" || name == "workspace.lock.list") {
            metadata.insert("approvalPolicy", "AUTO");
            metadata.insert("ephemeral", true);
        } else if (name == "file.list" || name == "file.read"
                   || name == "file.hash" || name == "file.search") {
            metadata.insert("approvalPolicy", "AUTO");
            metadata.insert("requiresAuthorizedWorkspace", true);
            metadata.insert("standardBoundary", "AUTHORIZED_WORKSPACES");
            metadata.insert("fullAccessBoundary", "CURRENT_USER_OS_ACL");
        } else if (name == "file.delete") {
            metadata.insert("approvalPolicy", "ASK_EVERY_TIME");
            metadata.insert("requiresAuthorizedWorkspace", true);
            metadata.insert("standardBoundary", "AUTHORIZED_WORKSPACES");
            metadata.insert("fullAccessBoundary", "CURRENT_USER_OS_ACL");
        } else if (name.startsWith("file.")) {
            metadata.insert("approvalPolicy", "ASK_ONCE");
            metadata.insert("requiresAuthorizedWorkspace", true);
            metadata.insert("standardBoundary", "AUTHORIZED_WORKSPACES");
            metadata.insert("fullAccessBoundary", "CURRENT_USER_OS_ACL");
            metadata.insert("atomicDestinationWrite", name == "file.write"
                            || name == "file.apply_patch" || name == "file.copy");
            if (name == "file.apply_patch") metadata.insert("format", "UNIFIED_DIFF");
        } else if (name.startsWith("git.")) {
            const bool readOnly = name == "git.status" || name == "git.diff" || name == "git.log";
            metadata.insert("approvalPolicy", readOnly ? "AUTO" : "ASK_ONCE");
            metadata.insert("requiresAuthorizedWorkspace", true);
            metadata.insert("structuredArguments", true);
            metadata.insert("readOnly", readOnly);
            if (!readOnly) metadata.insert("requiresWorkspaceLock", true);
            if (name == "git.commit") {
                metadata.insert("explicitPathsOnly", true);
                metadata.insert("hooksDisabled", true);
            }
        }
        capability.insert("metadata", metadata);
        capabilities.append(capability);
    }
    emit sendAgentMessage("agent.capabilities.report", capabilities);
}

void AgentRuntime::emitEvent(const QString &taskId, const QString &eventType, const QString &state,
                             const QJsonObject &data, const QString &code, const QString &message)
{
    const bool local = m_localTasks.contains(taskId);
    if (state == "RUNNING" && !local) {
        m_leasedTasks.insert(taskId);
        updateLeaseTimer();
    }
    QJsonObject event;
    event.insert("protocolVersion", 2);
    event.insert("taskId", taskId);
    event.insert("eventId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    event.insert("eventType", eventType);
    event.insert("state", state);
    if (m_leasedTasks.contains(taskId)) event.insert("leaseOwner", m_leaseOwner);
    event.insert("occurredAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    event.insert("code", code);
    event.insert("message", message);
    event.insert("data", data);
    event.insert("evidenceRefs", QJsonArray());
    m_lastTaskId = taskId;
    m_lastTaskState = state;
    if (state == "SUCCEEDED" || state == "FAILED" || state == "CANCELLED"
            || state == "TIMED_OUT" || state == "REJECTED") {
        rememberFinal(taskId, event);
        if (local) m_localReadRoots.remove(taskId);
        m_pending.remove(taskId);
        m_leasedTasks.remove(taskId);
        updateLeaseTimer();
    }
    emit tasksChanged();
    if (local) emit localToolEvent(taskId, event);
    else emit sendAgentMessage("agent.task.event", event);
}

void AgentRuntime::renewExecutionLeases()
{
    if (!configured() || m_leasedTasks.isEmpty()) {
        updateLeaseTimer();
        return;
    }
    for (const QString &taskId : m_leasedTasks) {
        emit sendAgentMessage("agent.task.lease.renew", QJsonObject{
            {"protocolVersion", 2}, {"taskId", taskId}, {"leaseOwner", m_leaseOwner}
        });
    }
}

void AgentRuntime::updateLeaseTimer()
{
    if (m_leasedTasks.isEmpty()) m_leaseTimer.stop();
    else if (!m_leaseTimer.isActive()) m_leaseTimer.start();
}

void AgentRuntime::rememberFinal(const QString &taskId, const QJsonObject &event)
{
    m_finalEvents.insert(taskId, event);
    while (m_finalEvents.size() > 512) m_finalEvents.erase(m_finalEvents.begin());
    saveState();
}

bool AgentRuntime::deadlineExpired(const QJsonObject &envelope)
{
    const QString value = envelope.value("deadline").toString();
    const QDateTime precise = QDateTime::fromString(value, Qt::ISODateWithMs);
    const QDateTime fallback = QDateTime::fromString(value, Qt::ISODate);
    const QDateTime deadline = precise.isValid() ? precise : fallback;
    return !deadline.isValid() || deadline.toUTC() <= QDateTime::currentDateTimeUtc();
}

void AgentRuntime::expirePendingTasks()
{
    QStringList expired;
    for (auto it = m_pending.cbegin(); it != m_pending.cend(); ++it) {
        if (deadlineExpired(it.value())) expired.append(it.key());
    }
    for (const QString &taskId : expired) {
        m_pending.remove(taskId);
        emitEvent(taskId, "TIMED_OUT", "TIMED_OUT", QJsonObject(),
                  "DEADLINE_EXPIRED", tr("等待批准的任务已超过截止时间"));
    }
    scheduleDeadlineSweep();
}

void AgentRuntime::scheduleDeadlineSweep()
{
    m_deadlineTimer.stop();
    qint64 nextDelay = -1;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    for (auto it = m_pending.cbegin(); it != m_pending.cend(); ++it) {
        const QString value = it.value().value("deadline").toString();
        const QDateTime precise = QDateTime::fromString(value, Qt::ISODateWithMs);
        const QDateTime fallback = QDateTime::fromString(value, Qt::ISODate);
        const QDateTime deadline = precise.isValid() ? precise : fallback;
        const qint64 delay = deadline.isValid() ? now.msecsTo(deadline.toUTC()) : 0;
        if (nextDelay < 0 || delay < nextDelay) nextDelay = delay;
    }
    if (nextDelay < 0) return;
    m_deadlineTimer.start(static_cast<int>(std::clamp<qint64>(nextDelay, 1, 2147483647)));
}

void AgentRuntime::loadState()
{
    QFile file(statePath());
    if (!file.open(QIODevice::ReadOnly)) return;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    m_stateDeviceId = root.value("deviceId").toString();
    m_stateTrustRealm = root.value("trustRealm").toString();
    for (const QJsonValue &value : root.value("nonces").toArray()) m_nonces.insert(value.toString());
    const QJsonObject finals = root.value("finalEvents").toObject();
    for (auto it = finals.begin(); it != finals.end(); ++it) m_finalEvents.insert(it.key(), it.value().toObject());
    const QJsonObject pending = root.value("pendingTasks").toObject();
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        if (it.value().isObject()) m_pending.insert(it.key(), it.value().toObject());
    }
    const QJsonObject workspaces = root.value("authorizedWorkspaces").toObject();
    for (auto it = workspaces.begin(); it != workspaces.end(); ++it) {
        if (it.value().isObject()) m_workspaces.insert(it.key(), it.value().toObject());
    }
}

void AgentRuntime::saveState() const
{
    QJsonArray nonces;
    for (const QString &nonce : m_nonces) nonces.append(nonce);
    QJsonObject finals;
    for (auto it = m_finalEvents.cbegin(); it != m_finalEvents.cend(); ++it) if (!m_localTasks.contains(it.key())) finals.insert(it.key(), it.value());
    QJsonObject pending;
    for (auto it = m_pending.cbegin(); it != m_pending.cend(); ++it) if (!m_localTasks.contains(it.key())) pending.insert(it.key(), it.value());
    QJsonObject workspaces;
    for (auto it = m_workspaces.cbegin(); it != m_workspaces.cend(); ++it) workspaces.insert(it.key(), it.value());
    QJsonObject root{{"protocolVersion", 2}, {"deviceId", m_stateDeviceId}, {"trustRealm", m_stateTrustRealm},
                     {"nonces", nonces}, {"finalEvents", finals}, {"pendingTasks", pending},
                     {"authorizedWorkspaces", workspaces}};
    QSaveFile file(statePath());
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    file.commit();
}

QByteArray AgentRuntime::canonicalJson(const QJsonValue &value)
{
    if (value.isNull() || value.isUndefined()) return "null";
    if (value.isBool()) return value.toBool() ? "true" : "false";
    if (value.isString()) return quoted(value.toString());
    if (value.isDouble()) return QByteArray::number(value.toDouble(), 'g', 17);
    if (value.isArray()) {
        QByteArray result("[");
        const QJsonArray array = value.toArray();
        for (qsizetype index = 0; index < array.size(); ++index) {
            if (index) result.append(',');
            result.append(canonicalJson(array.at(index)));
        }
        return result.append(']');
    }
    const QJsonObject object = value.toObject();
    QStringList keys = object.keys();
    std::sort(keys.begin(), keys.end());
    QByteArray result("{");
    for (qsizetype index = 0; index < keys.size(); ++index) {
        if (index) result.append(',');
        result.append(quoted(keys.at(index))).append(':').append(canonicalJson(object.value(keys.at(index))));
    }
    return result.append('}');
}

QByteArray AgentRuntime::hmacSha256(const QByteArray &key, const QByteArray &message)
{
    constexpr int blockSize = 64;
    QByteArray normalized = key;
    if (normalized.size() > blockSize)
        normalized = QCryptographicHash::hash(normalized, QCryptographicHash::Sha256);
    normalized = normalized.leftJustified(blockSize, '\0', true);
    QByteArray outer(blockSize, char(0x5c));
    QByteArray inner(blockSize, char(0x36));
    for (int index = 0; index < blockSize; ++index) {
        outer[index] = outer.at(index) ^ normalized.at(index);
        inner[index] = inner.at(index) ^ normalized.at(index);
    }
    const QByteArray innerHash = QCryptographicHash::hash(inner + message, QCryptographicHash::Sha256);
    return QCryptographicHash::hash(outer + innerHash, QCryptographicHash::Sha256);
}
