package xyz.suonan.myfolder_sever.agent.service;

import org.springframework.http.HttpStatus;
import org.springframework.stereotype.Component;
import xyz.suonan.myfolder_sever.agent.api.AgentException;

import java.util.LinkedHashMap;
import java.util.Map;

@Component
public class AgentCapabilityRegistry {
    public record Definition(String name, String version, String riskLevel,
                             String defaultApprovalPolicy) {}

    private final Map<String, Definition> definitions = new LinkedHashMap<>();

    public AgentCapabilityRegistry() {
        register(new Definition("task.echo", "1.0", "LOW", "AUTO"));
        register(new Definition("device.get_profile", "1.0", "LOW", "AUTO"));
        register(new Definition("terminal.execute", "1.0", "HIGH", "ASK_ONCE"));
        register(new Definition("process.list", "1.0", "LOW", "AUTO"));
        register(new Definition("process.start", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("process.terminate", "1.0", "HIGH", "ASK_ONCE"));
        register(new Definition("service.list", "1.0", "LOW", "AUTO"));
        register(new Definition("service.control", "1.0", "HIGH", "ASK_EVERY_TIME"));
        register(new Definition("desktop.open", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("desktop.list_displays", "1.0", "LOW", "AUTO"));
        register(new Definition("desktop.capture_display", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("desktop.list_windows", "1.0", "LOW", "AUTO"));
        register(new Definition("ui.snapshot_tree", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("ui.find_controls", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("desktop.activate_window", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("desktop.set_window_state", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("desktop.click_window", "1.0", "HIGH", "ASK_ONCE"));
        register(new Definition("desktop.type_text", "1.0", "HIGH", "ASK_ONCE"));
        register(new Definition("desktop.press_key", "1.0", "HIGH", "ASK_ONCE"));
        register(new Definition("desktop.mouse_action", "1.0", "HIGH", "ASK_ONCE"));
        register(new Definition("build.environment.snapshot", "1.0", "LOW", "AUTO"));
        register(new Definition("build.execute", "1.0", "HIGH", "ASK_ONCE"));
        register(new Definition("artifact.manifest", "1.0", "LOW", "AUTO"));
        register(new Definition("artifact.send", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("app.install", "1.0", "CRITICAL", "ASK_EVERY_TIME"));
        register(new Definition("app.uninstall", "1.0", "CRITICAL", "ASK_EVERY_TIME"));
        register(new Definition("app.repair", "1.0", "CRITICAL", "ASK_EVERY_TIME"));
        register(new Definition("workspace.authorize", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("workspace.revoke", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("workspace.list", "1.0", "LOW", "AUTO"));
        register(new Definition("workspace.lock.acquire", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("workspace.lock.release", "1.0", "LOW", "AUTO"));
        register(new Definition("workspace.lock.list", "1.0", "LOW", "AUTO"));
        register(new Definition("file.list", "1.0", "LOW", "AUTO"));
        register(new Definition("file.read", "1.0", "LOW", "AUTO"));
        register(new Definition("file.hash", "1.0", "LOW", "AUTO"));
        register(new Definition("file.search", "1.0", "LOW", "AUTO"));
        register(new Definition("file.write", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("file.apply_patch", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("file.mkdir", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("file.copy", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("file.move", "1.0", "HIGH", "ASK_ONCE"));
        register(new Definition("file.delete", "1.0", "CRITICAL", "ASK_EVERY_TIME"));
        register(new Definition("git.status", "1.0", "LOW", "AUTO"));
        register(new Definition("git.diff", "1.0", "LOW", "AUTO"));
        register(new Definition("git.log", "1.0", "LOW", "AUTO"));
        register(new Definition("git.branch.create", "1.0", "MEDIUM", "ASK_ONCE"));
        register(new Definition("git.commit", "1.0", "MEDIUM", "ASK_ONCE"));
    }

    public Definition require(String name, String version) {
        Definition definition = definitions.get(name + "@" + version);
        if (definition == null) {
            throw new AgentException(HttpStatus.UNPROCESSABLE_ENTITY,
                    "CAPABILITY_UNSUPPORTED", "设备任务能力或版本尚未受服务端支持");
        }
        return definition;
    }

    public Map<String, Definition> all() { return Map.copyOf(definitions); }

    private void register(Definition definition) {
        definitions.put(definition.name() + "@" + definition.version(), definition);
    }
}
