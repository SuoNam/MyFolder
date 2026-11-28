package xyz.suonan.myfolder_sever.agent;

import com.fasterxml.jackson.databind.ObjectMapper;
import org.junit.jupiter.api.Test;
import org.mockito.ArgumentCaptor;
import xyz.suonan.myfolder_sever.MyObject.Device.Device;
import xyz.suonan.myfolder_sever.agent.api.AuthoritySessionDtos;
import xyz.suonan.myfolder_sever.agent.model.AuthoritySession;
import xyz.suonan.myfolder_sever.agent.service.AuthoritySessionService;
import xyz.suonan.myfolder_sever.agent.service.AgentConnectionRegistry;
import xyz.suonan.myfolder_sever.agent.store.AgentControlRepository;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

import java.time.Instant;
import java.util.Optional;

import static org.junit.jupiter.api.Assertions.*;
import static org.mockito.Mockito.*;

class AuthoritySessionServiceTest {
    @Test
    void fullTrustUsesTwoAxisModelAndStartsUnproven() {
        AgentControlRepository repository = mock(AgentControlRepository.class);
        DeviceService devices = mock(DeviceService.class);
        Device device = new Device();
        device.setDeviceId("device-1");
        when(devices.find("alice", "device-1")).thenReturn(device);
        AuthoritySessionService service = new AuthoritySessionService(repository, devices,
                mock(AgentConnectionRegistry.class), new ObjectMapper().findAndRegisterModules());

        AuthoritySession created = service.create("alice", new AuthoritySessionDtos.CreateRequest(
                "device-1", "FULL_TRUST", Instant.now().plusSeconds(3600)));

        assertEquals("FULL_ACCESS", created.harnessPolicy());
        assertEquals("ADMIN_SESSION", created.osExecutor());
        assertEquals("APP_SESSION", created.lifetime());
        assertEquals("REQUESTED", created.status());
        ArgumentCaptor<AuthoritySession> persisted = ArgumentCaptor.forClass(AuthoritySession.class);
        verify(repository).insertAuthoritySession(persisted.capture());
        assertEquals(created.sessionId(), persisted.getValue().sessionId());
        verify(repository).insertAudit(eq("alice"), eq("device-1"), isNull(),
                eq(created.sessionId()), eq("AUTHORITY_SESSION_CREATED"), eq("REQUESTED"),
                any(), any());
    }

    @Test
    void lateSessionActivationRequiredCannotDowngradeProvenSystemExecutor() {
        AgentControlRepository repository = mock(AgentControlRepository.class);
        DeviceService devices = mock(DeviceService.class);
        AuthoritySession active = new AuthoritySession("session-1", "alice", "USER", "alice",
                "device-1", "SYSTEM_MODE", "FULL_ACCESS", "SYSTEM_SERVICE", "NEVER",
                "PERSIST_ACROSS_RESTART", "ACTIVE", 0, Instant.now(),
                Instant.now().plusSeconds(3600), null);
        when(repository.authoritySessionForDevice("alice", "device-1", "session-1"))
                .thenReturn(Optional.of(active));
        AuthoritySessionService service = new AuthoritySessionService(repository, devices,
                mock(AgentConnectionRegistry.class), new ObjectMapper().findAndRegisterModules());

        service.reportStatus("alice", "device-1", "token",
                AgentConnectionRegistry.SESSION_AGENT,
                new AuthoritySessionDtos.DeviceStatusReport("session-1", "ACTIVATION_REQUIRED",
                        "FULL_ACCESS", "USER", "service starting", null));

        verify(repository, never()).updateAuthorityStatus(anyString(), anyString(), anyString(),
                any(), anyBoolean(), anyList());
    }
}
