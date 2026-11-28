package xyz.suonan.myfolder_sever.agent;

import com.fasterxml.jackson.databind.ObjectMapper;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.springframework.http.HttpStatus;
import org.springframework.test.web.servlet.MockMvc;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import xyz.suonan.myfolder_sever.agent.api.AgentExceptionHandler;
import xyz.suonan.myfolder_sever.agent.api.DeviceReportController;
import xyz.suonan.myfolder_sever.agent.service.DeviceReportService;
import xyz.suonan.myfolder_sever.device.service.DeviceService;
import static org.mockito.Mockito.*;
import static org.springframework.test.web.servlet.request.MockMvcRequestBuilders.get;
import static org.springframework.test.web.servlet.result.MockMvcResultMatchers.*;
import static org.springframework.test.web.servlet.setup.MockMvcBuilders.standaloneSetup;

class DeviceReportControllerTest {
    @Test void returnsNotFoundForUnknownDevice() throws Exception {
        when(reports.get("alice", "device")).thenThrow(new DeviceService.DeviceException("DEVICE_NOT_FOUND", "Device was not found"));
        mvc.perform(get("/api/v2/devices/device/report").requestAttr("myfolder.userId", "alice"))
            .andExpect(status().isNotFound()).andExpect(jsonPath("$.code").value("DEVICE_NOT_FOUND"));
    }

    private DeviceReportService reports;
    private MockMvc mvc;
    @BeforeEach void setup() {
        reports = mock(DeviceReportService.class);
        mvc = standaloneSetup(new DeviceReportController(reports)).setControllerAdvice(new AgentExceptionHandler()).build();
    }
    @Test void rejectsUnauthenticatedRequestsBeforeServiceAccess() throws Exception {
        mvc.perform(get("/api/v2/devices/device/report")).andExpect(status().isUnauthorized()).andExpect(jsonPath("$.code").value("UNAUTHORIZED"));
        verifyNoInteractions(reports);
    }
    @Test void usesAuthenticatedAccountRatherThanQuerySelectedUser() throws Exception {
        when(reports.get("alice", "device")).thenReturn(new ObjectMapper().createObjectNode().put("revision", 3));
        mvc.perform(get("/api/v2/devices/device/report").requestAttr("myfolder.userId", "alice").param("accountId", "bob"))
            .andExpect(status().isOk()).andExpect(jsonPath("$.revision").value(3));
        verify(reports).get("alice", "device"); verifyNoMoreInteractions(reports);
    }
    @Test void returnsStableNotSharedError() throws Exception {
        when(reports.get("alice", "device")).thenThrow(new AgentException(HttpStatus.NOT_FOUND, "DEVICE_REPORT_NOT_FOUND", "设备尚未共享感知报告"));
        mvc.perform(get("/api/v2/devices/device/report").requestAttr("myfolder.userId", "alice"))
            .andExpect(status().isNotFound()).andExpect(jsonPath("$.code").value("DEVICE_REPORT_NOT_FOUND"));
    }
}
