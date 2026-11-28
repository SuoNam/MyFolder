package xyz.suonan.myfolder_sever.agent.model;

import com.fasterxml.jackson.databind.JsonNode;
import lombok.AllArgsConstructor;
import lombok.Builder;
import lombok.Data;
import lombok.NoArgsConstructor;

import java.time.Instant;

@Data
@Builder(toBuilder = true)
@NoArgsConstructor
@AllArgsConstructor
public class AgentTask {
    private String taskId;
    private String parentTaskId;
    private int attemptNo;
    private String accountId;
    private String deviceId;
    private String idempotencyKey;
    private String traceId;
    private String capability;
    private String capabilityVersion;
    private String riskLevel;
    private String approvalPolicy;
    private String createdByType;
    private String createdById;
    private AgentTaskState state;
    private JsonNode payload;
    private JsonNode envelope;
    private JsonNode result;
    private String errorCode;
    private String errorMessage;
    private Instant deadline;
    private String leaseOwner;
    private Instant leaseExpiresAt;
    private Instant createdAt;
    private Instant updatedAt;
}
