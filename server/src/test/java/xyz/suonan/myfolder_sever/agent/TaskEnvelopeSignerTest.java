package xyz.suonan.myfolder_sever.agent;

import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import org.junit.jupiter.api.Test;
import xyz.suonan.myfolder_sever.MyObject.Device.Device;
import xyz.suonan.myfolder_sever.agent.model.AgentTask;
import xyz.suonan.myfolder_sever.agent.model.AgentTaskState;
import xyz.suonan.myfolder_sever.agent.service.TaskEnvelopeSigner;

import java.time.Instant;

import static org.junit.jupiter.api.Assertions.*;

class TaskEnvelopeSignerTest {
    @Test
    void verifiesCanonicalFixtureSharedWithDesktopAgent() throws Exception {
        ObjectMapper json = new ObjectMapper();
        TaskEnvelopeSigner signer = new TaskEnvelopeSigner(json);
        ObjectNode envelope = (ObjectNode) json.readTree("""
                {
                  "protocolVersion":2,
                  "taskId":"5d6bd9e9-bc60-486d-b700-f35d74e03d38",
                  "idempotencyKey":"echo-1",
                  "traceId":"0123456789abcdef0123456789abcdef",
                  "accountId":"alice",
                  "deviceId":"device-1",
                  "capability":"task.echo",
                  "capabilityVersion":"1.0",
                  "riskLevel":"LOW",
                  "approvalPolicy":"AUTO",
                  "createdBy":{"type":"USER","id":"alice"},
                  "createdAt":"2026-08-26T00:00:00Z",
                  "deadline":"2030-01-01T00:00:00Z",
                  "payload":{"message":"hello"},
                  "nonce":"0123456789abcdef0123456789abcdef",
                  "signatureKeyId":"device-token:device-1:v1",
                  "signature":"ZNEIdnZuVsk2KMJ2MnoR_sD1Mnhmj1YgL2REf2bDDMI"
                }
                """);
        assertTrue(signer.verify(envelope, "device-secret"));
    }

    @Test
    void signsEveryTaskFieldAndRejectsPayloadMutation() {
        ObjectMapper json = new ObjectMapper();
        TaskEnvelopeSigner signer = new TaskEnvelopeSigner(json);
        AgentTask task = AgentTask.builder()
                .taskId("5d6bd9e9-bc60-486d-b700-f35d74e03d38")
                .idempotencyKey("echo-1")
                .traceId("0123456789abcdef0123456789abcdef")
                .accountId("alice")
                .deviceId("device-1")
                .capability("task.echo")
                .capabilityVersion("1.0")
                .riskLevel("LOW")
                .approvalPolicy("AUTO")
                .createdByType("USER")
                .createdById("alice")
                .state(AgentTaskState.CREATED)
                .payload(json.createObjectNode().put("message", "hello"))
                .createdAt(Instant.parse("2026-08-26T00:00:00Z"))
                .deadline(Instant.parse("2026-08-26T00:05:00Z"))
                .build();
        Device target = new Device();
        target.setDeviceId("device-1");
        target.setDeviceToken("device-secret");

        ObjectNode envelope = signer.sign(task, target);

        assertTrue(signer.verify(envelope, "device-secret"));
        assertEquals(2, envelope.path("protocolVersion").asInt());
        assertEquals("device-token:device-1:v1", envelope.path("signatureKeyId").asText());

        envelope.with("payload").put("message", "tampered");
        assertFalse(signer.verify(envelope, "device-secret"));
    }
}
