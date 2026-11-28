package xyz.suonan.myfolder_sever.agent.model;

import java.time.Instant;

public record AuthoritySession(
        String sessionId,
        String accountId,
        String controllerType,
        String controllerId,
        String deviceId,
        String preset,
        String harnessPolicy,
        String osExecutor,
        String approvalPolicy,
        String lifetime,
        String status,
        long revocationGeneration,
        Instant createdAt,
        Instant expiresAt,
        Instant revokedAt) {
}
