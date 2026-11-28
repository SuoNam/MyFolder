package xyz.suonan.myfolder_sever.Interceptor;

import org.springframework.http.HttpStatus;
import org.springframework.http.server.ServerHttpRequest;
import org.springframework.http.server.ServerHttpResponse;
import org.springframework.http.server.ServletServerHttpRequest;
import org.springframework.web.socket.WebSocketHandler;
import org.springframework.web.socket.server.HandshakeInterceptor;
import xyz.suonan.myfolder_sever.MyObject.Device.Device;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

import java.util.Map;

public class AgentDeviceInterceptor implements HandshakeInterceptor {
    private final DeviceService devices;

    public AgentDeviceInterceptor(DeviceService devices) {
        this.devices = devices;
    }

    @Override
    public boolean beforeHandshake(ServerHttpRequest request, ServerHttpResponse response,
                                   WebSocketHandler handler, Map<String, Object> attributes) {
        if (!(request instanceof ServletServerHttpRequest servlet)) {
            response.setStatusCode(HttpStatus.UNAUTHORIZED);
            return false;
        }
        String deviceId = servlet.getServletRequest().getParameter("deviceId");
        String role = servlet.getServletRequest().getParameter("role");
        if (role == null || role.isBlank()) role = "SESSION_AGENT";
        role = role.trim().toUpperCase(java.util.Locale.ROOT);
        String deviceToken = servlet.getServletRequest().getHeader("X-Device-Token");
        if (deviceId == null || deviceId.isBlank() || deviceToken == null || deviceToken.isBlank()
                || !java.util.Set.of("SESSION_AGENT", "ADMIN_SESSION", "SYSTEM_SERVICE").contains(role)) {
            response.setStatusCode(HttpStatus.UNAUTHORIZED);
            return false;
        }
        try {
            Device device = devices.findByToken(deviceToken);
            if (!deviceId.equals(device.getDeviceId())) {
                response.setStatusCode(HttpStatus.FORBIDDEN);
                return false;
            }
            attributes.put("userId", device.getUserId());
            attributes.put("deviceId", device.getDeviceId());
            attributes.put("deviceToken", deviceToken);
            attributes.put("agentRole", role);
            return true;
        } catch (DeviceService.DeviceException error) {
            response.setStatusCode(HttpStatus.FORBIDDEN);
            return false;
        }
    }

    @Override
    public void afterHandshake(ServerHttpRequest request, ServerHttpResponse response,
                               WebSocketHandler handler, Exception exception) {
    }
}
