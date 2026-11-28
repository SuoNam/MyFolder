package xyz.suonan.myfolder_sever.agent.service;

import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import org.springframework.http.HttpStatus;
import org.springframework.stereotype.Service;
import org.springframework.transaction.annotation.Transactional;
import org.springframework.web.socket.TextMessage;
import xyz.suonan.myfolder_sever.MyObject.Device.Device;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import xyz.suonan.myfolder_sever.agent.api.AuthoritySessionDtos;
import xyz.suonan.myfolder_sever.agent.model.AuthoritySession;
import xyz.suonan.myfolder_sever.agent.store.AgentControlRepository;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

import java.time.Instant;
import java.util.List;
import java.util.Set;
import java.util.UUID;

@Service
public class AuthoritySessionService {
    private static final Set<String> DEVICE_FINAL = Set.of("DENIED", "FAILED", "EXPIRED");
    private static final List<String> REVOCABLE = List.of("REQUESTED", "ACTIVATION_REQUIRED", "ACTIVE");

    private final AgentControlRepository repository;
    private final DeviceService devices;
    private final AgentConnectionRegistry connections;
    private final ObjectMapper json;

    public AuthoritySessionService(AgentControlRepository repository, DeviceService devices,
                                   AgentConnectionRegistry connections, ObjectMapper json) {
        this.repository = repository;
        this.devices = devices;
        this.connections = connections;
        this.json = json;
    }

    @Transactional
    public AuthoritySession create(String accountId, AuthoritySessionDtos.CreateRequest request) {
        Device device = devices.find(accountId, request.deviceId());
        repository.expireAuthoritySessions(accountId, Instant.now());
        repository.openAuthoritySession(accountId, request.deviceId()).ifPresent(existing -> {
            throw new AgentException(HttpStatus.CONFLICT, "AUTHORITY_SESSION_ALREADY_OPEN",
                    "该设备已有未结束的权限会话，请先撤销会话 " + existing.sessionId());
        });
        Preset preset = Preset.from(request.preset());
        Instant now = Instant.now();
        AuthoritySession session = new AuthoritySession(
                UUID.randomUUID().toString(), accountId, "USER", accountId,
                device.getDeviceId(), preset.name(), preset.harnessPolicy,
                preset.osExecutor, preset.approvalPolicy, preset.lifetime,
                "REQUESTED", 0, now, request.expiresAt(), null);
        repository.insertAuthoritySession(session);
        audit(session, "AUTHORITY_SESSION_CREATED", "REQUESTED", object(session));
        notifyAuthorityRequest(device, session);
        return session;
    }

    public List<AuthoritySession> list(String accountId, String deviceId, int requestedLimit) {
        if (deviceId != null && !deviceId.isBlank()) devices.find(accountId, deviceId);
        repository.expireAuthoritySessions(accountId, Instant.now());
        return repository.authoritySessions(accountId, deviceId,
                Math.max(1, Math.min(requestedLimit, 200)));
    }

    public AuthoritySession get(String accountId, String sessionId) {
        repository.expireAuthoritySessions(accountId, Instant.now());
        return repository.authoritySession(accountId, sessionId).orElseThrow(() ->
                new AgentException(HttpStatus.NOT_FOUND, "AUTHORITY_SESSION_NOT_FOUND", "权限会话不存在"));
    }

    public void dispatchPending(String accountId, String deviceId) {
        dispatchPending(accountId, deviceId, AgentConnectionRegistry.SESSION_AGENT);
    }

    public void dispatchPending(String accountId, String deviceId, String connectedRole) {
        Device device = devices.find(accountId, deviceId);
        for (AuthoritySession session : repository.pendingAuthoritySessions(accountId, deviceId)) {
            if (AgentConnectionRegistry.SESSION_AGENT.equals(connectedRole)
                    || roleFor(session).equals(connectedRole))
                notify(device, connectedRole, "agent.authority.request",
                        object(session), session.sessionId());
        }
    }

    @Transactional
    public AuthoritySession revoke(String accountId, String sessionId) {
        AuthoritySession session = get(accountId, sessionId);
        if ("REVOKED".equals(session.status())) return session;
        int updated = repository.updateAuthorityStatus(accountId, sessionId, "REVOKED",
                Instant.now(), true, REVOCABLE);
        if (updated != 1) {
            throw new AgentException(HttpStatus.CONFLICT, "AUTHORITY_SESSION_TERMINAL",
                    "已结束的权限会话不能撤销");
        }
        ObjectNode payload = json.createObjectNode();
        payload.put("sessionId", sessionId);
        payload.put("revocationGeneration", session.revocationGeneration() + 1);
        notify(devices.find(accountId, session.deviceId()), roleFor(session),
                "agent.authority.revoke", payload, sessionId);
        AuthoritySession revoked = get(accountId, sessionId);
        audit(revoked, "AUTHORITY_SESSION_REVOKED", "REVOKED", payload);
        return revoked;
    }

    @Transactional
    public void reportStatus(String accountId, String deviceId, String deviceToken,
                             AuthoritySessionDtos.DeviceStatusReport report) {
        reportStatus(accountId, deviceId, deviceToken,
                AgentConnectionRegistry.SESSION_AGENT, report);
    }

    @Transactional
    public void reportStatus(String accountId, String deviceId, String deviceToken,
                             String connectionRole,
                             AuthoritySessionDtos.DeviceStatusReport report) {
        devices.authenticate(accountId, deviceId, deviceToken);
        AuthoritySession session = repository.authoritySessionForDevice(accountId, deviceId,
                report.sessionId()).orElseThrow(() -> new AgentException(HttpStatus.NOT_FOUND,
                "AUTHORITY_SESSION_NOT_FOUND", "权限会话不存在"));
        if (session.expiresAt() != null && !session.expiresAt().isAfter(Instant.now())) {
            repository.updateAuthorityStatus(accountId, session.sessionId(), "EXPIRED", null,
                    false, REVOCABLE);
            throw new AgentException(HttpStatus.CONFLICT, "AUTHORITY_SESSION_EXPIRED", "权限会话已过期");
        }
        validateActualAuthority(session, report);
        if ("ACTIVE".equals(report.status()) && !roleFor(session).equals(connectionRole)) {
            throw new AgentException(HttpStatus.CONFLICT, "AUTHORITY_EXECUTOR_ROLE_MISMATCH",
                    "权限状态不是由请求对应的实际执行器连接上报");
        }
        // A late UI-side ACTIVATION_REQUIRED report must never downgrade an
        // already proven privileged executor (the session and executor use
        // independent WebSocket connections and may race during startup).
        if ("ACTIVE".equals(session.status()) && !"ACTIVE".equals(report.status())) return;
        if ("REVOKED".equals(session.status()) || DEVICE_FINAL.contains(session.status())) return;
        int updated = repository.updateAuthorityStatus(accountId, session.sessionId(), report.status(),
                null, false, List.of("REQUESTED", "ACTIVATION_REQUIRED", "ACTIVE"));
        if (updated != 1) {
            throw new AgentException(HttpStatus.CONFLICT, "AUTHORITY_SESSION_CHANGED",
                    "权限会话状态已变化，请停止使用旧会话");
        }
        ObjectNode details = report.details() != null && report.details().isObject()
                ? (ObjectNode) report.details().deepCopy() : json.createObjectNode();
        details.put("message", report.message() == null ? "" : report.message());
        details.put("actualHarnessPolicy", report.actualHarnessPolicy());
        details.put("actualOsExecutor", report.actualOsExecutor());
        audit(session, "AUTHORITY_SESSION_DEVICE_STATUS", report.status(), details);
    }

    private void validateActualAuthority(AuthoritySession expected,
                                         AuthoritySessionDtos.DeviceStatusReport report) {
        if ("ACTIVE".equals(report.status()) && (!expected.harnessPolicy().equals(report.actualHarnessPolicy())
                || !expected.osExecutor().equals(report.actualOsExecutor()))) {
            throw new AgentException(HttpStatus.CONFLICT, "AUTHORITY_PROOF_MISMATCH",
                    "客户端报告的实际权限低于或不同于请求权限");
        }
        if ("ACTIVATION_REQUIRED".equals(report.status())
                && ("STANDARD".equals(expected.preset()) || "FULL_ACCESS".equals(expected.preset()))) {
            throw new AgentException(HttpStatus.CONFLICT, "AUTHORITY_ACTIVATION_UNEXPECTED",
                    "普通用户权限预设不应要求系统提权");
        }
    }

    private void audit(AuthoritySession session, String action, String outcome,
                       com.fasterxml.jackson.databind.JsonNode details) {
        repository.insertAudit(session.accountId(), session.deviceId(), null, session.sessionId(),
                action, outcome, details, Instant.now());
    }

    private ObjectNode object(AuthoritySession session) {
        return json.valueToTree(session);
    }

    private void notify(Device device, String role, String action,
                        com.fasterxml.jackson.databind.JsonNode payload, String msgId) {
        if (connections.send(device.getUserId(), device.getDeviceId(), role,
                action, payload, msgId)) return;
        // Only the normal session role has the legacy Device WebSocket fallback.
        if (!AgentConnectionRegistry.SESSION_AGENT.equals(role)) return;
        if (device.getWebSocketSession() == null || !device.getWebSocketSession().isOpen()) return;
        try {
            ObjectNode message = json.createObjectNode();
            message.put("action", action);
            message.put("timestamp", Instant.now().toString());
            message.put("msgId", msgId);
            message.set("payload", payload);
            String serialized = json.writeValueAsString(message);
            synchronized (device.getWebSocketSession()) {
                if (device.getWebSocketSession().isOpen())
                    device.getWebSocketSession().sendMessage(new TextMessage(serialized));
            }
        } catch (Exception ignored) {
            // The session remains durable and can be queried after device reconnection.
        }
    }

    private void notifyAuthorityRequest(Device device, AuthoritySession session) {
        String executorRole = roleFor(session);
        notify(device, executorRole, "agent.authority.request", object(session), session.sessionId());
        if (!AgentConnectionRegistry.SESSION_AGENT.equals(executorRole))
            notify(device, AgentConnectionRegistry.SESSION_AGENT, "agent.authority.request",
                    object(session), session.sessionId());
    }

    private String roleFor(AuthoritySession session) {
        return switch (session.osExecutor()) {
            case "SYSTEM_SERVICE" -> AgentConnectionRegistry.SYSTEM_SERVICE;
            case "ADMIN_SESSION" -> AgentConnectionRegistry.ADMIN_SESSION;
            default -> AgentConnectionRegistry.SESSION_AGENT;
        };
    }

    private enum Preset {
        STANDARD("STANDARD", "USER", "INTERACTIVE", "APP_SESSION"),
        FULL_ACCESS("FULL_ACCESS", "USER", "NEVER", "APP_SESSION"),
        FULL_TRUST("FULL_ACCESS", "ADMIN_SESSION", "NEVER", "APP_SESSION"),
        SYSTEM_MODE("FULL_ACCESS", "SYSTEM_SERVICE", "NEVER", "PERSIST_ACROSS_RESTART");

        final String harnessPolicy;
        final String osExecutor;
        final String approvalPolicy;
        final String lifetime;

        Preset(String harnessPolicy, String osExecutor, String approvalPolicy, String lifetime) {
            this.harnessPolicy = harnessPolicy;
            this.osExecutor = osExecutor;
            this.approvalPolicy = approvalPolicy;
            this.lifetime = lifetime;
        }

        static Preset from(String value) {
            try { return valueOf(value); }
            catch (IllegalArgumentException error) {
                throw new AgentException(HttpStatus.BAD_REQUEST, "INVALID_AUTHORITY_PRESET",
                        "未知权限预设");
            }
        }
    }
}
