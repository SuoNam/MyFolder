package xyz.suonan.myfolder_sever.agent.model;

import com.fasterxml.jackson.databind.JsonNode;

import java.time.Instant;

public record AgentProfile(
        String deviceId,
        String agentVersion,
        String desktopSessionState,
        JsonNode profile,
        Instant updatedAt) {
}
