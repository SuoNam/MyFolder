package xyz.suonan.myfolder_sever.agent.model;

import com.fasterxml.jackson.databind.JsonNode;

import java.time.Instant;

public record AgentCapability(
        String deviceId,
        String capability,
        String capabilityVersion,
        boolean available,
        JsonNode metadata,
        Instant updatedAt) {
}
