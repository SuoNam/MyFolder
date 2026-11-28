package xyz.suonan.myfolder_sever.agent.api;

import io.swagger.v3.oas.annotations.security.SecurityRequirement;
import io.swagger.v3.oas.annotations.tags.Tag;
import jakarta.servlet.http.HttpServletRequest;
import jakarta.validation.Valid;
import lombok.RequiredArgsConstructor;
import org.springframework.http.HttpStatus;
import org.springframework.web.bind.annotation.*;
import xyz.suonan.myfolder_sever.Config.OpenApiConfig;
import xyz.suonan.myfolder_sever.agent.model.AuthoritySession;
import xyz.suonan.myfolder_sever.agent.service.AuthoritySessionService;

import java.util.List;

@RestController
@RequestMapping("/api/v2/authority-sessions")
@RequiredArgsConstructor
@Tag(name = "Agent v2 Authority", description = "双轴权限会话的申请、查询与撤销。")
@SecurityRequirement(name = OpenApiConfig.JWT_SCHEME)
public class AuthoritySessionController {
    private final AuthoritySessionService service;

    @PostMapping
    @ResponseStatus(HttpStatus.CREATED)
    public AuthoritySession create(@Valid @RequestBody AuthoritySessionDtos.CreateRequest body,
                                   HttpServletRequest request) {
        return service.create(userId(request), body);
    }

    @GetMapping
    public List<AuthoritySession> list(@RequestParam(required = false) String deviceId,
                                       @RequestParam(defaultValue = "50") int limit,
                                       HttpServletRequest request) {
        return service.list(userId(request), deviceId, limit);
    }

    @GetMapping("/{sessionId}")
    public AuthoritySession get(@PathVariable String sessionId, HttpServletRequest request) {
        return service.get(userId(request), sessionId);
    }

    @PostMapping("/{sessionId}/revoke")
    public AuthoritySession revoke(@PathVariable String sessionId, HttpServletRequest request) {
        return service.revoke(userId(request), sessionId);
    }

    private String userId(HttpServletRequest request) {
        Object value = request.getAttribute("myfolder.userId");
        if (value == null || value.toString().isBlank())
            throw new AgentException(HttpStatus.UNAUTHORIZED, "UNAUTHORIZED", "请先登录");
        return value.toString();
    }
}
