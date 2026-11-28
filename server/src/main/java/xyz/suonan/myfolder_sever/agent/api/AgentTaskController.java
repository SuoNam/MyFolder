package xyz.suonan.myfolder_sever.agent.api;

import io.swagger.v3.oas.annotations.security.SecurityRequirement;
import io.swagger.v3.oas.annotations.tags.Tag;
import jakarta.servlet.http.HttpServletRequest;
import jakarta.validation.Valid;
import lombok.RequiredArgsConstructor;
import org.springframework.http.HttpStatus;
import org.springframework.web.bind.annotation.*;
import xyz.suonan.myfolder_sever.Config.OpenApiConfig;
import xyz.suonan.myfolder_sever.agent.model.*;
import xyz.suonan.myfolder_sever.agent.service.AgentTaskService;

import java.util.List;

@RestController
@RequestMapping("/api/v2")
@RequiredArgsConstructor
@Tag(name = "Agent v2", description = "MyFolder v2 Agent 任务、事件、设备画像和能力控制面。")
@SecurityRequirement(name = OpenApiConfig.JWT_SCHEME)
public class AgentTaskController {
    private final AgentTaskService service;

    @PostMapping("/agent/tasks")
    @ResponseStatus(HttpStatus.CREATED)
    public AgentTask create(@Valid @RequestBody AgentTaskDtos.CreateTaskRequest body,
                            HttpServletRequest request) {
        return service.create(userId(request), body);
    }

    @GetMapping("/agent/tasks")
    public List<AgentTask> list(@RequestParam(required = false) String deviceId,
                                @RequestParam(defaultValue = "50") int limit,
                                HttpServletRequest request) {
        return service.list(userId(request), deviceId, limit);
    }

    @GetMapping("/agent/tasks/{taskId}")
    public AgentTask get(@PathVariable String taskId, HttpServletRequest request) {
        return service.get(userId(request), taskId);
    }

    @GetMapping("/agent/tasks/{taskId}/events")
    public List<AgentTaskEvent> events(@PathVariable String taskId, HttpServletRequest request) {
        return service.events(userId(request), taskId);
    }

    @PostMapping("/agent/tasks/{taskId}/approve")
    public AgentTask approve(@PathVariable String taskId, HttpServletRequest request) {
        return service.approve(userId(request), taskId);
    }

    @PostMapping("/agent/tasks/{taskId}/cancel")
    public AgentTask cancel(@PathVariable String taskId, HttpServletRequest request) {
        return service.cancel(userId(request), taskId);
    }

    @PostMapping("/agent/tasks/{taskId}/retry")
    @ResponseStatus(HttpStatus.CREATED)
    public AgentTask retry(@PathVariable String taskId,
                           @Valid @RequestBody AgentTaskDtos.RetryTaskRequest body,
                           HttpServletRequest request) {
        return service.retry(userId(request), taskId, body);
    }

    @GetMapping("/devices/{deviceId}/profile")
    public AgentProfile profile(@PathVariable String deviceId, HttpServletRequest request) {
        return service.profile(userId(request), deviceId);
    }

    @GetMapping("/devices/{deviceId}/capabilities")
    public List<AgentCapability> capabilities(@PathVariable String deviceId,
                                               HttpServletRequest request) {
        return service.capabilities(userId(request), deviceId);
    }

    private String userId(HttpServletRequest request) {
        Object value = request.getAttribute("myfolder.userId");
        if (value == null || value.toString().isBlank()) {
            throw new AgentException(HttpStatus.UNAUTHORIZED, "UNAUTHORIZED", "请先登录");
        }
        return value.toString();
    }
}
