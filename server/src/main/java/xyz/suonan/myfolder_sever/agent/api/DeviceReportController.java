package xyz.suonan.myfolder_sever.agent.api;

import com.fasterxml.jackson.databind.node.ObjectNode;
import io.swagger.v3.oas.annotations.security.SecurityRequirement;
import io.swagger.v3.oas.annotations.tags.Tag;
import jakarta.servlet.http.HttpServletRequest;
import lombok.RequiredArgsConstructor;
import org.springframework.http.HttpStatus;
import org.springframework.web.bind.annotation.*;
import xyz.suonan.myfolder_sever.Config.OpenApiConfig;
import xyz.suonan.myfolder_sever.agent.service.DeviceReportService;

@RestController
@RequestMapping("/api/v2/devices")
@RequiredArgsConstructor
@Tag(name = "Device perception", description = "已授权设备的版本化感知报告，独立于工具能力列表。")
@SecurityRequirement(name = OpenApiConfig.JWT_SCHEME)
public class DeviceReportController {
    private final DeviceReportService reports;
    @GetMapping("/{deviceId}/report")
    public ObjectNode get(@PathVariable String deviceId, HttpServletRequest request) {
        Object user = request.getAttribute("myfolder.userId");
        if (user == null || user.toString().isBlank()) throw new AgentException(HttpStatus.UNAUTHORIZED, "UNAUTHORIZED", "请先登录");
        return reports.get(user.toString(), deviceId);
    }
}
