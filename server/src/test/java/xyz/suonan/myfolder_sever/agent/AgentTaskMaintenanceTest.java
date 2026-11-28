package xyz.suonan.myfolder_sever.agent;

import com.fasterxml.jackson.databind.ObjectMapper;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.extension.ExtendWith;
import org.mockito.ArgumentCaptor;
import org.mockito.Mock;
import org.mockito.junit.jupiter.MockitoExtension;
import xyz.suonan.myfolder_sever.MyObject.Device.Device;
import xyz.suonan.myfolder_sever.agent.model.AgentTask;
import xyz.suonan.myfolder_sever.agent.model.AgentTaskEvent;
import xyz.suonan.myfolder_sever.agent.model.AgentTaskState;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import xyz.suonan.myfolder_sever.agent.api.AgentTaskDtos;
import xyz.suonan.myfolder_sever.agent.service.AgentTaskService;
import xyz.suonan.myfolder_sever.agent.service.AgentConnectionRegistry;
import xyz.suonan.myfolder_sever.agent.service.AgentCapabilityRegistry;
import xyz.suonan.myfolder_sever.agent.store.AgentControlRepository;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

import java.time.Duration;
import java.time.Instant;
import java.util.List;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.mockito.ArgumentMatchers.*;
import static org.mockito.Mockito.*;

@ExtendWith(MockitoExtension.class)
class AgentTaskMaintenanceTest {
    @Mock private AgentControlRepository repository;
    @Mock private DeviceService devices;
    @Mock private AgentConnectionRegistry connections;
    private AgentTaskService service;

    @BeforeEach
    void setUp() {
        service = new AgentTaskService(repository, new AgentCapabilityRegistry(), null, devices, connections,
                new ObjectMapper(), Duration.ofHours(24), Duration.ofSeconds(30));
    }

    @Test
    void expiresDueActiveTaskExactlyOnceAndAppendsTerminalEvent() {
        AgentTask task = AgentTask.builder()
                .taskId("task-expired")
                .accountId("alice")
                .deviceId("device-1")
                .traceId("trace-expired")
                .state(AgentTaskState.WAITING_APPROVAL)
                .deadline(Instant.now().minusSeconds(1))
                .build();
        when(repository.expiredActiveTasks(any(Instant.class), eq(500))).thenReturn(List.of(task));
        when(repository.updateState(eq("task-expired"), eq(AgentTaskState.TIMED_OUT), isNull(),
                eq("DEADLINE_EXPIRED"), anyString(), any(Instant.class), anyList())).thenReturn(1);
        when(repository.nextSequence("task-expired")).thenReturn(4L);
        when(devices.find("alice", "device-1")).thenReturn(new Device());

        assertEquals(1, service.expireDueTasks());

        ArgumentCaptor<AgentTaskEvent> event = ArgumentCaptor.forClass(AgentTaskEvent.class);
        verify(repository).insertEvent(event.capture());
        assertEquals(AgentTaskState.TIMED_OUT, event.getValue().getState());
        assertEquals("DEADLINE_EXPIRED", event.getValue().getCode());
        assertEquals(4L, event.getValue().getSequence());
    }

    @Test
    void skipsEventWhenAnotherInstanceAlreadyCompletedTask() {
        AgentTask task = AgentTask.builder()
                .taskId("task-raced")
                .accountId("alice")
                .deviceId("device-1")
                .state(AgentTaskState.RUNNING)
                .deadline(Instant.now().minusSeconds(1))
                .build();
        when(repository.expiredActiveTasks(any(Instant.class), eq(500))).thenReturn(List.of(task));
        when(repository.updateState(eq("task-raced"), eq(AgentTaskState.TIMED_OUT), isNull(),
                eq("DEADLINE_EXPIRED"), anyString(), any(Instant.class), anyList())).thenReturn(0);

        assertEquals(0, service.expireDueTasks());
        verify(repository, never()).insertEvent(any());
        verifyNoInteractions(devices);
    }

    @Test
    void runningEventAcquiresLeaseAndStaleWorkerCannotFinishTask() {
        Instant deadline = Instant.now().plusSeconds(300);
        AgentTask accepted = AgentTask.builder()
                .taskId("task-leased")
                .accountId("alice")
                .deviceId("device-1")
                .traceId("trace-leased")
                .state(AgentTaskState.ACCEPTED)
                .deadline(deadline)
                .build();
        when(repository.findForDevice("alice", "device-1", "task-leased"))
                .thenReturn(java.util.Optional.of(accepted));
        when(repository.acquireOrRenewLease(eq("task-leased"), eq("worker-a"),
                any(Instant.class), any(Instant.class), eq(List.of(AgentTaskState.ACCEPTED))))
                .thenReturn(1);
        when(repository.updateState(eq("task-leased"), eq(AgentTaskState.RUNNING), isNull(),
                isNull(), isNull(), any(Instant.class), eq(List.of(AgentTaskState.ACCEPTED))))
                .thenReturn(1);
        when(repository.nextSequence("task-leased")).thenReturn(2L);

        service.deviceEvent("alice", "device-1", "token",
                new AgentTaskDtos.DeviceTaskEvent(2, "task-leased", "event-running",
                        "RUNNING", "RUNNING", "worker-a", Instant.now(), null, null,
                        new ObjectMapper().createObjectNode(), List.of()));

        verify(repository).acquireOrRenewLease(eq("task-leased"), eq("worker-a"),
                any(Instant.class), any(Instant.class), eq(List.of(AgentTaskState.ACCEPTED)));

        AgentTask running = accepted.toBuilder()
                .state(AgentTaskState.RUNNING)
                .leaseOwner("worker-a")
                .leaseExpiresAt(Instant.now().plusSeconds(20))
                .build();
        when(repository.findForDevice("alice", "device-1", "task-leased"))
                .thenReturn(java.util.Optional.of(running));

        AgentException error = assertThrows(AgentException.class, () -> service.deviceEvent(
                "alice", "device-1", "token",
                new AgentTaskDtos.DeviceTaskEvent(2, "task-leased", "event-stale",
                        "SUCCEEDED", "SUCCEEDED", "worker-b", Instant.now(), "OK", "done",
                        new ObjectMapper().createObjectNode(), List.of())));
        assertEquals("TASK_LEASE_OWNER_MISMATCH", error.getCode());
    }

    @Test
    void expiredLeaseFailsTaskOnceAndRequiresNewAttempt() {
        AgentTask task = AgentTask.builder()
                .taskId("task-lost")
                .accountId("alice")
                .deviceId("device-1")
                .traceId("trace-lost")
                .state(AgentTaskState.RUNNING)
                .deadline(Instant.now().plusSeconds(60))
                .leaseOwner("worker-gone")
                .leaseExpiresAt(Instant.now().minusSeconds(1))
                .build();
        when(repository.expiredLeasedTasks(any(Instant.class), eq(500))).thenReturn(List.of(task));
        when(repository.failExpiredLease(eq("task-lost"), eq("worker-gone"), any(Instant.class)))
                .thenReturn(1);
        when(repository.nextSequence("task-lost")).thenReturn(5L);

        assertEquals(1, service.expireLostLeases());

        ArgumentCaptor<AgentTaskEvent> event = ArgumentCaptor.forClass(AgentTaskEvent.class);
        verify(repository).insertEvent(event.capture());
        assertEquals("LEASE_EXPIRED", event.getValue().getEventType());
        assertEquals(AgentTaskState.FAILED, event.getValue().getState());
        assertEquals("worker-gone", event.getValue().getData().path("expiredLeaseOwner").asText());
        assertEquals("CREATE_NEW_ATTEMPT", event.getValue().getData().path("recovery").asText());
    }

    @Test
    void terminalTaskCannotDowngradeApprovalToAuto() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "terminal-auto", "terminal.execute", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("command", "whoami").put("timeoutMs", 10000)
                        .put("maxOutputBytes", 65536));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void terminalTaskRejectsInvalidPayloadBeforePersistence() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "terminal-invalid", "terminal.execute", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("command", " ").put("timeoutMs", 10000)
                        .put("maxOutputBytes", 65536));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void processStartRejectsUnstructuredArguments() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "process-invalid", "process.start", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("program", "git").put("arguments", "--version"));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void processTerminateRejectsProtectedPidShape() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "process-terminate-invalid", "process.terminate", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("pid", 0).put("force", true));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void workspaceAuthorizationCannotDowngradeApprovalAndRequiresPath() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest downgraded = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "workspace-auto", "workspace.authorize", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("path", "/tmp/project"));

        AgentException approvalError = assertThrows(AgentException.class,
                () -> service.create("alice", downgraded));
        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", approvalError.getCode());

        AgentTaskDtos.CreateTaskRequest missingPath = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "workspace-empty", "workspace.authorize", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode());
        AgentException payloadError = assertThrows(AgentException.class,
                () -> service.create("alice", missingPath));
        assertEquals("INVALID_CAPABILITY_PAYLOAD", payloadError.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void fileReadRejectsOversizedResponseBeforePersistence() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "file-read-large", "file.read", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("path", "/tmp/project/readme.md").put("maxBytes", 1048577));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void fileSearchRejectsUnboundedScanBeforePersistence() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "file-search-unbounded", "file.search", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("root", "/tmp/project").put("query", "needle")
                        .put("mode", "BOTH").put("maxFiles", 5001));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void fileWriteRejectsMalformedOptimisticConcurrencyHash() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "file-write-bad-hash", "file.write", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("path", "/tmp/project/file.txt").put("content", "next")
                        .put("encoding", "TEXT").put("overwrite", true)
                        .put("expectedSha256", "not-a-sha256"));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void fileMoveRejectsOverwriteFieldBecauseMoveNeverClobbers() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "file-move-overwrite", "file.move", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("source", "/tmp/project/a.txt")
                        .put("destination", "/tmp/project/b.txt").put("overwrite", true));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void fileDeleteCannotDowngradeAskEveryTimeBaseline() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "file-delete-downgrade", "file.delete", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("path", "/tmp/project/file.txt").put("recursive", false));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void serviceControlCannotDowngradeAskEveryTimeBaseline() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "service-control-downgrade", "service.control", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("name", "example.service").put("action", "RESTART")
                        .put("scope", "SYSTEM").put("waitTimeoutMs", 30_000));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void serviceCapabilitiesRejectMalformedBoundaries() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest invalidList = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "service-list-invalid", "service.list", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("state", "UNKNOWN").put("scope", "MACHINE").put("limit", 0));
        AgentTaskDtos.CreateTaskRequest invalidControl = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "service-control-invalid", "service.control", "1.0", "ASK_EVERY_TIME", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("name", "bad\nservice").put("action", "ENABLE")
                        .put("scope", "SYSTEM").put("waitTimeoutMs", 999));

        AgentException listError = assertThrows(AgentException.class,
                () -> service.create("alice", invalidList));
        AgentException controlError = assertThrows(AgentException.class,
                () -> service.create("alice", invalidControl));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", listError.getCode());
        assertEquals("INVALID_CAPABILITY_PAYLOAD", controlError.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void desktopOpenCannotDowngradeApprovalBaseline() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "desktop-open-downgrade", "desktop.open", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("targetType", "URL").put("target", "https://myfolder.com.cn"));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void desktopActivationCannotDowngradeApproval() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        var request = new AgentTaskDtos.CreateTaskRequest("device-1", "window-activation", "desktop.activate_window",
                "1.0", "AUTO", null, Instant.now().plusSeconds(60), new ObjectMapper().createObjectNode()
                    .put("windowId", "12345678-1234-1234-1234-123456789abc"));
        var error = assertThrows(AgentException.class, () -> service.create("alice", request));
        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", error.getCode());
        var stateRequest = new AgentTaskDtos.CreateTaskRequest("device-1", "window-state", "desktop.set_window_state",
                "1.0", "AUTO", null, Instant.now().plusSeconds(60), new ObjectMapper().createObjectNode()
                    .put("windowId", "12345678-1234-1234-1234-123456789abc").put("state", "MINIMIZE"));
        var stateError = assertThrows(AgentException.class, () -> service.create("alice", stateRequest));
        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", stateError.getCode());
        var clickRequest = new AgentTaskDtos.CreateTaskRequest("device-1", "window-click", "desktop.click_window",
                "1.0", "AUTO", null, Instant.now().plusSeconds(60), new ObjectMapper().createObjectNode()
                    .put("windowId", "12345678-1234-1234-1234-123456789abc").put("x", 1).put("y", 2));
        var clickError = assertThrows(AgentException.class, () -> service.create("alice", clickRequest));
        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", clickError.getCode());
        var mouseRequest = new AgentTaskDtos.CreateTaskRequest("device-1", "window-mouse", "desktop.mouse_action",
                "1.0", "AUTO", null, Instant.now().plusSeconds(60), new ObjectMapper().createObjectNode()
                    .put("windowId", "12345678-1234-1234-1234-123456789abc")
                    .put("kind", "MOVE").put("x", 1).put("y", 2));
        var mouseError = assertThrows(AgentException.class, () -> service.create("alice", mouseRequest));
        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", mouseError.getCode());
        var textRequest = new AgentTaskDtos.CreateTaskRequest("device-1", "window-text", "desktop.type_text",
                "1.0", "AUTO", null, Instant.now().plusSeconds(60), new ObjectMapper().createObjectNode()
                    .put("windowId", "12345678-1234-1234-1234-123456789abc").put("text", "safe text"));
        var textError = assertThrows(AgentException.class, () -> service.create("alice", textRequest));
        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", textError.getCode());
        var keyRequest = new AgentTaskDtos.CreateTaskRequest("device-1", "window-key", "desktop.press_key",
                "1.0", "AUTO", null, Instant.now().plusSeconds(60), new ObjectMapper().createObjectNode()
                    .put("windowId", "12345678-1234-1234-1234-123456789abc").put("key", "ENTER"));
        var keyError = assertThrows(AgentException.class, () -> service.create("alice", keyRequest));
        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", keyError.getCode());
        var captureRequest = new AgentTaskDtos.CreateTaskRequest("device-1", "display-capture", "desktop.capture_display",
                "1.0", "AUTO", null, Instant.now().plusSeconds(60), new ObjectMapper().createObjectNode()
                    .put("displayId", "\\\\.\\DISPLAY1"));
        var captureError = assertThrows(AgentException.class, () -> service.create("alice", captureRequest));
        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", captureError.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void desktopObservationsRejectMalformedAndUnknownFields() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        var json = new ObjectMapper();
        var requests = List.of(
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-fraction", "desktop.list_windows", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("limit", 1.5)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-limit", "desktop.list_windows", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("limit", 257)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-query", "desktop.list_windows", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("query", true)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "display-session", "desktop.list_displays", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("sessionId", 0)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "display-capture-width", "desktop.capture_display", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("displayId", "\\\\.\\DISPLAY1").put("maxWidth", 1.5)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-hwnd", "desktop.activate_window", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "0x1234")),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-state-invalid", "desktop.set_window_state", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("state", "CLOSE")),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-click-fraction", "desktop.click_window", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("x", 1.5).put("y", 2)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-click-field", "desktop.click_window", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("x", 1).put("y", 2).put("button", "RIGHT")),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-mouse-kind", "desktop.mouse_action", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("kind", "DRAG").put("x", 1).put("y", 2)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-mouse-steps", "desktop.mouse_action", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("kind", "SCROLL").put("x", 1).put("y", 2).put("steps", 0)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-mouse-extra", "desktop.mouse_action", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("kind", "MOVE").put("x", 1).put("y", 2).put("steps", 1)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-text-control", "desktop.type_text", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("text", "line\nbreak")),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-text-surrogate", "desktop.type_text", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("text", "\uD800")),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-key-unsupported", "desktop.press_key", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("key", "ALT_F4")),
            new AgentTaskDtos.CreateTaskRequest("device-1", "window-key-extra", "desktop.press_key", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("key", "TAB").put("repeat", 2)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "uia-depth", "ui.snapshot_tree", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("maxDepth", 4)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "uia-values", "ui.snapshot_tree", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("includeValues", true)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "uia-find-empty", "ui.find_controls", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc")),
            new AgentTaskDtos.CreateTaskRequest("device-1", "uia-find-overflow", "ui.find_controls", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("name", "Submit").put("maxNodes", 257)),
            new AgentTaskDtos.CreateTaskRequest("device-1", "uia-find-invoke", "ui.find_controls", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode().put("windowId", "12345678-1234-1234-1234-123456789abc").put("name", "Submit").put("invoke", true)));
        for (var request : requests) {
            var error = assertThrows(AgentException.class, () -> service.create("alice", request));
            assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        }
        verify(repository, never()).insertTask(any());
    }

    @Test
    void desktopObservationContractsAcceptValidPayloadsBeforeIdempotentLookup() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        var json = new ObjectMapper();
        for (String capability : List.of("desktop.list_windows", "desktop.list_displays", "desktop.capture_display",
                "desktop.activate_window", "desktop.set_window_state", "desktop.click_window", "desktop.type_text",
                "desktop.press_key", "desktop.mouse_action", "ui.snapshot_tree", "ui.find_controls")) {
            var payload = json.createObjectNode();
            if (capability.endsWith("list_windows")) payload.put("limit", 256.0).put("query", "MyFolder");
            if (capability.endsWith("capture_display")) payload.put("displayId", "\\\\.\\DISPLAY1").put("maxWidth", 960);
            if (capability.endsWith("activate_window")) payload.put("windowId", "12345678-1234-1234-1234-123456789abc");
            if (capability.endsWith("set_window_state")) payload.put("windowId", "12345678-1234-1234-1234-123456789abc").put("state", "RESTORE");
            if (capability.endsWith("click_window")) payload.put("windowId", "12345678-1234-1234-1234-123456789abc").put("x", 10).put("y", 20);
            if (capability.endsWith("type_text")) payload.put("windowId", "12345678-1234-1234-1234-123456789abc").put("text", "Hello 中文 😀");
            if (capability.endsWith("press_key")) payload.put("windowId", "12345678-1234-1234-1234-123456789abc").put("key", "ENTER");
            if (capability.equals("ui.snapshot_tree")) payload.put("windowId", "12345678-1234-1234-1234-123456789abc").put("maxDepth", 2).put("maxNodes", 48);
            if (capability.equals("ui.find_controls")) payload.put("windowId", "12345678-1234-1234-1234-123456789abc").put("name", "Submit").put("maxDepth", 6).put("maxNodes", 192).put("maxMatches", 8);
            if (capability.endsWith("mouse_action")) payload.put("windowId", "12345678-1234-1234-1234-123456789abc").put("kind", "SCROLL").put("x", 10).put("y", 20).put("steps", -1);
            var existing = AgentTask.builder().taskId(capability).capabilityVersion("1.0").payload(payload).build();
            when(repository.findIdempotent("alice", "device-1", capability, "same"))
                    .thenReturn(java.util.Optional.of(existing));
            var request = new AgentTaskDtos.CreateTaskRequest("device-1", "same", capability, "1.0",
                    capability.endsWith("activate_window") || capability.endsWith("set_window_state")
                        || capability.endsWith("capture_display") || capability.endsWith("click_window")
                        || capability.endsWith("type_text") || capability.endsWith("press_key")
                        || capability.endsWith("mouse_action") || capability.equals("ui.snapshot_tree")
                        || capability.equals("ui.find_controls") ? "ASK_ONCE" : "AUTO", null,
                    Instant.now().plusSeconds(60), payload);
            assertEquals(existing, service.create("alice", request));
        }
        verify(repository, never()).insertTask(any());
    }

    @Test
    void desktopOpenRejectsMalformedTargetAndUnboundArguments() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        var payload = json.createObjectNode()
                .put("targetType", "SCRIPT")
                .put("target", "bad\ntarget");
        payload.putArray("arguments").add("--unsafe");
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "desktop-open-invalid", "desktop.open", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), payload);

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void buildExecuteCannotDowngradeApprovalBaseline() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "build-downgrade", "build.execute", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("buildSystem", "CMAKE").put("workingDirectory", "/tmp/project"));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void buildCapabilitiesRejectUnknownToolsProgramOverridesAndInvalidEnvironment() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        var snapshotPayload = json.createObjectNode().put("probeTimeoutMs", 499);
        snapshotPayload.putArray("tools").add("CMAKE").add("CMAKE").add("UNKNOWN");
        AgentTaskDtos.CreateTaskRequest snapshot = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "build-snapshot-invalid", "build.environment.snapshot", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), snapshotPayload);
        var buildPayload = json.createObjectNode().put("buildSystem", "CMAKE")
                .put("program", "other-cmake").put("workingDirectory", "/tmp/project")
                .put("timeoutMs", 3_600_001);
        buildPayload.putObject("environment").put("BAD-NAME", "value");
        AgentTaskDtos.CreateTaskRequest build = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "build-invalid", "build.execute", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), buildPayload);

        AgentException snapshotError = assertThrows(AgentException.class,
                () -> service.create("alice", snapshot));
        AgentException buildError = assertThrows(AgentException.class,
                () -> service.create("alice", build));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", snapshotError.getCode());
        assertEquals("INVALID_CAPABILITY_PAYLOAD", buildError.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void artifactManifestRejectsTraversalDuplicatePathsAndInvalidSignaturePolicy() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        var traversalPayload = json.createObjectNode().put("rootDirectory", "/tmp/project");
        traversalPayload.putArray("paths").add("dist/app.exe").add("../secret.txt");
        AgentTaskDtos.CreateTaskRequest traversal = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "artifact-traversal", "artifact.manifest", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), traversalPayload);
        var signaturePayload = json.createObjectNode().put("rootDirectory", "/tmp/project")
                .put("includeSignature", false).put("requireValidSignature", true)
                .put("maximumTotalBytes", 1_099_511_627_777L);
        signaturePayload.putArray("paths").add("dist/app.exe").add("dist/app.exe");
        AgentTaskDtos.CreateTaskRequest signature = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "artifact-signature", "artifact.manifest", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), signaturePayload);

        AgentException traversalError = assertThrows(AgentException.class,
                () -> service.create("alice", traversal));
        AgentException signatureError = assertThrows(AgentException.class,
                () -> service.create("alice", signature));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", traversalError.getCode());
        assertEquals("INVALID_CAPABILITY_PAYLOAD", signatureError.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void artifactSendRejectsUnsafeDestinationSelfAndWebTargets() {
        Device source = new Device();
        source.setDeviceId("device-1");
        source.setDeviceType("PC");
        Device web = new Device();
        web.setDeviceId("web-1");
        web.setDeviceType("WEB");
        when(devices.find("alice", "device-1")).thenReturn(source);
        when(devices.find("alice", "web-1")).thenReturn(web);
        ObjectMapper json = new ObjectMapper();

        var unsafePayload = json.createObjectNode().put("rootDirectory", "/tmp/project")
                .put("targetDeviceId", "device-2").put("destinationPath", "../escape");
        unsafePayload.putArray("paths").add("dist/app.exe");
        var dotPayload = json.createObjectNode().put("rootDirectory", "/tmp/project")
                .put("targetDeviceId", "device-2").put("destinationPath", ".");
        dotPayload.putArray("paths").add("dist/app.exe");
        var selfPayload = json.createObjectNode().put("rootDirectory", "/tmp/project")
                .put("targetDeviceId", "device-1").put("destinationPath", "inbox/artifacts");
        selfPayload.putArray("paths").add("dist/app.exe");
        var webPayload = json.createObjectNode().put("rootDirectory", "/tmp/project")
                .put("targetDeviceId", "web-1").put("destinationPath", "inbox/artifacts");
        webPayload.putArray("paths").add("dist/app.exe");

        AgentException unsafe = assertThrows(AgentException.class, () -> service.create("alice",
                new AgentTaskDtos.CreateTaskRequest("device-1", "artifact-send-unsafe",
                        "artifact.send", "1.0", "ASK_ONCE", null,
                        Instant.now().plusSeconds(60), unsafePayload)));
        AgentException dot = assertThrows(AgentException.class, () -> service.create("alice",
                new AgentTaskDtos.CreateTaskRequest("device-1", "artifact-send-dot",
                        "artifact.send", "1.0", "ASK_ONCE", null,
                        Instant.now().plusSeconds(60), dotPayload)));
        AgentException self = assertThrows(AgentException.class, () -> service.create("alice",
                new AgentTaskDtos.CreateTaskRequest("device-1", "artifact-send-self",
                        "artifact.send", "1.0", "ASK_ONCE", null,
                        Instant.now().plusSeconds(60), selfPayload)));
        AgentException webTarget = assertThrows(AgentException.class, () -> service.create("alice",
                new AgentTaskDtos.CreateTaskRequest("device-1", "artifact-send-web",
                        "artifact.send", "1.0", "ASK_ONCE", null,
                        Instant.now().plusSeconds(60), webPayload)));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", unsafe.getCode());
        assertEquals("INVALID_CAPABILITY_PAYLOAD", dot.getCode());
        assertEquals("INVALID_CAPABILITY_PAYLOAD", self.getCode());
        assertEquals("INVALID_CAPABILITY_PAYLOAD", webTarget.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void applicationOperationsRequireCriticalApprovalAndImmutableIdentifiers() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest downgraded = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "app-install-downgrade", "app.install", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("packagePath", "/tmp/app.deb")
                        .put("expectedSha256", "a".repeat(64))
                        .put("requireValidSignature", false).put("waitWarningMs", 30_000));
        AgentTaskDtos.CreateTaskRequest missingHash = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "app-repair-no-hash", "app.repair", "1.0", "ASK_EVERY_TIME", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("packagePath", "/tmp/app.deb").put("waitWarningMs", 30_000));
        AgentTaskDtos.CreateTaskRequest invalidUninstall = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "app-uninstall-invalid", "app.uninstall", "1.0", "ASK_EVERY_TIME", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("packageId", "unsafe package id!").put("waitWarningMs", 30_000));

        AgentException approvalError = assertThrows(AgentException.class,
                () -> service.create("alice", downgraded));
        AgentException hashError = assertThrows(AgentException.class,
                () -> service.create("alice", missingHash));
        AgentException packageIdError = assertThrows(AgentException.class,
                () -> service.create("alice", invalidUninstall));

        assertEquals("APPROVAL_DOWNGRADE_FORBIDDEN", approvalError.getCode());
        assertEquals("INVALID_CAPABILITY_PAYLOAD", hashError.getCode());
        assertEquals("INVALID_CAPABILITY_PAYLOAD", packageIdError.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void applyPatchRequiresOptimisticConcurrencyHash() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "patch-no-hash", "file.apply_patch", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("path", "/tmp/project/file.txt")
                        .put("patch", "@@ -1 +1 @@\n-old\n+new\n"));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void workspaceLockRequiresBoundedPathsAndTtl() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        var payload = json.createObjectNode();
        payload.putArray("paths").add("/tmp/project");
        payload.put("ttlSeconds", 3601);
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "lock-invalid-ttl", "workspace.lock.acquire", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), payload);

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void fileMutationRejectsMalformedWorkspaceLockId() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "mkdir-bad-lock", "file.mkdir", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("path", "/tmp/project/new-dir").put("workspaceLockId", "not-a-lock"));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void gitDiffRejectsUnboundedOutput() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "git-diff-large", "git.diff", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("repository", "/tmp/project").put("maxOutputBytes", 4 * 1024 * 1024 + 1));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void gitLogRejectsOptionInjectionAsRef() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "git-log-option", "git.log", "1.0", "AUTO", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("repository", "/tmp/project").put("ref", "--all"));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void gitCommitRequiresWorkspaceLock() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        var payload = json.createObjectNode()
                .put("repository", "/tmp/project")
                .put("message", "agent commit")
                .put("expectedHead", "0123456789abcdef0123456789abcdef01234567");
        payload.putArray("paths").add("src/main.cpp");
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "git-commit-no-lock", "git.commit", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), payload);

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }

    @Test
    void gitBranchRejectsUnsafeName() {
        when(devices.find("alice", "device-1")).thenReturn(new Device());
        ObjectMapper json = new ObjectMapper();
        AgentTaskDtos.CreateTaskRequest request = new AgentTaskDtos.CreateTaskRequest(
                "device-1", "git-branch-unsafe", "git.branch.create", "1.0", "ASK_ONCE", null,
                Instant.now().plusSeconds(60), json.createObjectNode()
                        .put("repository", "/tmp/project")
                        .put("branch", "feature/../main")
                        .put("expectedHead", "0123456789abcdef0123456789abcdef01234567")
                        .put("workspaceLockId", "123e4567-e89b-42d3-a456-426614174000"));

        AgentException error = assertThrows(AgentException.class,
                () -> service.create("alice", request));

        assertEquals("INVALID_CAPABILITY_PAYLOAD", error.getCode());
        verify(repository, never()).insertTask(any());
    }
}
