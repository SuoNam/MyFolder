package xyz.suonan.myfolder_sever.Interceptor;

import jakarta.servlet.http.HttpServletRequest;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.extension.ExtendWith;
import org.mockito.Mock;
import org.mockito.junit.jupiter.MockitoExtension;
import org.springframework.http.HttpStatus;
import org.springframework.http.server.ServletServerHttpRequest;
import org.springframework.http.server.ServerHttpResponse;
import org.springframework.web.socket.WebSocketHandler;
import xyz.suonan.myfolder_sever.MyObject.Device.Device;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

import java.util.HashMap;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.lenient;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.verifyNoInteractions;
import static org.mockito.Mockito.when;

@ExtendWith(MockitoExtension.class)
class AgentDeviceInterceptorTest {
    @Mock private DeviceService devices;
    @Mock private HttpServletRequest servletRequest;
    @Mock private ServerHttpResponse response;
    @Mock private WebSocketHandler handler;
    private AgentDeviceInterceptor interceptor;

    @BeforeEach
    void setUp() {
        interceptor = new AgentDeviceInterceptor(devices);
    }

    @Test
    void acceptsMatchingDeviceIdentityFromHeader() {
        Device device = new Device();
        device.setUserId("alice");
        device.setDeviceId("device-1");
        when(servletRequest.getParameter("deviceId")).thenReturn("device-1");
        when(servletRequest.getHeader("X-Device-Token")).thenReturn("device-secret");
        when(devices.findByToken("device-secret")).thenReturn(device);
        var attributes = new HashMap<String, Object>();

        assertTrue(interceptor.beforeHandshake(new ServletServerHttpRequest(servletRequest),
                response, handler, attributes));
        assertEquals("alice", attributes.get("userId"));
        assertEquals("device-1", attributes.get("deviceId"));
        assertEquals("device-secret", attributes.get("deviceToken"));
        verify(response, never()).setStatusCode(HttpStatus.UNAUTHORIZED);
    }

    @Test
    void rejectsTokenInQuerySoCredentialsCannotLeakIntoUrls() {
        when(servletRequest.getParameter("deviceId")).thenReturn("device-1");
        when(servletRequest.getHeader("X-Device-Token")).thenReturn(null);
        lenient().when(servletRequest.getParameter("deviceToken")).thenReturn("leaked-secret");

        assertFalse(interceptor.beforeHandshake(new ServletServerHttpRequest(servletRequest),
                response, handler, new HashMap<>()));
        verify(response).setStatusCode(HttpStatus.UNAUTHORIZED);
        verifyNoInteractions(devices);
    }

    @Test
    void rejectsTokenBoundToDifferentDevice() {
        Device device = new Device();
        device.setUserId("alice");
        device.setDeviceId("device-2");
        when(servletRequest.getParameter("deviceId")).thenReturn("device-1");
        when(servletRequest.getHeader("X-Device-Token")).thenReturn("device-secret");
        when(devices.findByToken("device-secret")).thenReturn(device);

        assertFalse(interceptor.beforeHandshake(new ServletServerHttpRequest(servletRequest),
                response, handler, new HashMap<>()));
        verify(response).setStatusCode(HttpStatus.FORBIDDEN);
    }
}
