#include "aiworkerbridge.h"
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcessEnvironment>
#include <QRegularExpression>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
constexpr qsizetype MaxFrame = 256 * 1024, MaxOutput = 4 * 1024 * 1024;
QJsonValue scrub(const QJsonValue &value, const QString &secret) {
    if (value.isString()) {
        auto text = value.toString();
        if (!secret.isEmpty()) text.replace(secret, "[REDACTED]");
        text.replace(QRegularExpression("Bearer\\s+[A-Za-z0-9_.~+/=-]+", QRegularExpression::CaseInsensitiveOption), "Bearer [REDACTED]");
        text.replace(QRegularExpression("\\bsk-[A-Za-z0-9_-]{16,}\\b"), "[REDACTED]"); return text;
    }
    if (value.isArray()) { QJsonArray result; for (const auto &item : value.toArray()) result.append(scrub(item, secret)); return result; }
    if (value.isObject()) {
        QJsonObject result; const auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            auto name = it.key().toLower(); name.remove('_'); name.remove('-');
            if (QStringList{"apikey", "password", "secret", "authorization", "accesstoken", "refreshtoken"}.contains(name)) result.insert(it.key(), "[REDACTED]");
            else result.insert(it.key(), scrub(it.value(), secret));
        }
        return result;
    }
    return value;
}
bool validTree(const QJsonValue &value, int depth, int &nodes) {
    if (depth > 32 || ++nodes > 20000) return false;
    if (value.isObject()) { const auto object = value.toObject(); for (auto it = object.begin(); it != object.end(); ++it) if (!validTree(it.value(), depth + 1, nodes)) return false; }
    if (value.isArray()) for (const auto &item : value.toArray()) if (!validTree(item, depth + 1, nodes)) return false;
    return true;
}
}
bool AiWorkerBridge::ordinaryProcess() {
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{}; DWORD size = 0;
    const bool ordinary = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) && !elevation.TokenIsElevated;
    CloseHandle(token); return ordinary;
#else
    return geteuid() != 0;
#endif
}
AiWorkerBridge::AiWorkerBridge(QObject *parent) : QObject(parent) {
    m_startDeadline.setSingleShot(true); m_startDeadline.setInterval(15000);
    m_jobDeadline.setSingleShot(true); m_cancelDeadline.setSingleShot(true); m_cancelDeadline.setInterval(2000);
    connect(&m_startDeadline, &QTimer::timeout, this, [this] { fail("WORKER_START_TIMEOUT", tr("AI Worker 未在启动期限内就绪")); });
    connect(&m_jobDeadline, &QTimer::timeout, this, [this] { m_timedOut = true; cancel(); });
    connect(&m_cancelDeadline, &QTimer::timeout, this, [this] {
        if (m_jobId.isEmpty()) return;
        m_process.kill(); m_ready = false;
        finish(false, {}, "JOB_CANCELLED", tr("AI Worker 未及时取消，已终止进程"));
    });
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &AiWorkerBridge::readFrames);
    connect(&m_process, &QProcess::readyReadStandardError, this, [this] {
        m_stderrBytes += m_process.readAllStandardError().size();
        if (m_stderrBytes > 32 * 1024) fail("WORKER_STDERR_LIMIT", tr("AI Worker 诊断输出超过上限"));
    });
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (m_stopping || m_failing) return;
        if (error == QProcess::FailedToStart) fail("WORKER_START_FAILED", tr("AI Worker 无法启动，请检查 Python 运行时及依赖"));
    });
    connect(&m_process, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        m_ready = false; m_startDeadline.stop();
        if (m_stopping) return;
        if (!m_jobId.isEmpty()) fail("WORKER_EXITED", tr("AI Worker 意外退出，本次任务已停止"));
        else { m_state = "STOPPED"; announce(); }
    });
}
AiWorkerBridge::~AiWorkerBridge() { m_stopping = true; m_process.kill(); m_process.waitForFinished(2000); }
void AiWorkerBridge::announce() { emit statusChanged(status()); }
QJsonObject AiWorkerBridge::sanitized(const QJsonObject &value) const { return scrub(value, m_secret).toObject(); }
QJsonObject AiWorkerBridge::redactData(const QJsonObject &value, const QString &secret) { return scrub(value, secret).toObject(); }
QJsonObject AiWorkerBridge::status() const {
    return {{"state", m_state}, {"busy", !m_jobId.isEmpty()}, {"jobId", m_jobId}, {"lastError", m_error},
        {"progress", m_progress}, {"ready", m_ready}, {"ordinaryProcess", ordinaryProcess()}};
}
bool AiWorkerBridge::setRuntime(const QString &python, const QString &script, QString *error) {
    if (!m_jobId.isEmpty()) { if (error) *error = tr("请先停止当前 AI 任务"); return false; }
    const QFileInfo program(python), entry(script);
    if (!program.isAbsolute() || !program.isFile() || !entry.isAbsolute() || !entry.isFile()) {
        if (error) *error = tr("AI Python 和入口脚本必须是已存在的绝对文件路径"); return false;
    }
    if (m_python == program.absoluteFilePath() && m_script == entry.absoluteFilePath()) return true;
    stop(); m_python = program.absoluteFilePath(); m_script = entry.absoluteFilePath(); return true;
}
bool AiWorkerBridge::startJob(const QString &jobId, const QJsonObject &payload, QString *error) {
    auto reject = [&](const QString &message) { if (error) *error = message; return false; };
    if (!m_jobId.isEmpty() || m_process.state() == QProcess::Starting) return reject(tr("已有 AI 任务正在进行"));
    if (!m_ready && m_process.state() != QProcess::NotRunning) return reject(tr("AI Worker 正在停止或切换运行时，请稍后重试"));
    if (!ordinaryProcess()) return reject(tr("AI Worker 必须在普通用户会话运行；管理员/SYSTEM 操作应通过执行层授权"));
    if (jobId.isEmpty() || jobId.size() > 128 || m_python.isEmpty() || m_script.isEmpty()) return reject(tr("AI 运行时或任务标识未配置"));
    if (QJsonDocument(payload).toJson(QJsonDocument::Compact).size() > MaxFrame - 1024) return reject(tr("AI 输入超过帧大小上限"));
    m_jobId = jobId; m_pending = payload; m_secret = payload.value("model").toObject().value("apiKey").toString();
    m_pendingTools.clear(); m_progress = {}; m_error.clear(); m_outputBytes = 0; m_stderrBytes = 0; m_stopping = false;
    m_timedOut = false;
    if (m_ready && m_process.state() == QProcess::Running) {
        m_state = "RUNNING"; if (write("job.start", m_pending)) startConnectionTestDeadline(payload);
        m_pending = {};
    } else { m_state = "STARTING"; launch(); }
    announce(); return true;
}
void AiWorkerBridge::startConnectionTestDeadline(const QJsonObject &payload) {
    m_jobDeadline.stop();
    if (payload.value("kind").toString() != "TEST_MODEL") return;
    const auto duration = payload.value("budget").toObject().value("maxDurationMs").toInt(0);
    if (duration > 0) m_jobDeadline.start(qBound(1000, duration, 300000));
}
void AiWorkerBridge::launch() {
    if (m_process.state() != QProcess::NotRunning) { fail("WORKER_RESTART_PENDING", tr("AI Worker 尚未退出，请稍后重试")); return; }
    m_ready = false; m_buffer.clear();
    QProcessEnvironment environment;
    const auto system = QProcessEnvironment::systemEnvironment();
    for (const auto &name : {"SystemRoot", "WINDIR", "COMSPEC", "PATH", "TEMP", "TMP", "HOME", "USERPROFILE", "LANG", "LC_ALL"})
        if (system.contains(name)) environment.insert(name, system.value(name));
    environment.insert("PYTHONIOENCODING", "utf-8"); environment.insert("PYTHONUTF8", "1"); environment.insert("PYTHONNOUSERSITE", "1");
    environment.insert("LANGSMITH_TRACING", "false"); environment.insert("LANGCHAIN_TRACING_V2", "false");
    m_process.setProcessEnvironment(environment); m_process.setProgram(m_python);
    const bool bundled = QFileInfo(m_python).completeBaseName() == "MyFolderAiWorker";
    m_process.setArguments(bundled ? QStringList() : QStringList{"-s", "-u", m_script});
    m_process.setWorkingDirectory(QFileInfo(m_script).absolutePath()); m_process.setProcessChannelMode(QProcess::SeparateChannels);
#ifdef Q_OS_WIN
    m_process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) { args->flags |= CREATE_NO_WINDOW; });
#endif
    m_startDeadline.start(); m_process.start();
}
bool AiWorkerBridge::write(const QString &type, const QJsonObject &payload, const QString &correlation) {
    QJsonObject frame{{"protocolVersion", 1}, {"type", type}, {"jobId", m_jobId}, {"payload", payload}};
    if (!correlation.isEmpty()) frame.insert("correlationId", correlation);
    const auto bytes = QJsonDocument(frame).toJson(QJsonDocument::Compact);
    if (bytes.size() > MaxFrame || m_process.state() != QProcess::Running) { fail("WORKER_WRITE_FAILED", tr("AI 消息超限或 Worker 已退出")); return false; }
    if (m_process.bytesToWrite() + bytes.size() > MaxFrame * 2 || m_process.write(bytes + '\n') < 0) {
        fail("WORKER_WRITE_FAILED", tr("无法向 AI Worker 发送消息")); return false;
    }
    return true;
}
void AiWorkerBridge::readFrames() {
    const auto bytes = m_process.readAllStandardOutput(); m_outputBytes += bytes.size();
    if (m_stopping) return;
    if (m_outputBytes > MaxOutput) { fail("WORKER_OUTPUT_LIMIT", tr("AI Worker 总输出超过上限")); return; }
    m_buffer.append(bytes);
    int newline = -1;
    while ((newline = m_buffer.indexOf('\n')) >= 0) {
        if (newline > MaxFrame) { fail("WORKER_FRAME_TOO_LARGE", tr("AI Worker 单帧超限")); return; }
        const auto line = m_buffer.left(newline); m_buffer.remove(0, newline + 1);
        QJsonParseError error; const auto doc = QJsonDocument::fromJson(line, &error); int nodes = 0;
        if (error.error != QJsonParseError::NoError || !doc.isObject() || !validTree(doc.object(), 0, nodes)) {
            fail("WORKER_INVALID_OUTPUT", tr("AI Worker 输出了无效或污染的协议内容")); return;
        }
        handleFrame(doc.object());
        if (m_failing || m_process.state() == QProcess::NotRunning) return;
    }
    if (m_buffer.size() > MaxFrame) fail("WORKER_FRAME_TOO_LARGE", tr("AI Worker 半帧超过上限"));
}
void AiWorkerBridge::handleFrame(const QJsonObject &frame) {
    if (!frame.value("protocolVersion").isDouble() || frame.value("protocolVersion").toDouble() != 1 || !frame.value("type").isString()
            || !frame.value("jobId").isString() || !frame.value("payload").isObject()) {
        fail("WORKER_PROTOCOL_MISMATCH", tr("AI Worker 协议字段或版本无效")); return;
    }
    const auto type = frame.value("type").toString();
    if (type == "worker.ready") {
        if (m_ready || m_state != "STARTING") { fail("WORKER_INVALID_STATE", tr("AI Worker 重复或意外就绪")); return; }
        m_ready = true; m_startDeadline.stop(); m_state = "RUNNING";
        const auto payload = m_pending; m_pending = {};
        if (write("job.start", payload)) startConnectionTestDeadline(payload);
        announce(); return;
    }
    if (type == "protocol.error") { fail("WORKER_PROTOCOL_ERROR", tr("AI Worker 拒绝了本次协议会话")); return; }
    if (frame.value("jobId").toString() != m_jobId || m_jobId.isEmpty()) return;
    const auto payload = sanitized(frame.value("payload").toObject());
    if (type == "job.progress") { m_progress = payload; emit progress(m_jobId, payload); announce(); }
    else if (type == "tool.request") {
        const auto correlation = frame.value("correlationId").toString();
        if (m_state == "CANCELLING") return;
        if (correlation.isEmpty() || correlation.size() > 128 || m_pendingTools.size() >= 1 || m_pendingTools.contains(correlation)) {
            fail("WORKER_TOOL_PROTOCOL_INVALID", tr("AI 工具关联标识无效或并发请求超限")); return;
        }
        m_pendingTools.insert(correlation); emit toolRequested(m_jobId, correlation, payload);
    } else if (type == "job.result") {
        if (!m_pendingTools.isEmpty()) { fail("WORKER_TOOL_PENDING", tr("工具尚未返回，AI Worker 不得提前完成任务")); return; }
        if (m_state == "CANCELLING") finish(false, {}, "JOB_CANCELLED", tr("AI 任务已取消，迟到结果已丢弃"));
        else finish(true, payload, "OK", tr("AI 分析已返回，等待本地校验"));
    } else if (type == "job.cancelled") finish(false, {}, "JOB_CANCELLED", tr("AI 任务已取消"));
    else if (type == "job.error") finish(false, {}, payload.value("code").toString("WORKER_JOB_FAILED").left(128), payload.value("message").toString(tr("AI 任务失败")).left(512));
    else fail("WORKER_UNKNOWN_MESSAGE", tr("AI Worker 返回了未知消息类型"));
}
void AiWorkerBridge::sendToolResult(const QString &correlationId, const QJsonObject &result) {
    if (m_jobId.isEmpty() || m_state == "CANCELLING" || !m_pendingTools.remove(correlationId)) return;
    write("tool.result", sanitized(result), correlationId);
}
void AiWorkerBridge::cancel() {
    if (m_jobId.isEmpty() || m_state == "CANCELLING") return;
    const auto id = m_jobId; m_state = "CANCELLING"; m_jobDeadline.stop(); emit cancellationRequested(id);
    if (!m_ready) {
        m_stopping = true; m_process.kill(); m_startDeadline.stop(); finish(false, {}, "JOB_CANCELLED", tr("AI 启动任务已取消")); return;
    }
    write("job.cancel");
    m_cancelDeadline.start(); announce();
}
void AiWorkerBridge::stop() {
    m_stopping = true;
    if (!m_jobId.isEmpty()) { emit cancellationRequested(m_jobId); finish(false, {}, "WORKER_STOPPED", tr("AI 会话已停止")); }
    m_process.kill(); m_ready = false; m_startDeadline.stop(); m_cancelDeadline.stop(); m_jobDeadline.stop();
    m_buffer.clear(); m_state = "STOPPED"; announce();
}
void AiWorkerBridge::finish(bool ok, const QJsonObject &result, const QString &code, const QString &message) {
    if (m_jobId.isEmpty()) return;
    const auto id = m_jobId;
    if (!ok) emit cancellationRequested(id);
    m_jobId.clear(); m_pending = {}; m_pendingTools.clear();
    m_jobDeadline.stop(); m_cancelDeadline.stop(); m_startDeadline.stop();
    const auto resultCode = m_timedOut && code == "JOB_CANCELLED" ? QString("JOB_TIMEOUT") : code;
    const auto resultMessage = resultCode == "JOB_TIMEOUT" ? tr("AI 任务超过时间预算，已请求停止执行工具") : message;
    m_state = m_ready ? "IDLE" : "STOPPED"; m_error = ok ? QString() : resultMessage;
    m_secret.clear(); emit jobFinished(id, ok, result, resultCode, resultMessage); announce();
}
void AiWorkerBridge::fail(const QString &code, const QString &message) {
    if (m_failing || m_stopping) return;
    m_failing = true; m_ready = false; m_process.kill();
    if (!m_jobId.isEmpty()) { emit cancellationRequested(m_jobId); finish(false, {}, code, message); }
    m_state = "FAILED"; m_error = message; m_buffer.clear(); announce(); m_failing = false;
}
