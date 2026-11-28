package xyz.suonan.myfolder_sever.agent.api;

import jakarta.servlet.http.HttpServletRequest;
import org.springframework.http.ResponseEntity;
import org.springframework.web.bind.MethodArgumentNotValidException;
import org.springframework.web.bind.annotation.ExceptionHandler;
import org.springframework.web.bind.annotation.RestControllerAdvice;

import java.time.Instant;
import java.util.LinkedHashMap;
import java.util.Map;
import xyz.suonan.myfolder_sever.device.service.DeviceService;

@RestControllerAdvice(basePackages = "xyz.suonan.myfolder_sever.agent")
public class AgentExceptionHandler {
    @ExceptionHandler(DeviceService.DeviceException.class)
    public ResponseEntity<Map<String, Object>> device(DeviceService.DeviceException error, HttpServletRequest request) {
        int status = switch (error.getCode()) {
            case "DEVICE_NOT_FOUND" -> 404;
            case "UNAUTHORIZED" -> 401;
            default -> 400;
        };
        return response(status, error.getCode(), error.getMessage(), request, Map.of());
    }

    @ExceptionHandler(AgentException.class)
    public ResponseEntity<Map<String, Object>> agent(AgentException error, HttpServletRequest request) {
        return response(error.getStatus().value(), error.getCode(), error.getMessage(), request, Map.of());
    }

    @ExceptionHandler(MethodArgumentNotValidException.class)
    public ResponseEntity<Map<String, Object>> validation(MethodArgumentNotValidException error,
                                                           HttpServletRequest request) {
        Map<String, Object> details = new LinkedHashMap<>();
        error.getBindingResult().getFieldErrors().forEach(field ->
                details.putIfAbsent(field.getField(), field.getDefaultMessage()));
        return response(400, "INVALID_REQUEST", "请求参数不符合 Agent Protocol v2", request, details);
    }

    private ResponseEntity<Map<String, Object>> response(int status, String code, String message,
                                                          HttpServletRequest request,
                                                          Map<String, Object> details) {
        Map<String, Object> body = new LinkedHashMap<>();
        body.put("timestamp", Instant.now().toString());
        body.put("status", status);
        body.put("code", code);
        body.put("message", message);
        body.put("path", request.getRequestURI());
        body.put("details", details);
        return ResponseEntity.status(status).body(body);
    }
}
