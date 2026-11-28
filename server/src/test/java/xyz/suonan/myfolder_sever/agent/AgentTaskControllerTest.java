package xyz.suonan.myfolder_sever.agent;

import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.datatype.jsr310.JavaTimeModule;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.springframework.http.MediaType;
import org.springframework.test.web.servlet.MockMvc;
import xyz.suonan.myfolder_sever.agent.api.AgentExceptionHandler;
import xyz.suonan.myfolder_sever.agent.api.AgentTaskController;
import xyz.suonan.myfolder_sever.agent.model.AgentTask;
import xyz.suonan.myfolder_sever.agent.model.AgentTaskState;
import xyz.suonan.myfolder_sever.agent.service.AgentTaskService;

import java.time.Instant;

import static org.mockito.ArgumentMatchers.*;
import static org.mockito.Mockito.*;
import static org.springframework.test.web.servlet.request.MockMvcRequestBuilders.post;
import static org.springframework.test.web.servlet.result.MockMvcResultMatchers.*;
import static org.springframework.test.web.servlet.setup.MockMvcBuilders.standaloneSetup;

class AgentTaskControllerTest {
    private AgentTaskService service;
    private MockMvc mvc;

    @BeforeEach
    void setUp() {
        service = mock(AgentTaskService.class);
        ObjectMapper json = new ObjectMapper().registerModule(new JavaTimeModule());
        mvc = standaloneSetup(new AgentTaskController(service))
                .setControllerAdvice(new AgentExceptionHandler())
                .setMessageConverters(new org.springframework.http.converter.json.MappingJackson2HttpMessageConverter(json))
                .build();
    }

    @Test
    void createsV2TaskForAuthenticatedAccount() throws Exception {
        AgentTask task = AgentTask.builder()
                .taskId("5d6bd9e9-bc60-486d-b700-f35d74e03d38")
                .accountId("alice")
                .deviceId("device-1")
                .state(AgentTaskState.DISPATCHED)
                .createdAt(Instant.now())
                .build();
        when(service.create(eq("alice"), any())).thenReturn(task);

        mvc.perform(post("/api/v2/agent/tasks")
                        .requestAttr("myfolder.userId", "alice")
                        .contentType(MediaType.APPLICATION_JSON)
                        .content("""
                                {
                                  "deviceId":"device-1",
                                  "idempotencyKey":"echo-1",
                                  "capability":"task.echo",
                                  "capabilityVersion":"1.0",
                                  "approvalPolicy":"AUTO",
                                  "deadline":"2030-01-01T00:00:00Z",
                                  "payload":{"message":"hello"}
                                }
                                """))
                .andExpect(status().isCreated())
                .andExpect(jsonPath("$.taskId").value("5d6bd9e9-bc60-486d-b700-f35d74e03d38"))
                .andExpect(jsonPath("$.state").value("DISPATCHED"));
    }

    @Test
    void rejectsMalformedCapabilityBeforeService() throws Exception {
        mvc.perform(post("/api/v2/agent/tasks")
                        .requestAttr("myfolder.userId", "alice")
                        .contentType(MediaType.APPLICATION_JSON)
                        .content("""
                                {"deviceId":"device-1","idempotencyKey":"x",
                                 "capability":"INVALID VALUE","capabilityVersion":"1.0",
                                 "deadline":"2030-01-01T00:00:00Z","payload":{}}
                                """))
                .andExpect(status().isBadRequest())
                .andExpect(jsonPath("$.code").value("INVALID_REQUEST"));
        verifyNoInteractions(service);
    }
}
