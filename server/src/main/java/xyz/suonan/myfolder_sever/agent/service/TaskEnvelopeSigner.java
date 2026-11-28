package xyz.suonan.myfolder_sever.agent.service;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import org.springframework.stereotype.Component;
import xyz.suonan.myfolder_sever.MyObject.Device.Device;
import xyz.suonan.myfolder_sever.agent.model.AgentTask;

import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Base64;
import java.util.Collections;
import java.util.Iterator;

@Component
public class TaskEnvelopeSigner {
    private final ObjectMapper json;
    private final SecureRandom random = new SecureRandom();

    public TaskEnvelopeSigner(ObjectMapper json) { this.json = json; }

    public ObjectNode sign(AgentTask task, Device target) {
        ObjectNode envelope = json.createObjectNode();
        envelope.put("protocolVersion", 2);
        envelope.put("taskId", task.getTaskId());
        envelope.put("idempotencyKey", task.getIdempotencyKey());
        envelope.put("traceId", task.getTraceId());
        envelope.put("accountId", task.getAccountId());
        envelope.put("deviceId", task.getDeviceId());
        envelope.put("capability", task.getCapability());
        envelope.put("capabilityVersion", task.getCapabilityVersion());
        envelope.put("riskLevel", task.getRiskLevel());
        envelope.put("approvalPolicy", task.getApprovalPolicy());
        ObjectNode actor = envelope.putObject("createdBy");
        actor.put("type", task.getCreatedByType());
        actor.put("id", task.getCreatedById());
        envelope.put("createdAt", task.getCreatedAt().toString());
        envelope.put("deadline", task.getDeadline().toString());
        envelope.set("payload", task.getPayload().deepCopy());
        envelope.put("nonce", nonce());
        envelope.put("signatureKeyId", "device-token:" + target.getDeviceId() + ":v1");
        envelope.put("signature", signature(envelope, target.getDeviceToken()));
        return envelope;
    }

    public boolean verify(JsonNode envelope, String key) {
        if (envelope == null || !envelope.isObject() || key == null) return false;
        String supplied = envelope.path("signature").asText();
        if (supplied.isBlank()) return false;
        ObjectNode unsigned = ((ObjectNode) envelope).deepCopy();
        unsigned.remove("signature");
        byte[] expected = hmac(canonical(unsigned).getBytes(StandardCharsets.UTF_8), key);
        byte[] actual;
        try { actual = Base64.getUrlDecoder().decode(supplied); }
        catch (IllegalArgumentException invalid) { return false; }
        return MessageDigest.isEqual(expected, actual);
    }

    public String canonical(JsonNode node) {
        if (node == null || node.isNull()) return "null";
        if (node.isObject()) {
            ArrayList<String> names = new ArrayList<>();
            node.fieldNames().forEachRemaining(names::add);
            Collections.sort(names);
            StringBuilder value = new StringBuilder("{");
            for (int index = 0; index < names.size(); index++) {
                if (index > 0) value.append(',');
                String name = names.get(index);
                value.append(quoted(name)).append(':').append(canonical(node.get(name)));
            }
            return value.append('}').toString();
        }
        if (node.isArray()) {
            StringBuilder value = new StringBuilder("[");
            Iterator<JsonNode> values = node.elements();
            boolean first = true;
            while (values.hasNext()) {
                if (!first) value.append(',');
                first = false;
                value.append(canonical(values.next()));
            }
            return value.append(']').toString();
        }
        if (node.isTextual()) return quoted(node.textValue());
        return node.toString();
    }

    private String signature(ObjectNode envelope, String key) {
        return Base64.getUrlEncoder().withoutPadding().encodeToString(
                hmac(canonical(envelope).getBytes(StandardCharsets.UTF_8), key));
    }

    private byte[] hmac(byte[] content, String key) {
        try {
            Mac hmac = Mac.getInstance("HmacSHA256");
            hmac.init(new SecretKeySpec(key.getBytes(StandardCharsets.UTF_8), "HmacSHA256"));
            return hmac.doFinal(content);
        } catch (Exception error) {
            throw new IllegalStateException("Cannot sign Agent Protocol envelope", error);
        }
    }

    private String nonce() {
        byte[] value = new byte[24];
        random.nextBytes(value);
        return Base64.getUrlEncoder().withoutPadding().encodeToString(value);
    }

    private String quoted(String value) {
        try { return json.writeValueAsString(value); }
        catch (Exception error) { throw new IllegalStateException("Cannot canonicalize JSON", error); }
    }
}
