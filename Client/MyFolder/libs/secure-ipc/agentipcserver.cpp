#include "agentipcserver.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QSysInfo>

#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(Q_OS_LINUX)
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace {
constexpr qsizetype MaxFrameBytes = 1024 * 1024;
}

AgentIpcServer::AgentIpcServer(QObject *parent)
    : QObject(parent)
{
    connect(&m_server, &QLocalServer::newConnection, this, &AgentIpcServer::acceptConnections);
}

AgentIpcServer::~AgentIpcServer()
{
    stop();
}

bool AgentIpcServer::start(const QString &serverName, const QByteArray &sessionSecret)
{
    stop();
    if (serverName.trimmed().isEmpty() || sessionSecret.size() < 32) {
        m_lastError = tr("IPC 名称为空或会话密钥长度不足");
        return false;
    }
    m_secret = sessionSecret;
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server.listen(serverName)) {
        m_lastError = m_server.errorString();
        m_secret.clear();
        return false;
    }
    m_lastError.clear();
    return true;
}

void AgentIpcServer::stop()
{
    const auto clients = m_buffers.keys();
    for (QLocalSocket *socket : clients) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
    m_buffers.clear();
    m_peerProcessIds.clear();
    m_authenticated.clear();
    if (m_server.isListening()) m_server.close();
    m_secret.clear();
}

void AgentIpcServer::acceptConnections()
{
    while (QLocalSocket *socket = m_server.nextPendingConnection()) {
        qint64 peerPid = 0;
        QString peerError;
        if (!verifyOperatingSystemPeer(socket, &peerPid, &peerError)) {
            emit protocolViolation("IPC_PEER_FORBIDDEN");
            sendResponse(socket, QString(), false, "IPC_PEER_FORBIDDEN", peerError);
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        m_buffers.insert(socket, QByteArray());
        m_peerProcessIds.insert(socket, peerPid);
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { readClient(socket); });
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
            m_authenticated.remove(socket);
            m_buffers.remove(socket);
            m_peerProcessIds.remove(socket);
            socket->deleteLater();
        });
    }
}

void AgentIpcServer::readClient(QLocalSocket *socket)
{
    // Bound each frame, not the aggregate of valid coalesced messages. Read in
    // small chunks so a malicious peer cannot force a readAll allocation.
    if (!m_buffers.contains(socket)) return;
    do {
        auto &buffer = m_buffers[socket]; buffer.append(socket->read(64 * 1024));
        qsizetype newline = -1;
        while ((newline = buffer.indexOf('\n')) >= 0) {
            if (newline > MaxFrameBytes) break;
            const auto frame = buffer.left(newline).trimmed(); buffer.remove(0, newline + 1);
            if (!frame.isEmpty()) processFrame(socket, frame);
            if (socket->state() == QLocalSocket::UnconnectedState || !m_buffers.contains(socket)) return;
        }
        if (buffer.size() > MaxFrameBytes) {
            emit protocolViolation("IPC_FRAME_TOO_LARGE");
            sendResponse(socket, QString(), false, "IPC_FRAME_TOO_LARGE", tr("IPC 单条消息超过 1 MiB 上限"));
            socket->disconnectFromServer(); return;
        }
    } while (socket->bytesAvailable() > 0);
}

void AgentIpcServer::processFrame(QLocalSocket *socket, const QByteArray &frame)
{
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(frame, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        emit protocolViolation("IPC_INVALID_JSON");
        sendResponse(socket, QString(), false, "IPC_INVALID_JSON", tr("IPC 消息不是有效 JSON 对象"));
        return;
    }
    const QJsonObject request = document.object();
    const QString requestId = request.value("requestId").toString();
    const QString action = request.value("action").toString();
    if (requestId.isEmpty() || action.isEmpty()) {
        emit protocolViolation("IPC_INVALID_REQUEST");
        sendResponse(socket, requestId, false, "IPC_INVALID_REQUEST", tr("IPC 请求缺少 requestId 或 action"));
        return;
    }
    if (!m_authenticated.contains(socket)) {
        if (action != "session.open"
                || !constantTimeSecretMatch(request.value("sessionSecret").toString().toUtf8())) {
            emit protocolViolation("IPC_UNAUTHORIZED");
            sendResponse(socket, requestId, false, "IPC_UNAUTHORIZED", tr("IPC 会话认证失败"));
            socket->disconnectFromServer();
            return;
        }
        m_authenticated.insert(socket);
        sendResponse(socket, requestId, true, "OK", tr("IPC 会话已建立"),
              QJsonObject{{"protocolVersion", 2},
                          {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
                          {"peerPid", m_peerProcessIds.value(socket)},
                          {"osExecutor", "USER"}});
        emit authenticatedClientConnected();
        return;
    }
    if (action == "agent.health") {
        sendResponse(socket, requestId, true, "OK", tr("Agent Service 正常"), QJsonObject{
              {"protocolVersion", 2},
              {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
              {"peerPid", m_peerProcessIds.value(socket)},
              {"osExecutor", "USER"},
              {"kernelType", QSysInfo::kernelType()},
              {"kernelVersion", QSysInfo::kernelVersion()}});
        return;
    }
    if (action == "agent.shutdown") {
        sendResponse(socket, requestId, true, "OK", tr("Agent Service 将退出"));
        QMetaObject::invokeMethod(QCoreApplication::instance(), "quit", Qt::QueuedConnection);
        return;
    }
    emit requestReceived(socket, requestId, action, request.value("payload").toObject());
}

void AgentIpcServer::sendResponse(QLocalSocket *socket, const QString &requestId, bool ok,
                                  const QString &code, const QString &message, const QJsonObject &data)
{
    QJsonObject response{
        {"protocolVersion", 2}, {"requestId", requestId}, {"ok", ok},
        {"code", code}, {"message", message}, {"data", data}
    };
    socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact));
    socket->write("\n");
    socket->flush();
}

void AgentIpcServer::sendEvent(const QString &action, const QJsonValue &payload)
{
    QJsonObject event{
        {"protocolVersion", 2}, {"event", true}, {"action", action}, {"payload", payload}
    };
    const QByteArray serialized = QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n";
    for (QLocalSocket *socket : std::as_const(m_authenticated)) {
        if (socket->state() != QLocalSocket::ConnectedState) continue;
        socket->write(serialized);
        socket->flush();
    }
}

bool AgentIpcServer::constantTimeSecretMatch(const QByteArray &candidate) const
{
    const QByteArray expectedHash = QCryptographicHash::hash(m_secret, QCryptographicHash::Sha256);
    const QByteArray candidateHash = QCryptographicHash::hash(candidate, QCryptographicHash::Sha256);
    unsigned char difference = static_cast<unsigned char>(expectedHash.size() ^ candidateHash.size());
    const qsizetype size = std::min(expectedHash.size(), candidateHash.size());
    for (qsizetype index = 0; index < size; ++index)
        difference |= static_cast<unsigned char>(expectedHash[index] ^ candidateHash[index]);
    return difference == 0;
}

bool AgentIpcServer::verifyOperatingSystemPeer(QLocalSocket *socket, qint64 *peerPid,
                                               QString *errorMessage) const
{
    if (peerPid) *peerPid = 0;
#ifdef Q_OS_WIN
    const HANDLE pipe = reinterpret_cast<HANDLE>(socket->socketDescriptor());
    ULONG clientPid = 0;
    if (pipe == INVALID_HANDLE_VALUE || !GetNamedPipeClientProcessId(pipe, &clientPid)) {
        if (errorMessage) *errorMessage = tr("无法识别命名管道调用进程");
        return false;
    }
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, clientPid);
    if (!process) {
        if (errorMessage) *errorMessage = tr("无法查询命名管道调用进程身份");
        return false;
    }
    HANDLE clientToken = nullptr;
    HANDLE serverToken = nullptr;
    const bool tokensOpened = OpenProcessToken(process, TOKEN_QUERY, &clientToken)
            && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &serverToken);
    CloseHandle(process);
    if (!tokensOpened) {
        if (clientToken) CloseHandle(clientToken);
        if (serverToken) CloseHandle(serverToken);
        if (errorMessage) *errorMessage = tr("无法读取 IPC 调用者访问令牌");
        return false;
    }
    DWORD clientSize = 0;
    DWORD serverSize = 0;
    GetTokenInformation(clientToken, TokenUser, nullptr, 0, &clientSize);
    GetTokenInformation(serverToken, TokenUser, nullptr, 0, &serverSize);
    QByteArray clientStorage(static_cast<qsizetype>(clientSize), Qt::Uninitialized);
    QByteArray serverStorage(static_cast<qsizetype>(serverSize), Qt::Uninitialized);
    const bool usersRead = clientSize > 0 && serverSize > 0
            && GetTokenInformation(clientToken, TokenUser, clientStorage.data(), clientSize, &clientSize)
            && GetTokenInformation(serverToken, TokenUser, serverStorage.data(), serverSize, &serverSize);
    CloseHandle(clientToken);
    CloseHandle(serverToken);
    if (!usersRead) {
        if (errorMessage) *errorMessage = tr("无法读取 IPC 调用者 SID");
        return false;
    }
    const auto clientUser = reinterpret_cast<TOKEN_USER *>(clientStorage.data());
    const auto serverUser = reinterpret_cast<TOKEN_USER *>(serverStorage.data());
    if (!EqualSid(clientUser->User.Sid, serverUser->User.Sid)) {
        if (errorMessage) *errorMessage = tr("IPC 调用者不属于当前用户 SID");
        return false;
    }
    if (peerPid) *peerPid = static_cast<qint64>(clientPid);
    return true;
#elif defined(Q_OS_LINUX)
    struct ucred credentials {};
    socklen_t length = sizeof(credentials);
    if (getsockopt(static_cast<int>(socket->socketDescriptor()), SOL_SOCKET, SO_PEERCRED,
                   &credentials, &length) != 0 || length != sizeof(credentials)) {
        if (errorMessage) *errorMessage = tr("无法读取 Unix Domain Socket peer credential");
        return false;
    }
    if (credentials.uid != geteuid()) {
        if (errorMessage) *errorMessage = tr("IPC 调用者 UID 与 Agent 运行用户不一致");
        return false;
    }
    if (peerPid) *peerPid = credentials.pid;
    return true;
#else
    Q_UNUSED(socket)
    return true;
#endif
}
