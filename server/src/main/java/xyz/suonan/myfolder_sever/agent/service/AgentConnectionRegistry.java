package xyz.suonan.myfolder_sever.agent.service;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import lombok.RequiredArgsConstructor;
import org.springframework.stereotype.Component;
import org.springframework.web.socket.CloseStatus;
import org.springframework.web.socket.TextMessage;
import org.springframework.web.socket.WebSocketSession;

import java.time.Instant;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

@Component
@RequiredArgsConstructor
public class AgentConnectionRegistry {
    public static final String SESSION_AGENT = "SESSION_AGENT";
    public static final String ADMIN_SESSION = "ADMIN_SESSION";
    public static final String SYSTEM_SERVICE = "SYSTEM_SERVICE";
    private final ObjectMapper json;
    private final Map<String, WebSocketSession> sessions = new ConcurrentHashMap<>();

    public void attach(String accountId, String deviceId, WebSocketSession session) {
        attach(accountId, deviceId, SESSION_AGENT, session);
    }

    public void attach(String accountId, String deviceId, String role, WebSocketSession session) {
        WebSocketSession previous = sessions.put(key(accountId, deviceId, normalizedRole(role)), session);
        if (previous != null && previous != session && previous.isOpen()) {
            try { previous.close(CloseStatus.NORMAL.withReason("agent connection replaced")); }
            catch (Exception ignored) { }
        }
    }

    public void detach(String accountId, String deviceId, WebSocketSession session) {
        detach(accountId, deviceId, SESSION_AGENT, session);
    }

    public void detach(String accountId, String deviceId, String role, WebSocketSession session) {
        sessions.remove(key(accountId, deviceId, normalizedRole(role)), session);
    }

    public boolean isOnline(String accountId, String deviceId) {
        return isOnline(accountId, deviceId, SESSION_AGENT)
                || isOnline(accountId, deviceId, ADMIN_SESSION)
                || isOnline(accountId, deviceId, SYSTEM_SERVICE);
    }
    public <T> T withCurrentSession(String accountId, String deviceId, String role, WebSocketSession expected, java.util.function.Supplier<T> operation) {
        java.util.concurrent.atomic.AtomicReference<T> result = new java.util.concurrent.atomic.AtomicReference<>();
        sessions.compute(key(accountId, deviceId, normalizedRole(role)), (ignored, current) -> {
            if (current != expected || !expected.isOpen()) throw new xyz.suonan.myfolder_sever.agent.api.AgentException(
                org.springframework.http.HttpStatus.CONFLICT, "AGENT_CONNECTION_REPLACED", "设备连接已被替换");
            result.set(operation.get()); return current;
        });
        return result.get();
    }

    public boolean isOnline(String accountId, String deviceId, String role) {
        WebSocketSession session = sessions.get(key(accountId, deviceId, normalizedRole(role)));
        return session != null && session.isOpen();
    }

    public boolean send(String accountId, String deviceId, String action,
                        JsonNode payload, String msgId) {
        return send(accountId, deviceId, SESSION_AGENT, action, payload, msgId);
    }

    public boolean send(String accountId, String deviceId, String role, String action,
                        JsonNode payload, String msgId) {
        String key = key(accountId, deviceId, normalizedRole(role));
        WebSocketSession session = sessions.get(key);
        if (session == null || !session.isOpen()) return false;
        try {
            ObjectNode message = json.createObjectNode();
            message.put("action", action);
            message.put("timestamp", Instant.now().toString());
            message.put("msgId", msgId == null ? "" : msgId);
            message.set("payload", payload == null ? json.createObjectNode() : payload);
            synchronized (session) {
                if (!session.isOpen()) return false;
                session.sendMessage(new TextMessage(json.writeValueAsString(message)));
            }
            return true;
        } catch (Exception error) {
            sessions.remove(key, session);
            return false;
        }
    }

    private String key(String accountId, String deviceId, String role) {
        return accountId + "\u0000" + deviceId + "\u0000" + role;
    }

    private String normalizedRole(String role) {
        if (ADMIN_SESSION.equals(role) || SYSTEM_SERVICE.equals(role)) return role;
        return SESSION_AGENT;
    }
}
