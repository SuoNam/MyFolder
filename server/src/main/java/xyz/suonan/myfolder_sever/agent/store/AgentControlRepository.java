package xyz.suonan.myfolder_sever.agent.store;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import org.springframework.dao.DuplicateKeyException;
import org.springframework.jdbc.core.JdbcTemplate;
import org.springframework.stereotype.Repository;
import xyz.suonan.myfolder_sever.agent.model.*;

import java.sql.ResultSet;
import java.sql.SQLException;
import java.sql.Timestamp;
import java.time.Instant;
import java.util.List;
import java.util.Optional;

@Repository
public class AgentControlRepository {
    private final JdbcTemplate jdbc;
    private final ObjectMapper json;

    public AgentControlRepository(JdbcTemplate jdbc, ObjectMapper json) {
        this.jdbc = jdbc;
        this.json = json;
    }

    public boolean insertTask(AgentTask task) {
        try {
            jdbc.update("""
                    INSERT INTO agent_task (
                        task_id, parent_task_id, attempt_no, account_id, device_id,
                        idempotency_key, trace_id, capability, capability_version,
                        risk_level, approval_policy, created_by_type, created_by_id,
                        state, payload_json, envelope_json, result_json, error_code,
                        error_message, deadline, lease_owner, lease_expires_at,
                        created_at, updated_at
                    ) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)
                    """,
                    task.getTaskId(), task.getParentTaskId(), task.getAttemptNo(),
                    task.getAccountId(), task.getDeviceId(), task.getIdempotencyKey(),
                    task.getTraceId(), task.getCapability(), task.getCapabilityVersion(),
                    task.getRiskLevel(), task.getApprovalPolicy(), task.getCreatedByType(),
                    task.getCreatedById(), task.getState().name(), stringify(task.getPayload()),
                    stringifyNullable(task.getEnvelope()), stringifyNullable(task.getResult()),
                    task.getErrorCode(), task.getErrorMessage(), timestamp(task.getDeadline()),
                    task.getLeaseOwner(), timestamp(task.getLeaseExpiresAt()),
                    timestamp(task.getCreatedAt()), timestamp(task.getUpdatedAt()));
            return true;
        } catch (DuplicateKeyException duplicate) {
            return false;
        }
    }

    public Optional<AgentTask> findOwned(String accountId, String taskId) {
        return jdbc.query("SELECT * FROM agent_task WHERE account_id=? AND task_id=?",
                this::task, accountId, taskId).stream().findFirst();
    }

    public Optional<AgentTask> findForDevice(String accountId, String deviceId, String taskId) {
        return jdbc.query("SELECT * FROM agent_task WHERE account_id=? AND device_id=? AND task_id=?",
                this::task, accountId, deviceId, taskId).stream().findFirst();
    }

    public Optional<AgentTask> findIdempotent(String accountId, String deviceId,
                                               String capability, String idempotencyKey) {
        return jdbc.query("""
                        SELECT * FROM agent_task
                        WHERE account_id=? AND device_id=? AND capability=? AND idempotency_key=?
                        """, this::task, accountId, deviceId, capability, idempotencyKey)
                .stream().findFirst();
    }

    public List<AgentTask> list(String accountId, String deviceId, int limit) {
        if (deviceId == null || deviceId.isBlank()) {
            return jdbc.query("""
                    SELECT * FROM agent_task WHERE account_id=?
                    ORDER BY created_at DESC LIMIT ?
                    """, this::task, accountId, limit);
        }
        return jdbc.query("""
                SELECT * FROM agent_task WHERE account_id=? AND device_id=?
                ORDER BY created_at DESC LIMIT ?
                """, this::task, accountId, deviceId, limit);
    }

    public List<AgentTask> pendingForDevice(String accountId, String deviceId) {
        return jdbc.query("""
                SELECT * FROM agent_task
                WHERE account_id=? AND device_id=?
                  AND state IN ('DISPATCHED','RECEIVED','WAITING_APPROVAL','ACCEPTED','RUNNING')
                ORDER BY created_at ASC
                """, this::task, accountId, deviceId);
    }

    public List<AgentTask> expiredActiveTasks(Instant now, int limit) {
        return jdbc.query("""
                SELECT * FROM agent_task
                WHERE state IN ('CREATED','DISPATCHED','RECEIVED','WAITING_APPROVAL','ACCEPTED','RUNNING')
                  AND deadline <= ?
                ORDER BY deadline ASC LIMIT ?
                """, this::task, timestamp(now), limit);
    }

    public List<AgentTask> expiredLeasedTasks(Instant now, int limit) {
        return jdbc.query("""
                SELECT * FROM agent_task
                WHERE state='RUNNING' AND deadline > ?
                  AND lease_owner IS NOT NULL AND lease_expires_at <= ?
                ORDER BY lease_expires_at ASC LIMIT ?
                """, this::task, timestamp(now), timestamp(now), limit);
    }

    public int acquireOrRenewLease(String taskId, String leaseOwner, Instant now,
                                   Instant leaseExpiresAt, List<AgentTaskState> expected) {
        String placeholders = String.join(",", expected.stream().map(ignored -> "?").toList());
        java.util.ArrayList<Object> args = new java.util.ArrayList<>();
        args.add(leaseOwner);
        args.add(timestamp(leaseExpiresAt));
        args.add(timestamp(now));
        args.add(taskId);
        expected.forEach(value -> args.add(value.name()));
        args.add(timestamp(now));
        args.add(leaseOwner);
        return jdbc.update("UPDATE agent_task SET lease_owner=?, lease_expires_at=?, updated_at=? "
                + "WHERE task_id=? AND state IN (" + placeholders + ") "
                + "AND (lease_owner IS NULL OR lease_expires_at<=? OR lease_owner=?)", args.toArray());
    }

    public int failExpiredLease(String taskId, String leaseOwner, Instant now) {
        return jdbc.update("""
                UPDATE agent_task
                SET state='FAILED', result_json=NULL, error_code='LEASE_EXPIRED',
                    error_message='任务执行租约已失效，需要创建新 attempt 重试',
                    lease_owner=NULL, lease_expires_at=NULL, updated_at=?
                WHERE task_id=? AND state='RUNNING' AND lease_owner=?
                  AND lease_expires_at<=?
                """, timestamp(now), taskId, leaseOwner, timestamp(now));
    }

    public void clearLease(String taskId) {
        jdbc.update("UPDATE agent_task SET lease_owner=NULL, lease_expires_at=NULL WHERE task_id=?", taskId);
    }

    public void updateEnvelopeAndState(String taskId, JsonNode envelope, AgentTaskState state, Instant updatedAt) {
        jdbc.update("UPDATE agent_task SET envelope_json=?, state=?, updated_at=? WHERE task_id=?",
                stringify(envelope), state.name(), timestamp(updatedAt), taskId);
    }

    public int updateState(String taskId, AgentTaskState state, JsonNode result, String errorCode,
                           String errorMessage, Instant updatedAt, List<AgentTaskState> expected) {
        String placeholders = String.join(",", expected.stream().map(ignored -> "?").toList());
        java.util.ArrayList<Object> args = new java.util.ArrayList<>();
        args.add(state.name());
        args.add(stringifyNullable(result));
        args.add(errorCode);
        args.add(errorMessage);
        args.add(timestamp(updatedAt));
        args.add(taskId);
        expected.forEach(value -> args.add(value.name()));
        return jdbc.update("UPDATE agent_task SET state=?, result_json=?, error_code=?, error_message=?, updated_at=? "
                + "WHERE task_id=? AND state IN (" + placeholders + ")", args.toArray());
    }

    public boolean eventExists(String eventId) {
        Integer count = jdbc.queryForObject("SELECT COUNT(*) FROM agent_task_event WHERE event_id=?",
                Integer.class, eventId);
        return count != null && count > 0;
    }

    public long nextSequence(String taskId) {
        Long value = jdbc.queryForObject(
                "SELECT COALESCE(MAX(sequence_no),0)+1 FROM agent_task_event WHERE task_id=?",
                Long.class, taskId);
        return value == null ? 1 : value;
    }

    public boolean insertEvent(AgentTaskEvent event) {
        try {
            jdbc.update("""
                    INSERT INTO agent_task_event (
                        event_id, task_id, sequence_no, trace_id, event_type, state,
                        actor_type, actor_id, code, message, data_json, created_at
                    ) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)
                    """, event.getEventId(), event.getTaskId(), event.getSequence(), event.getTraceId(),
                    event.getEventType(), event.getState().name(), event.getActorType(), event.getActorId(),
                    event.getCode(), event.getMessage(), stringify(event.getData()), timestamp(event.getCreatedAt()));
            return true;
        } catch (DuplicateKeyException duplicate) {
            return false;
        }
    }

    public List<AgentTaskEvent> events(String taskId) {
        return jdbc.query("SELECT * FROM agent_task_event WHERE task_id=? ORDER BY sequence_no",
                this::event, taskId);
    }

    public void upsertProfile(String accountId, String deviceId, String agentVersion,
                              String desktopSessionState, JsonNode profile, Instant now) {
        jdbc.update("""
                INSERT INTO agent_profile
                    (account_id, device_id, agent_version, desktop_session_state, profile_json, updated_at)
                VALUES (?,?,?,?,?,?)
                ON DUPLICATE KEY UPDATE agent_version=VALUES(agent_version),
                    desktop_session_state=VALUES(desktop_session_state),
                    profile_json=VALUES(profile_json), updated_at=VALUES(updated_at)
                """, accountId, deviceId, agentVersion, desktopSessionState,
                stringify(profile), timestamp(now));
    }

    public Optional<AgentProfile> profile(String accountId, String deviceId) {
        return jdbc.query("SELECT * FROM agent_profile WHERE account_id=? AND device_id=?", (rs, row) ->
                new AgentProfile(rs.getString("device_id"), rs.getString("agent_version"),
                        rs.getString("desktop_session_state"), parse(rs.getString("profile_json")),
                        instant(rs, "updated_at")), accountId, deviceId).stream().findFirst();
    }

    public void replaceCapabilities(String accountId, String deviceId,
                                    List<AgentCapability> capabilities, Instant now) {
        jdbc.update("DELETE FROM device_capability WHERE account_id=? AND device_id=?", accountId, deviceId);
        for (AgentCapability capability : capabilities) {
            jdbc.update("""
                    INSERT INTO device_capability
                        (account_id, device_id, capability, capability_version, available, metadata_json, updated_at)
                    VALUES (?,?,?,?,?,?,?)
                    """, accountId, deviceId, capability.capability(), capability.capabilityVersion(),
                    capability.available(), stringify(capability.metadata()), timestamp(now));
        }
    }

    public List<AgentCapability> capabilities(String accountId, String deviceId) {
        return jdbc.query("""
                SELECT * FROM device_capability WHERE account_id=? AND device_id=?
                ORDER BY capability, capability_version
                """, (rs, row) -> new AgentCapability(rs.getString("device_id"),
                rs.getString("capability"), rs.getString("capability_version"),
                rs.getBoolean("available"), parse(rs.getString("metadata_json")),
                instant(rs, "updated_at")), accountId, deviceId);
    }

    public void insertAuthoritySession(AuthoritySession session) {
        jdbc.update("""
                INSERT INTO authority_session (
                    session_id, account_id, controller_type, controller_id, device_id,
                    preset, harness_policy, os_executor, approval_policy, lifetime,
                    status, revocation_generation, created_at, expires_at, revoked_at
                ) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)
                """, session.sessionId(), session.accountId(), session.controllerType(),
                session.controllerId(), session.deviceId(), session.preset(), session.harnessPolicy(),
                session.osExecutor(), session.approvalPolicy(), session.lifetime(), session.status(),
                session.revocationGeneration(), timestamp(session.createdAt()),
                timestamp(session.expiresAt()), timestamp(session.revokedAt()));
    }

    public Optional<AuthoritySession> authoritySession(String accountId, String sessionId) {
        return jdbc.query("SELECT * FROM authority_session WHERE account_id=? AND session_id=?",
                this::authoritySession, accountId, sessionId).stream().findFirst();
    }

    public Optional<AuthoritySession> authoritySessionForDevice(String accountId, String deviceId,
                                                                 String sessionId) {
        return jdbc.query("""
                SELECT * FROM authority_session
                WHERE account_id=? AND device_id=? AND session_id=?
                """, this::authoritySession, accountId, deviceId, sessionId).stream().findFirst();
    }

    public List<AuthoritySession> authoritySessions(String accountId, String deviceId, int limit) {
        if (deviceId == null || deviceId.isBlank()) {
            return jdbc.query("""
                    SELECT * FROM authority_session WHERE account_id=?
                    ORDER BY created_at DESC LIMIT ?
                    """, this::authoritySession, accountId, limit);
        }
        return jdbc.query("""
                SELECT * FROM authority_session WHERE account_id=? AND device_id=?
                ORDER BY created_at DESC LIMIT ?
                """, this::authoritySession, accountId, deviceId, limit);
    }

    public List<AuthoritySession> pendingAuthoritySessions(String accountId, String deviceId) {
        return jdbc.query("""
                SELECT * FROM authority_session
                WHERE account_id=? AND device_id=?
                  AND status IN ('REQUESTED','ACTIVATION_REQUIRED')
                  AND (expires_at IS NULL OR expires_at > CURRENT_TIMESTAMP(3))
                ORDER BY created_at ASC
                """, this::authoritySession, accountId, deviceId);
    }

    public Optional<AuthoritySession> openAuthoritySession(String accountId, String deviceId) {
        return jdbc.query("""
                SELECT * FROM authority_session
                WHERE account_id=? AND device_id=?
                  AND status IN ('REQUESTED','ACTIVATION_REQUIRED','ACTIVE')
                  AND (expires_at IS NULL OR expires_at > CURRENT_TIMESTAMP(3))
                ORDER BY created_at DESC LIMIT 1
                """, this::authoritySession, accountId, deviceId).stream().findFirst();
    }

    public int expireAuthoritySessions(String accountId, Instant now) {
        return jdbc.update("""
                UPDATE authority_session SET status='EXPIRED'
                WHERE account_id=? AND status IN ('REQUESTED','ACTIVATION_REQUIRED','ACTIVE')
                  AND expires_at IS NOT NULL AND expires_at <= ?
                """, accountId, timestamp(now));
    }

    public int updateAuthorityStatus(String accountId, String sessionId, String status,
                                     Instant revokedAt, boolean incrementGeneration,
                                     List<String> expectedStatuses) {
        String placeholders = String.join(",", expectedStatuses.stream().map(ignored -> "?").toList());
        java.util.ArrayList<Object> args = new java.util.ArrayList<>();
        args.add(status);
        args.add(timestamp(revokedAt));
        args.add(incrementGeneration ? 1 : 0);
        args.add(accountId);
        args.add(sessionId);
        args.addAll(expectedStatuses);
        return jdbc.update("UPDATE authority_session SET status=?, revoked_at=?, "
                + "revocation_generation=revocation_generation+? WHERE account_id=? AND session_id=? "
                + "AND status IN (" + placeholders + ")", args.toArray());
    }

    public void insertAudit(String accountId, String deviceId, String taskId,
                            String authoritySessionId, String action, String outcome,
                            JsonNode details, Instant createdAt) {
        jdbc.update("""
                INSERT INTO agent_audit_log (
                    audit_id, account_id, device_id, task_id, authority_session_id,
                    action, outcome, details_json, created_at
                ) VALUES (?,?,?,?,?,?,?,?,?)
                """, java.util.UUID.randomUUID().toString(), accountId, deviceId, taskId,
                authoritySessionId, action, outcome, stringify(details), timestamp(createdAt));
    }

    private AgentTask task(ResultSet rs, int row) throws SQLException {
        return AgentTask.builder()
                .taskId(rs.getString("task_id"))
                .parentTaskId(rs.getString("parent_task_id"))
                .attemptNo(rs.getInt("attempt_no"))
                .accountId(rs.getString("account_id"))
                .deviceId(rs.getString("device_id"))
                .idempotencyKey(rs.getString("idempotency_key"))
                .traceId(rs.getString("trace_id"))
                .capability(rs.getString("capability"))
                .capabilityVersion(rs.getString("capability_version"))
                .riskLevel(rs.getString("risk_level"))
                .approvalPolicy(rs.getString("approval_policy"))
                .createdByType(rs.getString("created_by_type"))
                .createdById(rs.getString("created_by_id"))
                .state(AgentTaskState.valueOf(rs.getString("state")))
                .payload(parse(rs.getString("payload_json")))
                .envelope(parseNullable(rs.getString("envelope_json")))
                .result(parseNullable(rs.getString("result_json")))
                .errorCode(rs.getString("error_code"))
                .errorMessage(rs.getString("error_message"))
                .deadline(instant(rs, "deadline"))
                .leaseOwner(rs.getString("lease_owner"))
                .leaseExpiresAt(instantNullable(rs, "lease_expires_at"))
                .createdAt(instant(rs, "created_at"))
                .updatedAt(instant(rs, "updated_at"))
                .build();
    }

    private AgentTaskEvent event(ResultSet rs, int row) throws SQLException {
        return AgentTaskEvent.builder()
                .eventId(rs.getString("event_id"))
                .taskId(rs.getString("task_id"))
                .sequence(rs.getLong("sequence_no"))
                .traceId(rs.getString("trace_id"))
                .eventType(rs.getString("event_type"))
                .state(AgentTaskState.valueOf(rs.getString("state")))
                .actorType(rs.getString("actor_type"))
                .actorId(rs.getString("actor_id"))
                .code(rs.getString("code"))
                .message(rs.getString("message"))
                .data(parse(rs.getString("data_json")))
                .createdAt(instant(rs, "created_at"))
                .build();
    }

    private AuthoritySession authoritySession(ResultSet rs, int row) throws SQLException {
        return new AuthoritySession(
                rs.getString("session_id"), rs.getString("account_id"),
                rs.getString("controller_type"), rs.getString("controller_id"),
                rs.getString("device_id"), rs.getString("preset"),
                rs.getString("harness_policy"), rs.getString("os_executor"),
                rs.getString("approval_policy"), rs.getString("lifetime"),
                rs.getString("status"), rs.getLong("revocation_generation"),
                instant(rs, "created_at"), instantNullable(rs, "expires_at"),
                instantNullable(rs, "revoked_at"));
    }

    private String stringify(JsonNode value) {
        try { return json.writeValueAsString(value == null ? json.createObjectNode() : value); }
        catch (Exception error) { throw new IllegalStateException("Cannot serialize agent JSON", error); }
    }

    private String stringifyNullable(JsonNode value) { return value == null ? null : stringify(value); }

    private JsonNode parse(String value) {
        try { return json.readTree(value == null || value.isBlank() ? "{}" : value); }
        catch (Exception error) { throw new IllegalStateException("Cannot parse stored agent JSON", error); }
    }

    private JsonNode parseNullable(String value) { return value == null ? null : parse(value); }
    private Timestamp timestamp(Instant value) { return value == null ? null : Timestamp.from(value); }
    private Instant instant(ResultSet rs, String column) throws SQLException { return rs.getTimestamp(column).toInstant(); }
    private Instant instantNullable(ResultSet rs, String column) throws SQLException {
        Timestamp value = rs.getTimestamp(column);
        return value == null ? null : value.toInstant();
    }
}
