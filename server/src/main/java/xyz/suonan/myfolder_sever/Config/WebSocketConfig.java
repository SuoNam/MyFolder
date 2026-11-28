package xyz.suonan.myfolder_sever.Config;

import org.springframework.context.annotation.Configuration;
import org.springframework.context.annotation.Bean;
import org.springframework.web.socket.config.annotation.EnableWebSocket;
import org.springframework.web.socket.config.annotation.WebSocketConfigurer;
import org.springframework.web.socket.config.annotation.WebSocketHandlerRegistry;
import org.springframework.web.socket.server.standard.ServletServerContainerFactoryBean;
import xyz.suonan.myfolder_sever.Handler.DeviceHandler;
import xyz.suonan.myfolder_sever.Handler.AgentHandler;
import xyz.suonan.myfolder_sever.Interceptor.AgentDeviceInterceptor;
import xyz.suonan.myfolder_sever.Interceptor.DeviceInterceptor;
import xyz.suonan.myfolder_sever.Utils.JwtGen;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

@Configuration
@EnableWebSocket
public class WebSocketConfig implements WebSocketConfigurer {

    @Bean
    public ServletServerContainerFactoryBean webSocketContainer() {
        ServletServerContainerFactoryBean container = new ServletServerContainerFactoryBean();
        // A bounded JPEG snapshot is at most 128 KiB before base64 encoding.
        container.setMaxTextMessageBufferSize(256 * 1024);
        return container;
    }

    private final DeviceHandler deviceHandler;
    private final AgentHandler agentHandler;
    private final JwtGen jwtGen;
    private final DeviceService deviceService;
    public WebSocketConfig(DeviceHandler deviceHandler, AgentHandler agentHandler,
                           JwtGen jwtGen, DeviceService deviceService) {
        this.deviceHandler = deviceHandler;
        this.agentHandler = agentHandler;
        this.jwtGen = jwtGen;
        this.deviceService = deviceService;
    }
    @Override
    public void registerWebSocketHandlers(WebSocketHandlerRegistry registry) {
            registry.addHandler(deviceHandler,"/device").addInterceptors(new DeviceInterceptor(jwtGen, deviceService)).setAllowedOrigins("*");
            registry.addHandler(agentHandler, "/api/v2/agent/connect")
                    .addInterceptors(new AgentDeviceInterceptor(deviceService)).setAllowedOrigins("*");
    }
}
