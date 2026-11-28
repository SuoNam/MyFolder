package xyz.suonan.myfolder_sever.agent;

import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.datatype.jsr310.JavaTimeModule;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.springframework.http.MediaType;
import org.springframework.test.web.servlet.MockMvc;
import xyz.suonan.myfolder_sever.agent.api.AgentExceptionHandler;
import xyz.suonan.myfolder_sever.agent.api.AuthoritySessionController;
import xyz.suonan.myfolder_sever.agent.model.AuthoritySession;
import xyz.suonan.myfolder_sever.agent.service.AuthoritySessionService;

import java.time.Instant;

import static org.mockito.ArgumentMatchers.*;
import static org.mockito.Mockito.*;
import static org.springframework.test.web.servlet.request.MockMvcRequestBuilders.post;
import static org.springframework.test.web.servlet.result.MockMvcResultMatchers.*;
import static org.springframework.test.web.servlet.setup.MockMvcBuilders.standaloneSetup;

class AuthoritySessionControllerTest {
    private AuthoritySessionService service;
    private MockMvc mvc;

    @BeforeEach
    void setUp() {
        service = mock(AuthoritySessionService.class);
        ObjectMapper json = new ObjectMapper().registerModule(new JavaTimeModule());
        mvc = standaloneSetup(new AuthoritySessionController(service))
                .setControllerAdvice(new AgentExceptionHandler())
                .setMessageConverters(new org.springframework.http.converter.json.MappingJackson2HttpMessageConverter(json))
                .build();
    }

    @Test
    void createsAuthoritySessionForAuthenticatedOwner() throws Exception {
        AuthoritySession session = new AuthoritySession("session-1", "alice", "USER", "alice",
                "device-1", "FULL_ACCESS", "FULL_ACCESS", "USER", "NEVER",
                "APP_SESSION", "REQUESTED", 0, Instant.now(), Instant.now().plusSeconds(3600), null);
        when(service.create(eq("alice"), any())).thenReturn(session);

        mvc.perform(post("/api/v2/authority-sessions")
                        .requestAttr("myfolder.userId", "alice")
                        .contentType(MediaType.APPLICATION_JSON)
                        .content("""
                                {"deviceId":"device-1","preset":"FULL_ACCESS",
                                 "expiresAt":"2030-01-01T00:00:00Z"}
                                """))
                .andExpect(status().isCreated())
                .andExpect(jsonPath("$.sessionId").value("session-1"))
                .andExpect(jsonPath("$.harnessPolicy").value("FULL_ACCESS"))
                .andExpect(jsonPath("$.osExecutor").value("USER"));
    }

    @Test
    void rejectsUnknownPresetBeforeService() throws Exception {
        mvc.perform(post("/api/v2/authority-sessions")
                        .requestAttr("myfolder.userId", "alice")
                        .contentType(MediaType.APPLICATION_JSON)
                        .content("""
                                {"deviceId":"device-1","preset":"ROOT_EVERYTHING",
                                 "expiresAt":"2030-01-01T00:00:00Z"}
                                """))
                .andExpect(status().isBadRequest())
                .andExpect(jsonPath("$.code").value("INVALID_REQUEST"));
        verifyNoInteractions(service);
    }
}
