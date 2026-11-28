package xyz.suonan.myfolder_sever.agent.model;

import com.fasterxml.jackson.databind.JsonNode;
import lombok.AllArgsConstructor;
import lombok.Builder;
import lombok.Data;
import lombok.NoArgsConstructor;

import java.time.Instant;

@Data
@Builder
@NoArgsConstructor
@AllArgsConstructor
public class AgentTaskEvent {
    private String eventId;
    private String taskId;
    private long sequence;
    private String traceId;
    private String eventType;
    private AgentTaskState state;
    private String actorType;
    private String actorId;
    private String code;
    private String message;
    private JsonNode data;
    private Instant createdAt;
}
