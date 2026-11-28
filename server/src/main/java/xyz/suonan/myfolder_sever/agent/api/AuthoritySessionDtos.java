package xyz.suonan.myfolder_sever.agent.api;

import com.fasterxml.jackson.databind.JsonNode;
import jakarta.validation.constraints.Future;
import jakarta.validation.constraints.NotBlank;
import jakarta.validation.constraints.Pattern;
import jakarta.validation.constraints.Size;

import java.time.Instant;

public final class AuthoritySessionDtos {
    private AuthoritySessionDtos() {}

    public record CreateRequest(
            @NotBlank @Size(max = 128) String deviceId,
            @NotBlank @Pattern(regexp = "STANDARD|FULL_ACCESS|FULL_TRUST|SYSTEM_MODE") String preset,
            @Future Instant expiresAt) {
    }

    public record DeviceStatusReport(
            @NotBlank @Size(max = 36) String sessionId,
            @NotBlank @Pattern(regexp = "ACTIVE|ACTIVATION_REQUIRED|DENIED|FAILED|EXPIRED") String status,
            @NotBlank @Pattern(regexp = "STANDARD|FULL_ACCESS") String actualHarnessPolicy,
            @NotBlank @Pattern(regexp = "USER|ADMIN_SESSION|SYSTEM_SERVICE") String actualOsExecutor,
            String message,
            JsonNode details) {
    }
}
