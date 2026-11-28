package xyz.suonan.myfolder_sever.agent.api;

import com.fasterxml.jackson.databind.JsonNode;
import jakarta.validation.Valid;
import jakarta.validation.constraints.NotBlank;
import jakarta.validation.constraints.NotNull;
import jakarta.validation.constraints.Pattern;
import jakarta.validation.constraints.Size;

import java.time.Instant;
import java.util.List;

public final class AgentTaskDtos {
    private AgentTaskDtos() {}

    public record Actor(
            @NotBlank @Pattern(regexp = "USER|AI|SYSTEM") String type,
            @NotBlank @Size(max = 128) String id) {
    }

    public record CreateTaskRequest(
            @NotBlank @Size(max = 128) String deviceId,
            @NotBlank @Size(max = 128) String idempotencyKey,
            @NotBlank @Pattern(regexp = "[a-z][a-z0-9_.-]{1,127}") String capability,
            @NotBlank @Pattern(regexp = "[0-9]+\\.[0-9]+") String capabilityVersion,
            @Pattern(regexp = "AUTO|ASK_ONCE|ASK_EVERY_TIME|DENY") String approvalPolicy,
            @Valid Actor createdBy,
            @NotNull Instant deadline,
            @NotNull JsonNode payload) {
    }

    public record RetryTaskRequest(
            @NotBlank @Size(max = 128) String idempotencyKey,
            Instant deadline) {
    }

    public record DeviceTaskEvent(
            int protocolVersion,
            @NotBlank String taskId,
            @NotBlank String eventId,
            @NotBlank String eventType,
            @NotBlank String state,
            @Size(max = 128) String leaseOwner,
            Instant occurredAt,
            String code,
            @Size(max = 2048) String message,
            JsonNode data,
            List<String> evidenceRefs) {
    }

    public record TaskLeaseRenewal(
            int protocolVersion,
            @NotBlank String taskId,
            @NotBlank @Size(max = 128) String leaseOwner) {
    }

    public record TaskLeaseGrant(
            String taskId,
            String leaseOwner,
            Instant leaseExpiresAt) {
    }

    public record AgentProfileReport(
            @NotBlank @Size(max = 32) String agentVersion,
            @NotBlank @Size(max = 32) String desktopSessionState,
            @NotNull JsonNode profile) {
    }

    public record CapabilityReport(
            @NotBlank @Pattern(regexp = "[a-z][a-z0-9_.-]{1,127}") String capability,
            @NotBlank @Pattern(regexp = "[0-9]+\\.[0-9]+") String capabilityVersion,
            boolean available,
            JsonNode metadata) {
    }
}
