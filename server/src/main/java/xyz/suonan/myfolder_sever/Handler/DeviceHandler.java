package xyz.suonan.myfolder_sever.Handler;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import jakarta.validation.Validator;
import lombok.RequiredArgsConstructor;
import lombok.extern.slf4j.Slf4j;
import org.springframework.stereotype.Component;
import org.springframework.web.socket.CloseStatus;
import org.springframework.web.socket.TextMessage;
import org.springframework.web.socket.WebSocketSession;
import org.springframework.web.socket.handler.TextWebSocketHandler;
import xyz.suonan.myfolder_sever.device.service.DeviceService;
import xyz.suonan.myfolder_sever.agent.api.AgentTaskDtos;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import xyz.suonan.myfolder_sever.agent.api.AuthoritySessionDtos;
import xyz.suonan.myfolder_sever.agent.service.AgentTaskService;
import xyz.suonan.myfolder_sever.agent.service.AuthoritySessionService;

import java.time.Instant;
import java.util.LinkedHashMap;

@Component
@RequiredArgsConstructor
@Slf4j
public class DeviceHandler extends TextWebSocketHandler {
    private final DeviceService deviceService;
    private final ObjectMapper objectMapper;
    private final AgentTaskService agentTaskService;
    private final AuthoritySessionService authoritySessionService;
    private final Validator validator;

    @Override
    public void afterConnectionEstablished(WebSocketSession session) throws Exception {
        String userId = (String) session.getAttributes().get("userId");
        String deviceId = (String) session.getAttributes().get("deviceId");
        deviceService.attachSession(userId, deviceId, session);
        send(session, "hello.ack", deviceService.get(userId, deviceId), session.getId());
        agentTaskService.dispatchPending(userId, deviceId);
        authoritySessionService.dispatchPending(userId, deviceId);
    }

    @Override
    public void handleTextMessage(WebSocketSession session, TextMessage message) throws Exception {
        String msgId = "";
        try {
            JsonNode root = objectMapper.readTree(message.getPayload());
            String action = root.path("action").asText();
            String userId = (String) session.getAttributes().get("userId");
            String deviceId = (String) session.getAttributes().get("deviceId");
            String deviceToken = (String) session.getAttributes().get("deviceToken");
            msgId = root.path("msgId").asText();
            if ("heartbeat".equals(action)) {
                send(session, "heartbeat.ack", deviceService.heartbeat(userId, deviceId, null), msgId);
            } else if ("getDevices".equals(action) || "device.list".equals(action)) {
                send(session, "device.list", deviceService.list(userId), msgId);
            } else if ("hello".equals(action)) {
                send(session, "hello.ack", deviceService.get(userId, deviceId), msgId);
            } else if ("agent.task.event".equals(action)) {
                AgentTaskDtos.DeviceTaskEvent event = validated(objectMapper.treeToValue(
                        root.path("payload"), AgentTaskDtos.DeviceTaskEvent.class));
                agentTaskService.deviceEvent(userId, deviceId, deviceToken, event);
                send(session, "agent.task.event.ack", java.util.Map.of(
                        "taskId", event.taskId(), "eventId", event.eventId()), msgId);
            } else if ("agent.task.lease.renew".equals(action)) {
                AgentTaskDtos.TaskLeaseRenewal renewal = validated(objectMapper.treeToValue(
                        root.path("payload"), AgentTaskDtos.TaskLeaseRenewal.class));
                AgentTaskDtos.TaskLeaseGrant grant = agentTaskService.renewLease(
                        userId, deviceId, deviceToken, renewal);
                send(session, "agent.task.lease.renew.ack", grant, msgId);
            } else if ("agent.profile.report".equals(action)) {
                AgentTaskDtos.AgentProfileReport report = validated(objectMapper.treeToValue(
                        root.path("payload"), AgentTaskDtos.AgentProfileReport.class));
                agentTaskService.reportProfile(userId, deviceId, deviceToken, report);
                send(session, "agent.profile.report.ack", java.util.Map.of("deviceId", deviceId), msgId);
            } else if ("agent.capabilities.report".equals(action)) {
                java.util.List<AgentTaskDtos.CapabilityReport> report = objectMapper.convertValue(
                        root.path("payload"), objectMapper.getTypeFactory().constructCollectionType(
                                java.util.List.class, AgentTaskDtos.CapabilityReport.class));
                report.forEach(this::validated);
                agentTaskService.reportCapabilities(userId, deviceId, deviceToken, report);
                send(session, "agent.capabilities.report.ack", java.util.Map.of("deviceId", deviceId), msgId);
            } else if ("agent.authority.status".equals(action)) {
                AuthoritySessionDtos.DeviceStatusReport report = validated(objectMapper.treeToValue(
                        root.path("payload"), AuthoritySessionDtos.DeviceStatusReport.class));
                authoritySessionService.reportStatus(userId, deviceId, deviceToken, report);
                send(session, "agent.authority.status.ack",
                        java.util.Map.of("sessionId", report.sessionId()), msgId);
            } else {
                throw new AgentException(org.springframework.http.HttpStatus.BAD_REQUEST,
                        "UNKNOWN_WEBSOCKET_ACTION", "未知实时协议动作");
            }
        } catch (AgentException error) {
            sendProtocolError(session, msgId, error.getCode(), error.getMessage());
        } catch (DeviceService.DeviceException error) {
            sendProtocolError(session, msgId, error.getCode(), error.getMessage());
        } catch (Exception error) {
            log.warn("Rejected malformed device WebSocket message: {}", error.toString());
            sendProtocolError(session, msgId, "INVALID_WEBSOCKET_MESSAGE", "实时协议消息格式不正确");
        }
    }

    @Override
    public void afterConnectionClosed(WebSocketSession session, CloseStatus status) {
        deviceService.detachSession((String) session.getAttributes().get("userId"),
                (String) session.getAttributes().get("deviceId"), session);
    }

    private void send(WebSocketSession session, String action, Object payload, String msgId) throws Exception {
        LinkedHashMap<String, Object> response = new LinkedHashMap<>();
        response.put("action", action);
        response.put("timestamp", Instant.now().toString());
        response.put("msgId", msgId);
        response.put("payload", payload);
        String serialized = objectMapper.writeValueAsString(response);
        synchronized (session) {
            if (session.isOpen()) {
                session.sendMessage(new TextMessage(serialized));
            }
        }
    }

    private <T> T validated(T value) {
        var violations = validator.validate(value);
        if (!violations.isEmpty()) {
            var first = violations.iterator().next();
            throw new AgentException(org.springframework.http.HttpStatus.BAD_REQUEST,
                    "INVALID_WEBSOCKET_PAYLOAD", first.getPropertyPath() + " " + first.getMessage());
        }
        return value;
    }

    private void sendProtocolError(WebSocketSession session, String msgId,
                                   String code, String message) throws Exception {
        send(session, "protocol.error", java.util.Map.of(
                "code", code == null ? "PROTOCOL_ERROR" : code,
                "message", message == null ? "实时协议请求失败" : message), msgId);
    }
}
