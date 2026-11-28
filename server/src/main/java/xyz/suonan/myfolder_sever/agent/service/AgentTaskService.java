package xyz.suonan.myfolder_sever.agent.service;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import org.springframework.beans.factory.annotation.Value;
import org.springframework.http.HttpStatus;
import org.springframework.stereotype.Service;
import org.springframework.transaction.annotation.Transactional;
import org.springframework.scheduling.annotation.Scheduled;
import org.springframework.web.socket.TextMessage;
import xyz.suonan.myfolder_sever.MyObject.Device.Device;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import xyz.suonan.myfolder_sever.agent.api.AgentTaskDtos;
import xyz.suonan.myfolder_sever.agent.model.*;
import xyz.suonan.myfolder_sever.agent.store.AgentControlRepository;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

import java.time.Duration;
import java.time.Instant;
import java.util.*;

@Service
public class AgentTaskService {
    private static final Set<AgentTaskState> ACTIVE = EnumSet.of(
            AgentTaskState.CREATED, AgentTaskState.DISPATCHED, AgentTaskState.RECEIVED,
            AgentTaskState.WAITING_APPROVAL, AgentTaskState.ACCEPTED, AgentTaskState.RUNNING);

    private final AgentControlRepository repository;
    private final AgentCapabilityRegistry registry;
    private final TaskEnvelopeSigner signer;
    private final DeviceService devices;
    private final AgentConnectionRegistry connections;
    private final ObjectMapper json;
    private final Duration maximumTimeout;
    private final Duration leaseDuration;

    public AgentTaskService(AgentControlRepository repository,
                            AgentCapabilityRegistry registry,
                            TaskEnvelopeSigner signer,
                            DeviceService devices,
                            AgentConnectionRegistry connections,
                            ObjectMapper json,
                            @Value("${agent.maximum-task-timeout:PT24H}") Duration maximumTimeout,
                            @Value("${agent.task-lease-duration:PT30S}") Duration leaseDuration) {
        this.repository = repository;
        this.registry = registry;
        this.signer = signer;
        this.devices = devices;
        this.connections = connections;
        this.json = json;
        this.maximumTimeout = maximumTimeout;
        this.leaseDuration = leaseDuration.compareTo(Duration.ofSeconds(10)) < 0
                ? Duration.ofSeconds(10) : leaseDuration;
    }

    @Transactional
    public AgentTask create(String accountId, AgentTaskDtos.CreateTaskRequest request) {
        return createInternal(accountId, request, null, 1);
    }

    public List<AgentTask> list(String accountId, String deviceId, int requestedLimit) {
        if (deviceId != null && !deviceId.isBlank()) devices.find(accountId, deviceId);
        return repository.list(accountId, deviceId, Math.max(1, Math.min(requestedLimit, 200)));
    }

    public AgentTask get(String accountId, String taskId) {
        return repository.findOwned(accountId, taskId).orElseThrow(this::notFound);
    }

    public List<AgentTaskEvent> events(String accountId, String taskId) {
        AgentTask task = get(accountId, taskId);
        return repository.events(task.getTaskId());
    }

    @Transactional
    public AgentTask approve(String accountId, String taskId) {
        AgentTask task = get(accountId, taskId);
        if (task.getState() != AgentTaskState.WAITING_APPROVAL) {
            throw conflict("TASK_NOT_WAITING_APPROVAL", "任务当前不在等待审批状态");
        }
        Instant now = Instant.now();
        transition(task, AgentTaskState.ACCEPTED, null, null, null,
                List.of(AgentTaskState.WAITING_APPROVAL));
        append(task, "ACCEPTED", AgentTaskState.ACCEPTED, "USER", accountId,
                null, "任务已由账号所有者批准", object(), now, null);
        notify(devices.find(accountId, task.getDeviceId()), "agent.task.approved", task.getEnvelope(), taskId);
        return get(accountId, taskId);
    }

    @Transactional
    public AgentTask cancel(String accountId, String taskId) {
        AgentTask task = get(accountId, taskId);
        if (task.getState().terminal()) return task;
        Instant now = Instant.now();
        transition(task, AgentTaskState.CANCELLED, null, "CANCELLED_BY_USER", "任务已由用户取消",
                new ArrayList<>(ACTIVE));
        repository.clearLease(task.getTaskId());
        append(task, "CANCEL_REQUESTED", AgentTaskState.CANCELLED, "USER", accountId,
                "CANCELLED_BY_USER", "任务已由用户取消", object(), now, null);
        ObjectNode payload = object();
        payload.put("taskId", taskId);
        notify(devices.find(accountId, task.getDeviceId()), "agent.task.cancel", payload, taskId);
        return get(accountId, taskId);
    }

    @Transactional
    public AgentTask retry(String accountId, String taskId, AgentTaskDtos.RetryTaskRequest retry) {
        AgentTask previous = get(accountId, taskId);
        if (!previous.getState().terminal()) {
            throw conflict("TASK_NOT_TERMINAL", "只有已结束的任务可以重试");
        }
        Instant deadline = retry.deadline() == null
                ? Instant.now().plus(Duration.between(previous.getCreatedAt(), previous.getDeadline()))
                : retry.deadline();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                previous.getDeviceId(), retry.idempotencyKey(), previous.getCapability(),
                previous.getCapabilityVersion(), previous.getApprovalPolicy(),
                new AgentTaskDtos.Actor("USER", accountId), deadline, previous.getPayload());
        return createInternal(accountId, request, previous.getTaskId(), previous.getAttemptNo() + 1);
    }

    @Transactional
    public void deviceEvent(String accountId, String deviceId, String deviceToken,
                            AgentTaskDtos.DeviceTaskEvent event) {
        devices.authenticate(accountId, deviceId, deviceToken);
        if (event.protocolVersion() != 2) {
            throw invalid("PROTOCOL_VERSION_UNSUPPORTED", "Agent Protocol 版本不受支持");
        }
        if (repository.eventExists(event.eventId())) return;
        AgentTask task = repository.findForDevice(accountId, deviceId, event.taskId())
                .orElseThrow(this::notFound);
        AgentTaskState requested;
        try { requested = AgentTaskState.valueOf(event.state()); }
        catch (IllegalArgumentException invalid) {
            throw invalid("INVALID_TASK_STATE", "客户端上报了未知任务状态");
        }
        if (!allowed(task.getState(), requested, event.eventType())) {
            throw conflict("INVALID_TASK_TRANSITION",
                    "不允许从 " + task.getState() + " 进入 " + requested);
        }
        if (requested == AgentTaskState.RUNNING && task.getState() != AgentTaskState.RUNNING) {
            acquireExecutionLease(task, event.leaseOwner());
        } else if (task.getState() == AgentTaskState.RUNNING) {
            requireExecutionLease(task, event.leaseOwner(), Instant.now());
        }
        JsonNode data = event.data() == null ? object() : event.data();
        JsonNode result = requested == AgentTaskState.SUCCEEDED ? data : null;
        String code = requested == AgentTaskState.FAILED || requested == AgentTaskState.TIMED_OUT
                || requested == AgentTaskState.REJECTED ? emptyToNull(event.code()) : null;
        String message = emptyToNull(event.message());
        transition(task, requested, result, code, message, List.of(task.getState()));
        append(task, event.eventType(), requested, "DEVICE", deviceId, code, message,
                data, event.occurredAt() == null ? Instant.now() : event.occurredAt(), event.eventId());
        if (requested.terminal()) repository.clearLease(task.getTaskId());
    }

    @Transactional
    public AgentTaskDtos.TaskLeaseGrant renewLease(String accountId, String deviceId, String deviceToken,
                                                    AgentTaskDtos.TaskLeaseRenewal renewal) {
        devices.authenticate(accountId, deviceId, deviceToken);
        if (renewal.protocolVersion() != 2) {
            throw invalid("PROTOCOL_VERSION_UNSUPPORTED", "Agent Protocol 版本不受支持");
        }
        AgentTask task = repository.findForDevice(accountId, deviceId, renewal.taskId())
                .orElseThrow(this::notFound);
        if (task.getState() != AgentTaskState.RUNNING) {
            throw conflict("TASK_NOT_RUNNING", "只有执行中的任务可以续期");
        }
        Instant now = Instant.now();
        requireExecutionLease(task, renewal.leaseOwner(), now);
        Instant expiresAt = leaseExpiry(task, now);
        int updated = repository.acquireOrRenewLease(task.getTaskId(), renewal.leaseOwner(), now,
                expiresAt, List.of(AgentTaskState.RUNNING));
        if (updated != 1) throw conflict("TASK_LEASE_CHANGED", "任务租约已被其他执行器更新");
        return new AgentTaskDtos.TaskLeaseGrant(task.getTaskId(), renewal.leaseOwner(), expiresAt);
    }

    @Transactional
    public void reportProfile(String accountId, String deviceId, String deviceToken,
                              AgentTaskDtos.AgentProfileReport report) {
        devices.authenticate(accountId, deviceId, deviceToken);
        repository.upsertProfile(accountId, deviceId, report.agentVersion(),
                report.desktopSessionState(), report.profile(), Instant.now());
    }

    @Transactional
    public void reportCapabilities(String accountId, String deviceId, String deviceToken,
                                   List<AgentTaskDtos.CapabilityReport> report) {
        devices.authenticate(accountId, deviceId, deviceToken);
        Instant now = Instant.now();
        List<AgentCapability> capabilities = (report == null ? List.<AgentTaskDtos.CapabilityReport>of() : report)
                .stream().limit(512).map(item -> new AgentCapability(deviceId, item.capability(),
                        item.capabilityVersion(), item.available(),
                        item.metadata() == null ? object() : item.metadata(), now)).toList();
        repository.replaceCapabilities(accountId, deviceId, capabilities, now);
    }

    public AgentProfile profile(String accountId, String deviceId) {
        devices.find(accountId, deviceId);
        return repository.profile(accountId, deviceId).orElseThrow(() ->
                new AgentException(HttpStatus.NOT_FOUND, "AGENT_PROFILE_NOT_FOUND", "设备尚未上报 Agent 画像"));
    }

    public List<AgentCapability> capabilities(String accountId, String deviceId) {
        devices.find(accountId, deviceId);
        return repository.capabilities(accountId, deviceId);
    }

    public void dispatchPending(String accountId, String deviceId) {
        dispatchPending(accountId, deviceId, preferredRole(accountId, deviceId));
    }

    public void dispatchPending(String accountId, String deviceId, String connectedRole) {
        if (!preferredRole(accountId, deviceId).equals(connectedRole)) return;
        Device target = devices.find(accountId, deviceId);
        for (AgentTask task : repository.pendingForDevice(accountId, deviceId)) {
            if (task.getState() == AgentTaskState.CANCELLED || task.getEnvelope() == null) continue;
            notify(target, "agent.task.offer", task.getEnvelope(), task.getTaskId());
        }
    }

    @Scheduled(fixedDelayString = "${agent.deadline-sweep-interval-ms:1000}")
    @Transactional
    public int expireDueTasks() {
        Instant now = Instant.now();
        int expired = 0;
        for (AgentTask task : repository.expiredActiveTasks(now, 500)) {
            int updated = repository.updateState(task.getTaskId(), AgentTaskState.TIMED_OUT,
                    null, "DEADLINE_EXPIRED", "任务已超过截止时间", now,
                    new ArrayList<>(ACTIVE));
            if (updated != 1) continue;
            repository.clearLease(task.getTaskId());
            task.setState(AgentTaskState.TIMED_OUT);
            append(task, "TIMED_OUT", AgentTaskState.TIMED_OUT, "SYSTEM", "deadline-sweeper",
                    "DEADLINE_EXPIRED", "任务已超过截止时间", object(), now, null);
            ObjectNode payload = object();
            payload.put("taskId", task.getTaskId());
            payload.put("reason", "DEADLINE_EXPIRED");
            try {
                notify(devices.find(task.getAccountId(), task.getDeviceId()),
                        "agent.task.cancel", payload, task.getTaskId());
            } catch (RuntimeException ignored) {
                // The durable terminal state is authoritative even if the device was deleted/offline.
            }
            expired++;
        }
        return expired;
    }

    @Scheduled(fixedDelayString = "${agent.lease-sweep-interval-ms:5000}")
    @Transactional
    public int expireLostLeases() {
        Instant now = Instant.now();
        int expired = 0;
        for (AgentTask task : repository.expiredLeasedTasks(now, 500)) {
            String expiredOwner = task.getLeaseOwner();
            if (repository.failExpiredLease(task.getTaskId(), expiredOwner, now) != 1) continue;
            task.setState(AgentTaskState.FAILED);
            task.setLeaseOwner(null);
            task.setLeaseExpiresAt(null);
            ObjectNode details = object();
            details.put("expiredLeaseOwner", expiredOwner);
            details.put("recovery", "CREATE_NEW_ATTEMPT");
            append(task, "LEASE_EXPIRED", AgentTaskState.FAILED, "SYSTEM", "lease-sweeper",
                    "LEASE_EXPIRED", "任务执行租约已失效，需要创建新 attempt 重试", details, now, null);
            expired++;
        }
        return expired;
    }

    private AgentTask createInternal(String accountId, AgentTaskDtos.CreateTaskRequest request,
                                     String parentTaskId, int attemptNo) {
        Device target = devices.find(accountId, request.deviceId());
        AgentCapabilityRegistry.Definition definition = registry.require(
                request.capability(), request.capabilityVersion());
        validatePayload(definition, request.payload());
        if ("artifact.send".equals(definition.name())) {
            String destinationId = request.payload().path("targetDeviceId").asText("");
            if (destinationId.equals(request.deviceId())) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "制品发送目标不能是源设备自身");
            }
            Device destination = devices.find(accountId, destinationId);
            if ("WEB".equalsIgnoreCase(destination.getDeviceType())) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "WEB 设备不能接收制品文件");
            }
        }
        Instant now = Instant.now();
        if (!request.deadline().isAfter(now)) {
            throw invalid("DEADLINE_EXPIRED", "任务截止时间必须晚于当前时间");
        }
        if (request.deadline().isAfter(now.plus(maximumTimeout))) {
            throw invalid("DEADLINE_TOO_FAR", "任务截止时间超过服务端允许的最大范围");
        }
        String approval = request.approvalPolicy() == null || request.approvalPolicy().isBlank()
                ? definition.defaultApprovalPolicy() : request.approvalPolicy();
        if (approvalStrength(approval) < approvalStrength(definition.defaultApprovalPolicy())) {
            throw new AgentException(HttpStatus.FORBIDDEN, "APPROVAL_DOWNGRADE_FORBIDDEN",
                    "任务审批策略不能低于该能力的服务端安全基线");
        }
        if ("DENY".equals(approval)) {
            throw new AgentException(HttpStatus.FORBIDDEN, "TASK_DENIED", "任务审批策略明确拒绝执行");
        }
        Optional<AgentTask> duplicate = repository.findIdempotent(accountId, request.deviceId(),
                request.capability(), request.idempotencyKey());
        if (duplicate.isPresent()) {
            AgentTask previous = duplicate.get();
            if (!Objects.equals(previous.getCapabilityVersion(), request.capabilityVersion())
                    || !Objects.equals(previous.getPayload(), request.payload())) {
                throw conflict("IDEMPOTENCY_CONFLICT", "同一幂等键已用于不同任务内容");
            }
            return previous;
        }
        AgentTaskDtos.Actor actor = request.createdBy() == null
                ? new AgentTaskDtos.Actor("USER", accountId) : request.createdBy();
        if ("USER".equals(actor.type()) && !accountId.equals(actor.id())) {
            throw new AgentException(HttpStatus.FORBIDDEN, "ACTOR_MISMATCH", "用户任务发起者必须是当前账号");
        }
        AgentTask task = AgentTask.builder()
                .taskId(UUID.randomUUID().toString())
                .parentTaskId(parentTaskId)
                .attemptNo(attemptNo)
                .accountId(accountId)
                .deviceId(request.deviceId())
                .idempotencyKey(request.idempotencyKey())
                .traceId(traceId())
                .capability(request.capability())
                .capabilityVersion(request.capabilityVersion())
                .riskLevel(definition.riskLevel())
                .approvalPolicy(approval)
                .createdByType(actor.type())
                .createdById(actor.id())
                .state(AgentTaskState.CREATED)
                .payload(request.payload().deepCopy())
                .deadline(request.deadline())
                .createdAt(now)
                .updatedAt(now)
                .build();
        if (!repository.insertTask(task)) {
            return repository.findIdempotent(accountId, request.deviceId(), request.capability(),
                    request.idempotencyKey()).orElseThrow(() ->
                    conflict("IDEMPOTENCY_CONFLICT", "任务幂等写入发生冲突"));
        }
        append(task, "CREATED", AgentTaskState.CREATED, actor.type(), actor.id(),
                null, "任务已创建", object(), now, null);
        ObjectNode envelope = signer.sign(task, target);
        repository.updateEnvelopeAndState(task.getTaskId(), envelope, AgentTaskState.DISPATCHED, now);
        task.setEnvelope(envelope);
        task.setState(AgentTaskState.DISPATCHED);
        append(task, "DISPATCHED", AgentTaskState.DISPATCHED, "SYSTEM", "agent-broker",
                null, (target.isOnline() || connections.isOnline(accountId, target.getDeviceId()))
                        ? "任务已投递" : "目标离线，任务等待重连投递", object(), now, null);
        notify(target, "agent.task.offer", envelope, task.getTaskId());
        return get(accountId, task.getTaskId());
    }

    private void transition(AgentTask task, AgentTaskState next, JsonNode result,
                            String code, String message, List<AgentTaskState> expected) {
        int updated = repository.updateState(task.getTaskId(), next, result, code, message,
                Instant.now(), expected);
        if (updated != 1) throw conflict("TASK_STATE_CHANGED", "任务状态已被其他事件更新，请刷新后重试");
        task.setState(next);
    }

    private void acquireExecutionLease(AgentTask task, String leaseOwner) {
        String owner = emptyToNull(leaseOwner);
        if (owner == null || owner.length() > 128) {
            throw conflict("TASK_LEASE_REQUIRED", "任务进入 RUNNING 前必须提供有效 leaseOwner");
        }
        Instant now = Instant.now();
        Instant expiresAt = leaseExpiry(task, now);
        int updated = repository.acquireOrRenewLease(task.getTaskId(), owner, now, expiresAt,
                List.of(task.getState()));
        if (updated != 1) throw conflict("TASK_LEASE_HELD", "任务已由另一执行器持有有效租约");
        task.setLeaseOwner(owner);
        task.setLeaseExpiresAt(expiresAt);
    }

    private void requireExecutionLease(AgentTask task, String leaseOwner, Instant now) {
        if (task.getLeaseOwner() == null || !task.getLeaseOwner().equals(emptyToNull(leaseOwner))) {
            throw conflict("TASK_LEASE_OWNER_MISMATCH", "任务事件不属于当前租约执行器");
        }
        if (task.getLeaseExpiresAt() == null || !task.getLeaseExpiresAt().isAfter(now)) {
            throw conflict("TASK_LEASE_EXPIRED", "任务执行租约已经过期");
        }
    }

    private Instant leaseExpiry(AgentTask task, Instant now) {
        Instant requested = now.plus(leaseDuration);
        return requested.isAfter(task.getDeadline()) ? task.getDeadline() : requested;
    }

    private void append(AgentTask task, String type, AgentTaskState state,
                        String actorType, String actorId, String code, String message,
                        JsonNode data, Instant occurredAt, String suppliedEventId) {
        repository.insertEvent(AgentTaskEvent.builder()
                .eventId(suppliedEventId == null || suppliedEventId.isBlank()
                        ? UUID.randomUUID().toString() : suppliedEventId)
                .taskId(task.getTaskId())
                .sequence(repository.nextSequence(task.getTaskId()))
                .traceId(task.getTraceId())
                .eventType(type)
                .state(state)
                .actorType(actorType)
                .actorId(actorId)
                .code(code)
                .message(message)
                .data(data == null ? object() : data)
                .createdAt(occurredAt)
                .build());
    }

    private boolean allowed(AgentTaskState current, AgentTaskState next, String eventType) {
        if (current.terminal()) return current == next;
        if ("PROGRESS".equals(eventType)) return current == AgentTaskState.RUNNING && next == current;
        return switch (current) {
            case DISPATCHED -> EnumSet.of(AgentTaskState.RECEIVED, AgentTaskState.WAITING_APPROVAL,
                    AgentTaskState.ACCEPTED, AgentTaskState.RUNNING, AgentTaskState.SUCCEEDED,
                    AgentTaskState.FAILED, AgentTaskState.CANCELLED, AgentTaskState.TIMED_OUT,
                    AgentTaskState.REJECTED).contains(next);
            case RECEIVED -> EnumSet.of(AgentTaskState.WAITING_APPROVAL, AgentTaskState.ACCEPTED,
                    AgentTaskState.RUNNING, AgentTaskState.SUCCEEDED, AgentTaskState.FAILED,
                    AgentTaskState.CANCELLED, AgentTaskState.TIMED_OUT, AgentTaskState.REJECTED).contains(next);
            case WAITING_APPROVAL -> EnumSet.of(AgentTaskState.ACCEPTED, AgentTaskState.REJECTED,
                    AgentTaskState.CANCELLED, AgentTaskState.TIMED_OUT).contains(next);
            case ACCEPTED -> EnumSet.of(AgentTaskState.RUNNING, AgentTaskState.SUCCEEDED,
                    AgentTaskState.FAILED, AgentTaskState.CANCELLED, AgentTaskState.TIMED_OUT).contains(next);
            case RUNNING -> EnumSet.of(AgentTaskState.SUCCEEDED, AgentTaskState.FAILED,
                    AgentTaskState.CANCELLED, AgentTaskState.TIMED_OUT).contains(next);
            default -> false;
        };
    }

    private void notify(Device device, String action, JsonNode payload, String msgId) {
        String role = preferredRole(device.getUserId(), device.getDeviceId());
        if (connections.send(device.getUserId(), device.getDeviceId(), role,
                action, payload, msgId)) return;
        if (!AgentConnectionRegistry.SESSION_AGENT.equals(role)) return;
        if (device.getWebSocketSession() == null || !device.getWebSocketSession().isOpen()) return;
        try {
            ObjectNode message = object();
            message.put("action", action);
            message.put("timestamp", Instant.now().toString());
            message.put("msgId", msgId);
            message.set("payload", payload == null ? object() : payload);
            String serialized = json.writeValueAsString(message);
            synchronized (device.getWebSocketSession()) {
                if (device.getWebSocketSession().isOpen()) {
                    device.getWebSocketSession().sendMessage(new TextMessage(serialized));
                }
            }
        } catch (Exception ignored) {
            // DISPATCHED is durable. Reconnection calls dispatchPending and retries delivery.
        }
    }

    private String preferredRole(String accountId, String deviceId) {
        return repository.openAuthoritySession(accountId, deviceId)
                .filter(session -> "ACTIVE".equals(session.status()))
                .map(session -> switch (session.osExecutor()) {
                    case "SYSTEM_SERVICE" -> AgentConnectionRegistry.SYSTEM_SERVICE;
                    case "ADMIN_SESSION" -> AgentConnectionRegistry.ADMIN_SESSION;
                    default -> AgentConnectionRegistry.SESSION_AGENT;
                })
                .orElse(AgentConnectionRegistry.SESSION_AGENT);
    }

    private void validatePayload(AgentCapabilityRegistry.Definition definition, JsonNode payload) {
        if (payload == null || !payload.isObject()) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", "任务 payload 必须是 JSON 对象");
        }
        if ("task.echo".equals(definition.name())) {
            JsonNode message = payload.get("message");
            if (message == null || !message.isTextual() || message.textValue().length() > 4096) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "task.echo 需要不超过 4096 字符的 message");
            }
            return;
        }
        if ("app.install".equals(definition.name()) || "app.repair".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("packagePath", "expectedSha256", "requireValidSignature", "waitWarningMs"));
            requirePath(definition.name(), payload.get("packagePath"));
            JsonNode expectedSha256 = payload.get("expectedSha256");
            if (expectedSha256 == null || !expectedSha256.isTextual()
                    || !expectedSha256.textValue().matches("(?i)^[0-9a-f]{64}$")) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        definition.name() + " 必须提供 64 位 expectedSha256");
            }
            requireBooleanIfPresent(definition.name(), payload, "requireValidSignature");
            int waitWarningMs = payload.path("waitWarningMs").asInt(600_000);
            if (waitWarningMs < 30_000 || waitWarningMs > 3_600_000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        definition.name() + " 的 waitWarningMs 必须在 30000 到 3600000 之间");
            }
            return;
        }
        if ("app.uninstall".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("packageId", "waitWarningMs"));
            JsonNode packageId = payload.get("packageId");
            String value = packageId != null && packageId.isTextual() ? packageId.textValue() : "";
            boolean windowsProductCode = value.matches(
                    "(?i)^\\{[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\\}$");
            boolean debianPackageName = value.matches("^[a-z0-9][a-z0-9+.-]{0,127}$");
            if (!windowsProductCode && !debianPackageName) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "app.uninstall 的 packageId 必须是 MSI ProductCode 或 Debian 包名");
            }
            int waitWarningMs = payload.path("waitWarningMs").asInt(600_000);
            if (waitWarningMs < 30_000 || waitWarningMs > 3_600_000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "app.uninstall 的 waitWarningMs 必须在 30000 到 3600000 之间");
            }
            return;
        }
        if ("device.get_profile".equals(definition.name())) return;
        if ("terminal.execute".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("shell", "command", "workingDirectory",
                    "environment", "timeoutMs", "maxOutputBytes"));
            JsonNode command = payload.get("command");
            if (command == null || !command.isTextual() || command.textValue().isBlank()
                    || command.textValue().length() > 32768) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "terminal.execute 的 command 必须为 1 至 32768 字符");
            }
            String shell = payload.path("shell").asText("AUTO").toUpperCase(Locale.ROOT);
            if (!Set.of("AUTO", "POWERSHELL", "CMD", "BASH", "SH").contains(shell)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "terminal.execute 的 shell 不受支持");
            }
            validateProcessOptions(definition.name(), payload);
            return;
        }
        if ("process.list".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("name", "limit"));
            JsonNode name = payload.get("name");
            if (name != null && (!name.isTextual() || name.textValue().length() > 256)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "process.list 的 name 无效");
            }
            int limit = payload.path("limit").asInt(256);
            if (limit < 1 || limit > 1024) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "process.list 的 limit 必须在 1 到 1024 之间");
            }
            return;
        }
        if ("process.start".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("program", "arguments", "workingDirectory",
                    "environment", "timeoutMs", "maxOutputBytes", "waitForExit"));
            JsonNode program = payload.get("program");
            if (program == null || !program.isTextual() || program.textValue().isBlank()
                    || program.textValue().length() > 1024) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "process.start 的 program 必须为 1 至 1024 字符");
            }
            JsonNode arguments = payload.get("arguments");
            if (arguments != null) {
                if (!arguments.isArray() || arguments.size() > 256) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "process.start 的 arguments 最多包含 256 项");
                }
                for (JsonNode argument : arguments) {
                    if (!argument.isTextual() || argument.textValue().length() > 4096) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "process.start 的 argument 无效");
                    }
                }
            }
            JsonNode waitForExit = payload.get("waitForExit");
            if (waitForExit != null && !waitForExit.isBoolean()) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "process.start 的 waitForExit 必须是布尔值");
            }
            validateProcessOptions(definition.name(), payload);
            return;
        }
        if ("process.terminate".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("pid", "force"));
            JsonNode pid = payload.get("pid");
            if (pid == null || !pid.canConvertToLong() || pid.longValue() <= 0) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "process.terminate 需要正整数 pid");
            }
            JsonNode force = payload.get("force");
            if (force != null && !force.isBoolean()) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "process.terminate 的 force 必须是布尔值");
            }
            return;
        }
        if ("service.list".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("query", "state", "scope", "limit"));
            JsonNode query = payload.get("query");
            if (query != null && (!query.isTextual() || query.textValue().length() > 256)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "service.list 的 query 无效");
            }
            String state = payload.path("state").asText("ALL").toUpperCase(Locale.ROOT);
            if (!Set.of("ALL", "RUNNING", "STOPPED", "FAILED", "START_PENDING",
                    "STOP_PENDING", "PAUSED").contains(state)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "service.list 的 state 无效");
            }
            requireServiceScope(definition.name(), payload.get("scope"));
            int limit = payload.path("limit").asInt(256);
            if (limit < 1 || limit > 1024) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "service.list 的 limit 必须在 1 到 1024 之间");
            }
            return;
        }
        if ("service.control".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("name", "action", "scope", "waitTimeoutMs"));
            JsonNode name = payload.get("name");
            if (name == null || !name.isTextual() || name.textValue().isBlank()
                    || name.textValue().length() > 256
                    || name.textValue().chars().anyMatch(value -> value == 0 || value == '\r' || value == '\n')) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "service.control 的 name 无效");
            }
            String action = payload.path("action").asText("").toUpperCase(Locale.ROOT);
            if (!Set.of("START", "STOP", "RESTART").contains(action)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "service.control 的 action 无效");
            }
            requireServiceScope(definition.name(), payload.get("scope"));
            int waitTimeoutMs = payload.path("waitTimeoutMs").asInt(30_000);
            if (waitTimeoutMs < 1_000 || waitTimeoutMs > 60_000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "service.control 的 waitTimeoutMs 必须在 1000 到 60000 之间");
            }
            return;
        }
        if ("desktop.list_displays".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of());
            return;
        }
        if ("desktop.capture_display".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("displayId", "maxWidth"));
            JsonNode displayId = payload.get("displayId");
            if (displayId == null || !displayId.isTextual() || displayId.textValue().isBlank()
                    || displayId.textValue().length() > 128 || displayId.textValue().indexOf(0) >= 0) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "必须指定显示器列表返回的 displayId");
            }
            JsonNode maxWidth = payload.get("maxWidth");
            if (maxWidth != null && (!maxWidth.isNumber() || !maxWidth.canConvertToInt()
                    || maxWidth.decimalValue().stripTrailingZeros().scale() > 0
                    || maxWidth.intValue() < 320 || maxWidth.intValue() > 1280)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "截图宽度上限必须是 320 到 1280 的整数");
            }
            return;
        }
        if ("desktop.list_windows".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("query", "limit"));
            JsonNode query = payload.get("query");
            if (query != null && (!query.isTextual() || query.textValue().length() > 256
                    || query.textValue().indexOf(0) >= 0)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "窗口筛选文本必须是不超过 256 字符的字符串");
            }
            JsonNode limit = payload.get("limit");
            if (limit != null && (!limit.isNumber() || !limit.canConvertToInt()
                    || limit.decimalValue().stripTrailingZeros().scale() > 0
                    || limit.intValue() < 1 || limit.intValue() > 256)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "窗口数量上限必须是 1 到 256 的整数");
            }
            return;
        }
        if ("desktop.activate_window".equals(definition.name())
                || "desktop.set_window_state".equals(definition.name())
                || "desktop.click_window".equals(definition.name())
                || "desktop.type_text".equals(definition.name())
                || "desktop.press_key".equals(definition.name())
                || "desktop.mouse_action".equals(definition.name())
                || "ui.snapshot_tree".equals(definition.name())
                || "ui.find_controls".equals(definition.name())) {
            boolean changeState = "desktop.set_window_state".equals(definition.name());
            boolean click = "desktop.click_window".equals(definition.name());
            boolean typeText = "desktop.type_text".equals(definition.name());
            boolean pressKey = "desktop.press_key".equals(definition.name());
            boolean mouseAction = "desktop.mouse_action".equals(definition.name());
            boolean snapshotTree = "ui.snapshot_tree".equals(definition.name());
            boolean findControls = "ui.find_controls".equals(definition.name());
            rejectUnknownFields(definition.name(), payload,
                    changeState ? Set.of("windowId", "state")
                            : click ? Set.of("windowId", "x", "y")
                            : typeText ? Set.of("windowId", "text")
                            : mouseAction ? Set.of("windowId", "kind", "x", "y", "steps")
                            : snapshotTree ? Set.of("windowId", "maxDepth", "maxNodes")
                            : findControls ? Set.of("windowId", "name", "automationId", "controlType", "maxDepth", "maxNodes", "maxMatches")
                            : pressKey ? Set.of("windowId", "key") : Set.of("windowId"));
            JsonNode id = payload.get("windowId");
            if (id == null || !id.isTextual() || !id.textValue().matches(
                    "^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$")) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "必须使用最近窗口列表返回的 windowId");
            }
            if (changeState) {
                JsonNode state = payload.get("state");
                if (state == null || !state.isTextual()
                        || !Set.of("MINIMIZE", "MAXIMIZE", "RESTORE").contains(state.textValue())) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "窗口状态必须是 MINIMIZE、MAXIMIZE 或 RESTORE");
                }
            }
            if (snapshotTree || findControls) {
                for (String field : findControls ? Set.of("maxDepth", "maxNodes", "maxMatches")
                                                 : Set.of("maxDepth", "maxNodes")) {
                    JsonNode value = payload.get(field);
                    int minimum = "maxDepth".equals(field) ? 0 : 1;
                    int maximum = "maxDepth".equals(field) ? (findControls ? 8 : 3)
                            : "maxMatches".equals(field) ? 8 : (findControls ? 256 : 64);
                    if (value != null && (!value.isNumber() || !value.canConvertToInt()
                            || value.decimalValue().stripTrailingZeros().scale() > 0
                            || value.intValue() < minimum || value.intValue() > maximum)) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "UI 控件树的深度或节点数量超出允许范围");
                    }
                }
            }
            if (findControls) {
                JsonNode name = payload.get("name");
                JsonNode automationId = payload.get("automationId");
                if ((name == null || !name.isTextual() || name.textValue().isEmpty())
                        && (automationId == null || !automationId.isTextual() || automationId.textValue().isEmpty())) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "必须指定精确名称或 Automation ID");
                }
                for (String field : Set.of("name", "automationId")) {
                    JsonNode selector = payload.get(field);
                    if (selector != null && (!selector.isTextual() || selector.textValue().length() > 128
                            || selector.textValue().indexOf(0) >= 0)) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "控件名称或 Automation ID 无效");
                    }
                }
                JsonNode controlType = payload.get("controlType");
                if (controlType != null && (!controlType.isNumber() || !controlType.canConvertToInt()
                        || controlType.decimalValue().stripTrailingZeros().scale() > 0
                        || controlType.intValue() < 50000 || controlType.intValue() > 50200)) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "控件类型必须是有效的 UIA 类型整数");
                }
            }
            if (click || mouseAction) {
                for (String axis : Set.of("x", "y")) {
                    JsonNode value = payload.get(axis);
                    if (value == null || !value.isNumber() || !value.canConvertToInt()
                            || value.decimalValue().stripTrailingZeros().scale() > 0
                            || value.intValue() < 0 || value.intValue() > 16383) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "点击坐标必须是客户区内 0 到 16383 的整数");
                    }
                }
            }
            if (mouseAction) {
                JsonNode kind = payload.get("kind");
                if (kind == null || !kind.isTextual()
                        || !Set.of("MOVE", "DOUBLE_CLICK", "SCROLL").contains(kind.textValue())) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "鼠标动作必须是 MOVE、DOUBLE_CLICK 或 SCROLL");
                }
                JsonNode steps = payload.get("steps");
                if ("SCROLL".equals(kind.textValue())) {
                    if (steps == null || !steps.isNumber() || !steps.canConvertToInt()
                            || steps.decimalValue().stripTrailingZeros().scale() > 0
                            || steps.intValue() < -3 || steps.intValue() > 3 || steps.intValue() == 0) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "滚轮步数必须是 -3 到 3 的非零整数");
                    }
                } else if (steps != null) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "只有滚轮动作可以指定步数");
                }
            }
            if (typeText) {
                JsonNode value = payload.get("text");
                if (value == null || !value.isTextual() || value.textValue().isEmpty()
                        || value.textValue().length() > 256) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "输入文本必须是 1 到 256 个 UTF-16 字符");
                }
                String text = value.textValue();
                for (int i = 0; i < text.length(); i++) {
                    char unit = text.charAt(i);
                    if (Character.isISOControl(unit))
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "输入文本不允许控制字符、换行或制表符");
                    if (Character.isHighSurrogate(unit)) {
                        if (++i >= text.length() || !Character.isLowSurrogate(text.charAt(i)))
                            throw invalid("INVALID_CAPABILITY_PAYLOAD", "输入文本包含不完整的 Unicode 字符");
                    } else if (Character.isLowSurrogate(unit)) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "输入文本包含不完整的 Unicode 字符");
                    }
                }
            }
            if (pressKey) {
                JsonNode key = payload.get("key");
                if (key == null || !key.isTextual()
                        || !Set.of("ENTER", "TAB", "ESCAPE", "BACKSPACE", "DELETE",
                                   "UP", "DOWN", "LEFT", "RIGHT", "HOME", "END",
                                   "PAGE_UP", "PAGE_DOWN").contains(key.textValue())) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "按键不在受支持的有限键列表中");
                }
            }
            return;
        }
        if ("desktop.open".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("targetType", "target", "application", "arguments", "workingDirectory"));
            String targetType = payload.path("targetType").asText("").toUpperCase(Locale.ROOT);
            if (!Set.of("FILE", "DIRECTORY", "URL").contains(targetType)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "desktop.open 的 targetType 无效");
            }
            JsonNode target = payload.get("target");
            if (target == null || !target.isTextual() || target.textValue().isBlank()
                    || target.textValue().length() > 2048
                    || containsControlSeparator(target.textValue())) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "desktop.open 的 target 无效");
            }
            JsonNode application = payload.get("application");
            if (application != null && (!application.isTextual() || application.textValue().isBlank()
                    || application.textValue().length() > 1024
                    || containsControlSeparator(application.textValue()))) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "desktop.open 的 application 无效");
            }
            JsonNode arguments = payload.get("arguments");
            if (arguments != null) {
                if (application == null || !arguments.isArray() || arguments.size() > 128) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD",
                            "desktop.open 的 arguments 需要 application 且最多 128 项");
                }
                for (JsonNode argument : arguments) {
                    if (!argument.isTextual() || argument.textValue().length() > 4096
                            || argument.textValue().indexOf(0) >= 0) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "desktop.open 的 argument 无效");
                    }
                }
            }
            JsonNode workingDirectory = payload.get("workingDirectory");
            if (workingDirectory != null) {
                if (application == null) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD",
                            "desktop.open 的 workingDirectory 需要 application");
                }
                requirePath(definition.name(), workingDirectory);
            }
            return;
        }
        if ("build.environment.snapshot".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("workingDirectory", "tools", "probeTimeoutMs"));
            JsonNode workingDirectory = payload.get("workingDirectory");
            if (workingDirectory != null) requirePath(definition.name(), workingDirectory);
            JsonNode tools = payload.get("tools");
            Set<String> supported = Set.of("GIT", "CMAKE", "NINJA", "MAKE", "MSBUILD",
                    "DOTNET", "JAVA", "JAVAC", "NODE", "NPM", "PYTHON", "CARGO",
                    "RUSTC", "GO", "MAVEN", "GRADLE", "QMAKE");
            if (tools != null) {
                if (!tools.isArray() || tools.size() > 32) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD",
                            "build.environment.snapshot 的 tools 最多包含 32 项");
                }
                Set<String> seen = new java.util.HashSet<>();
                for (JsonNode tool : tools) {
                    String value = tool.isTextual() ? tool.textValue().toUpperCase(Locale.ROOT) : "";
                    if (!supported.contains(value) || !seen.add(value)) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD",
                                "build.environment.snapshot 包含未知或重复工具");
                    }
                }
            }
            int probeTimeoutMs = payload.path("probeTimeoutMs").asInt(3000);
            if (probeTimeoutMs < 500 || probeTimeoutMs > 5000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "build.environment.snapshot 的 probeTimeoutMs 必须在 500 到 5000 之间");
            }
            return;
        }
        if ("build.execute".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("buildSystem", "program",
                    "arguments", "workingDirectory", "environment", "timeoutMs", "maxOutputBytes"));
            String buildSystem = payload.path("buildSystem").asText("").toUpperCase(Locale.ROOT);
            if (!Set.of("CMAKE", "NINJA", "MAKE", "MSBUILD", "DOTNET", "MAVEN", "GRADLE",
                    "NPM", "CARGO", "GO", "QMAKE", "CUSTOM").contains(buildSystem)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "build.execute 的 buildSystem 无效");
            }
            JsonNode program = payload.get("program");
            if ("CUSTOM".equals(buildSystem)) {
                if (program == null || !program.isTextual() || program.textValue().isBlank()
                        || program.textValue().length() > 1024 || containsControlSeparator(program.textValue())) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "CUSTOM 构建需要有效的 program");
                }
            } else if (program != null) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "预置构建系统不允许覆盖 program");
            }
            requirePath(definition.name(), payload.get("workingDirectory"));
            JsonNode arguments = payload.get("arguments");
            if (arguments != null) {
                if (!arguments.isArray() || arguments.size() > 256) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "build.execute 的 arguments 最多包含 256 项");
                }
                for (JsonNode argument : arguments) {
                    if (!argument.isTextual() || argument.textValue().length() > 4096
                            || argument.textValue().indexOf(0) >= 0) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "build.execute 的 argument 无效");
                    }
                }
            }
            validateBuildOptions(payload);
            return;
        }
        if ("artifact.manifest".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("rootDirectory", "paths",
                    "includeSignature", "requireValidSignature", "maximumTotalBytes"));
            requirePath(definition.name(), payload.get("rootDirectory"));
            JsonNode paths = payload.get("paths");
            if (paths == null || !paths.isArray() || paths.isEmpty() || paths.size() > 256) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "artifact.manifest 的 paths 必须包含 1 至 256 个相对路径");
            }
            Set<String> seen = new java.util.HashSet<>();
            for (JsonNode path : paths) {
                if (!path.isTextual() || !validArtifactRelativePath(path.textValue())
                        || !seen.add(path.textValue().replace('\\', '/'))) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD",
                            "artifact.manifest 包含非法或重复相对路径");
                }
            }
            requireBooleanIfPresent(definition.name(), payload, "includeSignature");
            requireBooleanIfPresent(definition.name(), payload, "requireValidSignature");
            if (payload.path("requireValidSignature").asBoolean(false)
                    && !payload.path("includeSignature").asBoolean(true)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "要求有效签名时不能关闭签名验证");
            }
            JsonNode maximumTotalBytes = payload.get("maximumTotalBytes");
            long maximum = maximumTotalBytes == null ? 100L * 1024 * 1024 * 1024
                    : maximumTotalBytes.canConvertToLong() ? maximumTotalBytes.longValue() : -1;
            if (maximum < 1 || maximum > 1024L * 1024 * 1024 * 1024) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "artifact.manifest 的 maximumTotalBytes 必须在 1 到 1099511627776 之间");
            }
            return;
        }
        if ("artifact.send".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("rootDirectory", "paths",
                    "targetDeviceId", "destinationPath", "expectedManifestSha256",
                    "includeSignature", "requireValidSignature", "maximumTotalBytes"));
            requirePath(definition.name(), payload.get("rootDirectory"));
            JsonNode paths = payload.get("paths");
            if (paths == null || !paths.isArray() || paths.isEmpty() || paths.size() > 64) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "artifact.send 的 paths 必须包含 1 至 64 个相对路径");
            }
            Set<String> seen = new java.util.HashSet<>();
            for (JsonNode path : paths) {
                if (!path.isTextual() || !validArtifactRelativePath(path.textValue())
                        || !seen.add(path.textValue().replace('\\', '/'))) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD",
                            "artifact.send 包含非法或重复相对路径");
                }
            }
            JsonNode targetDeviceId = payload.get("targetDeviceId");
            if (targetDeviceId == null || !targetDeviceId.isTextual()
                    || targetDeviceId.textValue().isBlank() || targetDeviceId.textValue().length() > 128) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "artifact.send 的 targetDeviceId 无效");
            }
            JsonNode destinationPath = payload.get("destinationPath");
            if (destinationPath == null || !destinationPath.isTextual()
                    || !validTransferDestinationPath(destinationPath.textValue())) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "artifact.send 的 destinationPath 无效");
            }
            requireSha256IfPresent(definition.name(), payload.get("expectedManifestSha256"));
            requireBooleanIfPresent(definition.name(), payload, "includeSignature");
            requireBooleanIfPresent(definition.name(), payload, "requireValidSignature");
            if (payload.path("requireValidSignature").asBoolean(false)
                    && !payload.path("includeSignature").asBoolean(true)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "要求有效签名时不能关闭签名验证");
            }
            JsonNode maximumTotalBytes = payload.get("maximumTotalBytes");
            long maximum = maximumTotalBytes == null ? 100L * 1024 * 1024 * 1024
                    : maximumTotalBytes.canConvertToLong() ? maximumTotalBytes.longValue() : -1;
            if (maximum < 1 || maximum > 1024L * 1024 * 1024 * 1024) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "artifact.send 的 maximumTotalBytes 必须在 1 到 1099511627776 之间");
            }
            return;
        }
        if ("workspace.authorize".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("path", "label"));
            requirePath(definition.name(), payload.get("path"));
            JsonNode label = payload.get("label");
            if (label != null && (!label.isTextual() || label.textValue().length() > 128)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "workspace.authorize 的 label 无效");
            }
            return;
        }
        if ("workspace.revoke".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("path"));
            requirePath(definition.name(), payload.get("path"));
            return;
        }
        if ("workspace.list".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of());
            return;
        }
        if ("workspace.lock.acquire".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("paths", "ttlSeconds"));
            JsonNode paths = payload.get("paths");
            if (paths == null || !paths.isArray() || paths.isEmpty() || paths.size() > 16) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "workspace.lock.acquire 的 paths 必须包含 1 至 16 个工作区根目录");
            }
            for (JsonNode path : paths) requirePath(definition.name(), path);
            int ttlSeconds = payload.path("ttlSeconds").asInt(300);
            if (ttlSeconds < 30 || ttlSeconds > 3600) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "workspace.lock.acquire 的 ttlSeconds 必须在 30 到 3600 之间");
            }
            return;
        }
        if ("workspace.lock.release".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("lockId"));
            requireWorkspaceLockId(definition.name(), payload.get("lockId"), true);
            return;
        }
        if ("workspace.lock.list".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of());
            return;
        }
        if ("file.list".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("path", "maxEntries"));
            requirePath(definition.name(), payload.get("path"));
            int maxEntries = payload.path("maxEntries").asInt(500);
            if (maxEntries < 1 || maxEntries > 2000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.list 的 maxEntries 必须在 1 到 2000 之间");
            }
            return;
        }
        if ("file.read".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("path", "encoding", "maxBytes"));
            requirePath(definition.name(), payload.get("path"));
            String encoding = payload.path("encoding").asText("AUTO").toUpperCase(Locale.ROOT);
            if (!Set.of("AUTO", "TEXT", "BASE64").contains(encoding)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.read 的 encoding 不受支持");
            }
            int maxBytes = payload.path("maxBytes").asInt(1024 * 1024);
            if (maxBytes < 1 || maxBytes > 1024 * 1024) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.read 的 maxBytes 必须在 1 到 1048576 之间");
            }
            return;
        }
        if ("file.hash".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("path", "algorithm"));
            requirePath(definition.name(), payload.get("path"));
            if (!"SHA256".equals(payload.path("algorithm").asText("SHA256").toUpperCase(Locale.ROOT))) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.hash 当前仅支持 SHA256");
            }
            return;
        }
        if ("file.search".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("root", "query", "mode",
                    "recursive", "maxResults", "maxFiles", "maxDepth"));
            requirePath(definition.name(), payload.get("root"));
            JsonNode query = payload.get("query");
            if (query == null || !query.isTextual() || query.textValue().isBlank()
                    || query.textValue().length() > 256) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.search 的 query 必须为 1 至 256 字符");
            }
            String mode = payload.path("mode").asText("BOTH").toUpperCase(Locale.ROOT);
            if (!Set.of("NAME", "CONTENT", "BOTH").contains(mode)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.search 的 mode 不受支持");
            }
            JsonNode recursive = payload.get("recursive");
            if (recursive != null && !recursive.isBoolean()) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.search 的 recursive 必须是布尔值");
            }
            int maxResults = payload.path("maxResults").asInt(200);
            int maxFiles = payload.path("maxFiles").asInt(2000);
            int maxDepth = payload.path("maxDepth").asInt(16);
            if (maxResults < 1 || maxResults > 500 || maxFiles < 1 || maxFiles > 5000
                    || maxDepth < 0 || maxDepth > 32) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.search 的扫描上限超出允许范围");
            }
            return;
        }
        if ("file.write".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("path", "content", "encoding",
                    "overwrite", "expectedSha256", "workspaceLockId"));
            requirePath(definition.name(), payload.get("path"));
            JsonNode content = payload.get("content");
            if (content == null || !content.isTextual() || content.textValue().length() > 6_000_000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.write 的 content 缺失或超过传输上限");
            }
            String encoding = payload.path("encoding").asText("TEXT").toUpperCase(Locale.ROOT);
            if (!Set.of("TEXT", "BASE64").contains(encoding)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.write 的 encoding 不受支持");
            }
            requireBooleanIfPresent(definition.name(), payload, "overwrite");
            requireSha256IfPresent(definition.name(), payload.get("expectedSha256"));
            requireWorkspaceLockId(definition.name(), payload.get("workspaceLockId"), false);
            return;
        }
        if ("file.apply_patch".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("path", "patch",
                    "expectedSha256", "finalNewline", "workspaceLockId"));
            requirePath(definition.name(), payload.get("path"));
            JsonNode patch = payload.get("patch");
            if (patch == null || !patch.isTextual() || patch.textValue().isBlank()
                    || patch.textValue().length() > 2_000_000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.apply_patch 的 patch 必须为 1 至 2000000 字符");
            }
            JsonNode expected = payload.get("expectedSha256");
            if (expected == null) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "file.apply_patch 必须提供 expectedSha256");
            }
            requireSha256IfPresent(definition.name(), expected);
            requireBooleanIfPresent(definition.name(), payload, "finalNewline");
            requireWorkspaceLockId(definition.name(), payload.get("workspaceLockId"), false);
            return;
        }
        if ("file.mkdir".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("path", "workspaceLockId"));
            requirePath(definition.name(), payload.get("path"));
            requireWorkspaceLockId(definition.name(), payload.get("workspaceLockId"), false);
            return;
        }
        if ("file.copy".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("source", "destination",
                    "overwrite", "expectedDestinationSha256", "workspaceLockId"));
            requirePath(definition.name(), payload.get("source"));
            requirePath(definition.name(), payload.get("destination"));
            requireBooleanIfPresent(definition.name(), payload, "overwrite");
            requireSha256IfPresent(definition.name(), payload.get("expectedDestinationSha256"));
            requireWorkspaceLockId(definition.name(), payload.get("workspaceLockId"), false);
            return;
        }
        if ("file.move".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("source", "destination", "workspaceLockId"));
            requirePath(definition.name(), payload.get("source"));
            requirePath(definition.name(), payload.get("destination"));
            requireWorkspaceLockId(definition.name(), payload.get("workspaceLockId"), false);
            return;
        }
        if ("file.delete".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("path", "recursive", "workspaceLockId"));
            requirePath(definition.name(), payload.get("path"));
            requireBooleanIfPresent(definition.name(), payload, "recursive");
            requireWorkspaceLockId(definition.name(), payload.get("workspaceLockId"), false);
            return;
        }
        if ("git.status".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("repository", "includeUntracked", "maxEntries"));
            requirePath(definition.name(), payload.get("repository"));
            requireBooleanIfPresent(definition.name(), payload, "includeUntracked");
            int maxEntries = payload.path("maxEntries").asInt(500);
            if (maxEntries < 1 || maxEntries > 2000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD",
                        "git.status 的 maxEntries 必须在 1 到 2000 之间");
            }
            return;
        }
        if ("git.diff".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("repository", "staged", "paths", "contextLines", "maxOutputBytes"));
            requirePath(definition.name(), payload.get("repository"));
            requireBooleanIfPresent(definition.name(), payload, "staged");
            JsonNode paths = payload.get("paths");
            if (paths != null) {
                if (!paths.isArray() || paths.size() > 128) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.diff 的 paths 最多包含 128 项");
                }
                for (JsonNode path : paths) {
                    if (!path.isTextual() || path.textValue().isEmpty()
                            || path.textValue().length() > 1024) {
                        throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.diff 的 pathspec 无效");
                    }
                }
            }
            int contextLines = payload.path("contextLines").asInt(3);
            int maxOutputBytes = payload.path("maxOutputBytes").asInt(1024 * 1024);
            if (contextLines < 0 || contextLines > 20
                    || maxOutputBytes < 4096 || maxOutputBytes > 4 * 1024 * 1024) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.diff 的输出边界无效");
            }
            return;
        }
        if ("git.log".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload, Set.of("repository", "ref", "maxCount"));
            requirePath(definition.name(), payload.get("repository"));
            JsonNode ref = payload.get("ref");
            if (ref != null && (!ref.isTextual() || ref.textValue().isBlank()
                    || ref.textValue().length() > 256 || ref.textValue().startsWith("-"))) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.log 的 ref 无效");
            }
            int maxCount = payload.path("maxCount").asInt(20);
            if (maxCount < 1 || maxCount > 100) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.log 的 maxCount 必须在 1 到 100 之间");
            }
            return;
        }
        if ("git.branch.create".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("repository", "branch", "expectedHead", "workspaceLockId"));
            requirePath(definition.name(), payload.get("repository"));
            JsonNode branch = payload.get("branch");
            if (branch == null || !branch.isTextual() || !validGitBranchName(branch.textValue())) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.branch.create 的 branch 无效");
            }
            requireGitObjectId(definition.name(), payload.get("expectedHead"));
            requireWorkspaceLockId(definition.name(), payload.get("workspaceLockId"), true);
            return;
        }
        if ("git.commit".equals(definition.name())) {
            rejectUnknownFields(definition.name(), payload,
                    Set.of("repository", "message", "paths", "expectedHead", "workspaceLockId"));
            requirePath(definition.name(), payload.get("repository"));
            JsonNode message = payload.get("message");
            if (message == null || !message.isTextual() || message.textValue().isBlank()
                    || message.textValue().length() > 10_000) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.commit 的 message 必须为 1 至 10000 字符");
            }
            JsonNode paths = payload.get("paths");
            if (paths == null || !paths.isArray() || paths.isEmpty() || paths.size() > 128) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.commit 的 paths 必须包含 1 至 128 项");
            }
            for (JsonNode path : paths) {
                if (!path.isTextual() || !validGitRelativePath(path.textValue())) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", "git.commit 只接受仓库内明确相对路径");
                }
            }
            requireGitObjectId(definition.name(), payload.get("expectedHead"));
            requireWorkspaceLockId(definition.name(), payload.get("workspaceLockId"), true);
        }
    }

    private void requireBooleanIfPresent(String capability, JsonNode payload, String field) {
        JsonNode value = payload.get(field);
        if (value != null && !value.isBoolean()) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的 " + field + " 必须是布尔值");
        }
    }

    private void requireServiceScope(String capability, JsonNode value) {
        if (value == null) return;
        if (!value.isTextual() || !Set.of("SYSTEM", "USER")
                .contains(value.textValue().toUpperCase(Locale.ROOT))) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的 scope 必须是 SYSTEM 或 USER");
        }
    }

    private boolean containsControlSeparator(String value) {
        return value.chars().anyMatch(character -> character == 0 || character == '\r' || character == '\n');
    }

    private void requireSha256IfPresent(String capability, JsonNode value) {
        if (value != null && (!value.isTextual() || !value.textValue().matches("(?i)[0-9a-f]{64}"))) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的 SHA-256 条件格式无效");
        }
    }

    private void requireWorkspaceLockId(String capability, JsonNode value, boolean required) {
        if (value == null) {
            if (required) throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 需要 lockId");
            return;
        }
        if (!value.isTextual() || !value.textValue().matches(
                "(?i)[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}")) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的工作区锁 ID 无效");
        }
    }

    private void requireGitObjectId(String capability, JsonNode value) {
        if (value == null || !value.isTextual()
                || !value.textValue().matches("(?i)([0-9a-f]{40}|[0-9a-f]{64})")) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的 expectedHead 无效");
        }
    }

    private boolean validGitBranchName(String value) {
        return value.matches("[A-Za-z0-9][A-Za-z0-9._/-]{0,127}")
                && !value.contains("..") && !value.contains("//") && !value.contains("@{")
                && !value.endsWith("/") && !value.endsWith(".") && !value.endsWith(".lock");
    }

    private boolean validGitRelativePath(String value) {
        if (value.isBlank() || value.length() > 1024 || value.startsWith(":")
                || value.startsWith("/") || value.startsWith("\\")
                || value.matches("^[A-Za-z]:[\\\\/].*")) return false;
        String normalized = value.replace('\\', '/');
        for (String part : normalized.split("/")) if ("..".equals(part)) return false;
        return true;
    }

    private boolean validArtifactRelativePath(String value) {
        if (value.isBlank() || value.length() > 1024 || value.startsWith(":")
                || value.startsWith("/") || value.startsWith("\\")
                || value.matches("^[A-Za-z]:[\\\\/].*")) return false;
        String normalized = value.replace('\\', '/');
        for (String part : normalized.split("/", -1)) if ("..".equals(part)) return false;
        return true;
    }

    private boolean validTransferDestinationPath(String value) {
        if (!validArtifactRelativePath(value) || value.indexOf('\0') >= 0
                || value.indexOf('\r') >= 0 || value.indexOf('\n') >= 0) return false;
        String normalized = value.replace('\\', '/');
        if (normalized.endsWith("/") || normalized.contains("//")) return false;
        for (String part : normalized.split("/", -1)) {
            if (part.isEmpty() || ".".equals(part) || "..".equals(part)) return false;
        }
        return true;
    }

    private void requirePath(String capability, JsonNode path) {
        if (path == null || !path.isTextual() || path.textValue().isBlank()
                || path.textValue().length() > 2048) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 需要 1 至 2048 字符的路径");
        }
    }

    private void rejectUnknownFields(String capability, JsonNode payload, Set<String> allowedFields) {
        payload.fieldNames().forEachRemaining(name -> {
            if (!allowedFields.contains(name)) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 包含未知字段：" + name);
            }
        });
    }

    private void validateProcessOptions(String capability, JsonNode payload) {
        JsonNode workingDirectory = payload.get("workingDirectory");
        if (workingDirectory != null && (!workingDirectory.isTextual()
                || workingDirectory.textValue().length() > 1024)) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的 workingDirectory 无效");
        }
        int timeoutMs = payload.path("timeoutMs").asInt(60000);
        if (timeoutMs < 1000 || timeoutMs > 600000) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的 timeoutMs 必须在 1000 到 600000 之间");
        }
        int maxOutputBytes = payload.path("maxOutputBytes").asInt(1024 * 1024);
        if (maxOutputBytes < 4096 || maxOutputBytes > 4 * 1024 * 1024) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的 maxOutputBytes 必须在 4096 到 4194304 之间");
        }
        JsonNode environment = payload.get("environment");
        if (environment != null) {
            if (!environment.isObject() || environment.size() > 64) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的 environment 最多包含 64 个变量");
            }
            environment.fields().forEachRemaining(entry -> {
                if (entry.getKey().isBlank() || entry.getKey().length() > 256
                        || !entry.getValue().isTextual() || entry.getValue().textValue().length() > 4096) {
                    throw invalid("INVALID_CAPABILITY_PAYLOAD", capability + " 的环境变量无效");
                }
            });
        }
    }

    private void validateBuildOptions(JsonNode payload) {
        int timeoutMs = payload.path("timeoutMs").asInt(600_000);
        if (timeoutMs < 1000 || timeoutMs > 3_600_000) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD",
                    "build.execute 的 timeoutMs 必须在 1000 到 3600000 之间");
        }
        int maxOutputBytes = payload.path("maxOutputBytes").asInt(1024 * 1024);
        if (maxOutputBytes < 4096 || maxOutputBytes > 4 * 1024 * 1024) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD",
                    "build.execute 的 maxOutputBytes 必须在 4096 到 4194304 之间");
        }
        JsonNode environment = payload.get("environment");
        if (environment == null) return;
        if (!environment.isObject() || environment.size() > 64) {
            throw invalid("INVALID_CAPABILITY_PAYLOAD",
                    "build.execute 的 environment 最多包含 64 个变量");
        }
        environment.fields().forEachRemaining(entry -> {
            if (!entry.getKey().matches("[A-Za-z_][A-Za-z0-9_]{0,127}")
                    || !entry.getValue().isTextual()
                    || entry.getValue().textValue().length() > 4096
                    || entry.getValue().textValue().indexOf(0) >= 0) {
                throw invalid("INVALID_CAPABILITY_PAYLOAD", "build.execute 的环境变量无效");
            }
        });
    }

    private int approvalStrength(String approval) {
        return switch (approval) {
            case "AUTO" -> 0;
            case "ASK_ONCE" -> 1;
            case "ASK_EVERY_TIME" -> 2;
            case "DENY" -> 3;
            default -> throw invalid("INVALID_APPROVAL_POLICY", "未知任务审批策略");
        };
    }

    private ObjectNode object() { return json.createObjectNode(); }
    private String traceId() { return UUID.randomUUID().toString().replace("-", ""); }
    private String emptyToNull(String value) { return value == null || value.isBlank() ? null : value; }
    private AgentException notFound() { return new AgentException(HttpStatus.NOT_FOUND, "TASK_NOT_FOUND", "任务不存在"); }
    private AgentException invalid(String code, String message) { return new AgentException(HttpStatus.BAD_REQUEST, code, message); }
    private AgentException conflict(String code, String message) { return new AgentException(HttpStatus.CONFLICT, code, message); }
}
