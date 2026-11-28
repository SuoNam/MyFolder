package xyz.suonan.myfolder_sever.agent;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import org.junit.jupiter.api.Test;
import org.springframework.web.socket.CloseStatus;
import org.springframework.web.socket.TextMessage;
import org.springframework.web.socket.WebSocketSession;
import xyz.suonan.myfolder_sever.agent.service.AgentConnectionRegistry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

class AgentConnectionRegistryTest {
    @Test void reportWorkIsRejectedForReplacedConnection() {
        var json = new ObjectMapper(); var registry = new AgentConnectionRegistry(json);
        WebSocketSession first = mock(WebSocketSession.class), second = mock(WebSocketSession.class);
        when(first.isOpen()).thenReturn(true); when(second.isOpen()).thenReturn(true);
        registry.attach("alice", "device", first); registry.attach("alice", "device", second);
        org.junit.jupiter.api.Assertions.assertThrows(xyz.suonan.myfolder_sever.agent.api.AgentException.class,
            () -> registry.withCurrentSession("alice", "device", "SESSION_AGENT", first, () -> "wrong"));
        assertEquals("current", registry.withCurrentSession("alice", "device", "SESSION_AGENT", second, () -> "current"));
    }
    private final ObjectMapper json = new ObjectMapper();

    @Test
    void sendsProtocolFrameThroughDedicatedAgentConnection() throws Exception {
        WebSocketSession session = mock(WebSocketSession.class);
        when(session.isOpen()).thenReturn(true);
        AgentConnectionRegistry registry = new AgentConnectionRegistry(json);
        registry.attach("alice", "device-1", session);

        assertTrue(registry.send("alice", "device-1", "agent.task.offer",
                json.createObjectNode().put("taskId", "task-1"), "message-1"));

        var message = org.mockito.ArgumentCaptor.forClass(TextMessage.class);
        verify(session).sendMessage(message.capture());
        JsonNode frame = json.readTree(message.getValue().getPayload());
        assertEquals("agent.task.offer", frame.path("action").asText());
        assertEquals("message-1", frame.path("msgId").asText());
        assertEquals("task-1", frame.path("payload").path("taskId").asText());
    }

    @Test
    void replacingConnectionClosesOldSocketAndStaleDetachKeepsNewSocket() throws Exception {
        WebSocketSession first = mock(WebSocketSession.class);
        WebSocketSession second = mock(WebSocketSession.class);
        when(first.isOpen()).thenReturn(true);
        when(second.isOpen()).thenReturn(true);
        AgentConnectionRegistry registry = new AgentConnectionRegistry(json);

        registry.attach("alice", "device-1", first);
        registry.attach("alice", "device-1", second);
        verify(first).close(any(CloseStatus.class));

        registry.detach("alice", "device-1", first);
        assertTrue(registry.isOnline("alice", "device-1"));
        registry.detach("alice", "device-1", second);
        assertFalse(registry.isOnline("alice", "device-1"));
    }

    @Test
    void keepsSessionAndSystemExecutorsConnectedIndependently() throws Exception {
        WebSocketSession sessionAgent = mock(WebSocketSession.class);
        WebSocketSession systemAgent = mock(WebSocketSession.class);
        when(sessionAgent.isOpen()).thenReturn(true);
        when(systemAgent.isOpen()).thenReturn(true);
        AgentConnectionRegistry registry = new AgentConnectionRegistry(json);

        registry.attach("alice", "device-1", AgentConnectionRegistry.SESSION_AGENT, sessionAgent);
        registry.attach("alice", "device-1", AgentConnectionRegistry.SYSTEM_SERVICE, systemAgent);

        assertTrue(registry.send("alice", "device-1", AgentConnectionRegistry.SYSTEM_SERVICE,
                "agent.authority.request", json.createObjectNode().put("preset", "SYSTEM_MODE"),
                "authority-1"));
        verify(systemAgent).sendMessage(any(TextMessage.class));
        verify(sessionAgent, org.mockito.Mockito.never()).sendMessage(any(TextMessage.class));

        registry.detach("alice", "device-1", AgentConnectionRegistry.SYSTEM_SERVICE, systemAgent);
        assertTrue(registry.isOnline("alice", "device-1"));
        assertFalse(registry.isOnline("alice", "device-1", AgentConnectionRegistry.SYSTEM_SERVICE));
    }
}
