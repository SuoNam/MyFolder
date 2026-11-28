package xyz.suonan.myfolder_sever.Handler;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import jakarta.validation.Validator;
import lombok.RequiredArgsConstructor;
import lombok.extern.slf4j.Slf4j;
import org.springframework.http.HttpStatus;
import org.springframework.stereotype.Component;
import org.springframework.web.socket.CloseStatus;
import org.springframework.web.socket.TextMessage;
import org.springframework.web.socket.WebSocketSession;
import org.springframework.web.socket.handler.TextWebSocketHandler;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import xyz.suonan.myfolder_sever.agent.api.AgentTaskDtos;
import xyz.suonan.myfolder_sever.agent.api.AuthoritySessionDtos;
import xyz.suonan.myfolder_sever.agent.service.AgentConnectionRegistry;
import xyz.suonan.myfolder_sever.agent.service.AgentTaskService;
import xyz.suonan.myfolder_sever.agent.service.AuthoritySessionService;
import xyz.suonan.myfolder_sever.agent.service.DeviceReportChunks;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

import java.time.Instant;
import java.util.LinkedHashMap;
import java.util.Map;

@Component
@RequiredArgsConstructor
@Slf4j
public class AgentHandler extends TextWebSocketHandler {
    private final ObjectMapper json;
    private final Validator validator;
    private final DeviceService devices;
    private final AgentConnectionRegistry connections;
    private final AgentTaskService tasks;
    private final AuthoritySessionService authorities;
    private final xyz.suonan.myfolder_sever.agent.service.DeviceReportService reports;

    @Override
    public void afterConnectionEstablished(WebSocketSession session) throws Exception {
        session.setTextMessageSizeLimit(256 * 1024);
        String accountId = attribute(session, "userId");
        String deviceId = attribute(session, "deviceId");
        String role = attribute(session, "agentRole");
        connections.attach(accountId, deviceId, role, session);
        send(session, "agent.hello.ack", Map.of(
                "protocolVersion", 2, "deviceId", deviceId, "role", role,
                "serverTime", Instant.now(), "features", java.util.List.of("device.report.v1", DeviceReportChunks.FEATURE)), session.getId());
        tasks.dispatchPending(accountId, deviceId, role);
        authorities.dispatchPending(accountId, deviceId, role);
    }

    @Override
    protected void handleTextMessage(WebSocketSession session, TextMessage message) throws Exception {
        String msgId = "";
        try {
            JsonNode root = json.readTree(message.getPayload());
            String action = root.path("action").asText();
            msgId = root.path("msgId").asText();
            String accountId = attribute(session, "userId");
            String deviceId = attribute(session, "deviceId");
            String deviceToken = attribute(session, "deviceToken");
            if ("agent.heartbeat".equals(action)) {
                send(session, "agent.heartbeat.ack", Map.of(
                        "deviceId", deviceId, "serverTime", Instant.now()), msgId);
            } else if ("agent.task.event".equals(action)) {
                AgentTaskDtos.DeviceTaskEvent event = validated(json.treeToValue(
                        root.path("payload"), AgentTaskDtos.DeviceTaskEvent.class));
                tasks.deviceEvent(accountId, deviceId, deviceToken, event);
                send(session, "agent.task.event.ack", Map.of(
                        "taskId", event.taskId(), "eventId", event.eventId()), msgId);
            } else if ("agent.task.lease.renew".equals(action)) {
                AgentTaskDtos.TaskLeaseRenewal renewal = validated(json.treeToValue(
                        root.path("payload"), AgentTaskDtos.TaskLeaseRenewal.class));
                send(session, "agent.task.lease.renew.ack",
                        tasks.renewLease(accountId, deviceId, deviceToken, renewal), msgId);
            } else if ("agent.device.report".equals(action) || "agent.device.report.chunk".equals(action)) {
                if (!AgentConnectionRegistry.SESSION_AGENT.equals(attribute(session, "agentRole")))
                    throw new AgentException(HttpStatus.FORBIDDEN, "REPORT_ROLE_FORBIDDEN", "感知报告仅由用户会话 Agent 上报");
                JsonNode ack = connections.withCurrentSession(accountId, deviceId, AgentConnectionRegistry.SESSION_AGENT, session, () -> {
                    if ("agent.device.report".equals(action)) return reports.ingest(accountId, deviceId, deviceToken, root.path("payload"));
                    if (!session.getAttributes().containsKey(DeviceReportChunks.FEATURE)) devices.authenticate(accountId, deviceId, deviceToken);
                    var chunks = (DeviceReportChunks) session.getAttributes().computeIfAbsent(DeviceReportChunks.FEATURE, key -> new DeviceReportChunks());
                    JsonNode frame = chunks.accept(root.path("payload"), json);
                    return frame == null ? null : reports.ingestChunked(accountId, deviceId, deviceToken, frame);
                });
                if (ack != null) send(session, "agent.device.report.ack", ack, msgId);
            } else if ("agent.profile.report".equals(action)) {
                AgentTaskDtos.AgentProfileReport report = validated(json.treeToValue(
                        root.path("payload"), AgentTaskDtos.AgentProfileReport.class));
                tasks.reportProfile(accountId, deviceId, deviceToken, report);
                send(session, "agent.profile.report.ack", Map.of("deviceId", deviceId), msgId);
            } else if ("agent.capabilities.report".equals(action)) {
                java.util.List<AgentTaskDtos.CapabilityReport> report = json.convertValue(
                        root.path("payload"), json.getTypeFactory().constructCollectionType(
                                java.util.List.class, AgentTaskDtos.CapabilityReport.class));
                report.forEach(this::validated);
                tasks.reportCapabilities(accountId, deviceId, deviceToken, report);
                send(session, "agent.capabilities.report.ack", Map.of("deviceId", deviceId), msgId);
            } else if ("agent.authority.status".equals(action)) {
                AuthoritySessionDtos.DeviceStatusReport report = validated(json.treeToValue(
                        root.path("payload"), AuthoritySessionDtos.DeviceStatusReport.class));
                authorities.reportStatus(accountId, deviceId, deviceToken,
                        attribute(session, "agentRole"), report);
                if ("ACTIVE".equals(report.status())) {
                    tasks.dispatchPending(accountId, deviceId, attribute(session, "agentRole"));
                    connections.send(accountId, deviceId, AgentConnectionRegistry.SESSION_AGENT,
                            "agent.authority.confirmed", root.path("payload"), msgId);
                }
                send(session, "agent.authority.status.ack", Map.of("sessionId", report.sessionId()), msgId);
            } else {
                throw new AgentException(HttpStatus.BAD_REQUEST,
                        "UNKNOWN_AGENT_ACTION", "未知 Agent 实时协议动作");
            }
        } catch (AgentException error) {
            sendError(session, msgId, error.getCode(), error.getMessage());
        } catch (DeviceService.DeviceException error) {
            sendError(session, msgId, error.getCode(), error.getMessage());
        } catch (Exception error) {
            log.warn("Rejected malformed Agent WebSocket message: {}", error.toString());
            sendError(session, msgId, "INVALID_AGENT_MESSAGE", "Agent 实时协议消息格式不正确");
        }
    }

    @Override
    public void afterConnectionClosed(WebSocketSession session, CloseStatus status) {
        session.getAttributes().remove(DeviceReportChunks.FEATURE);
        connections.detach(attribute(session, "userId"), attribute(session, "deviceId"),
                attribute(session, "agentRole"), session);
    }

    private <T> T validated(T value) {
        var violations = validator.validate(value);
        if (!violations.isEmpty()) {
            var first = violations.iterator().next();
            throw new AgentException(HttpStatus.BAD_REQUEST,
                    "INVALID_AGENT_PAYLOAD", first.getPropertyPath() + " " + first.getMessage());
        }
        return value;
    }

    private void send(WebSocketSession session, String action, Object payload, String msgId) throws Exception {
        LinkedHashMap<String, Object> response = new LinkedHashMap<>();
        response.put("action", action);
        response.put("timestamp", Instant.now().toString());
        response.put("msgId", msgId);
        response.put("payload", payload);
        synchronized (session) {
            if (session.isOpen()) session.sendMessage(new TextMessage(json.writeValueAsString(response)));
        }
    }

    private void sendError(WebSocketSession session, String msgId, String code, String message) throws Exception {
        send(session, "protocol.error", Map.of(
                "code", code == null ? "AGENT_PROTOCOL_ERROR" : code,
                "message", message == null ? "Agent 实时协议请求失败" : message), msgId);
    }

    private String attribute(WebSocketSession session, String name) {
        Object value = session.getAttributes().get(name);
        return value == null ? "" : value.toString();
    }
}
