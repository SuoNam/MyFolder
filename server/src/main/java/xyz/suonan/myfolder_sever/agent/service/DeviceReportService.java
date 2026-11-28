package xyz.suonan.myfolder_sever.agent.service;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import lombok.RequiredArgsConstructor;
import org.springframework.http.HttpStatus;
import org.springframework.stereotype.Service;
import org.springframework.transaction.annotation.Transactional;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import xyz.suonan.myfolder_sever.agent.store.DeviceReportRepository;
import xyz.suonan.myfolder_sever.device.service.DeviceService;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.time.Instant;
import java.util.HexFormat;
import java.util.Set;
import java.util.UUID;

@Service
@RequiredArgsConstructor
public class DeviceReportService {
    private static final Set<String> MODULES = Set.of("system", "software", "resources", "network", "capabilities");
    private final DeviceService devices;
    private final DeviceReportRepository repository;
    private final ObjectMapper json;

    @Transactional
    public ObjectNode ingest(String account, String device, String token, JsonNode frame) {
        return ingest(account, device, token, frame, 192 * 1024);
    }

    @Transactional
    public ObjectNode ingestChunked(String account, String device, String token, JsonNode frame) {
        return ingest(account, device, token, frame, DeviceReportChunks.REPORT_BYTES);
    }

    private ObjectNode ingest(String account, String device, String token, JsonNode frame, int maxBytes) {
        devices.authenticate(account, device, token);
        validate(frame, maxBytes);
        String stream = frame.path("streamId").asText(), reportId = frame.path("reportId").asText();
        long revision = frame.path("revision").asLong(), base = frame.path("baseRevision").asLong();
        boolean full = frame.path("mode").asText().equals("FULL");
        String hash = hash(frame.toString());
        repository.initialize(account, device);
        var current = repository.find(account, device, true).orElseThrow();
        ObjectNode ack = json.createObjectNode().put("reportId", reportId).put("streamId", stream).put("revision", revision);
        if (current.streamId().equals(stream) && current.revision() == revision && current.reportId().equals(reportId) && current.frameHash().equals(hash))
            return ack.put("accepted", true).put("duplicate", true);
        if ((!full && (!current.streamId().equals(stream) || current.revision() != base))
                || (current.streamId().equals(stream) && revision <= current.revision()))
            return ack.put("needFull", true).put("serverRevision", current.streamId().equals(stream) ? current.revision() : 0);
        ObjectNode snapshot = full ? frame.path("data").deepCopy() : current.snapshot().deepCopy();
        if (!full) {
            ObjectNode modules = snapshot.withObject("modules");
            frame.path("data").path("modules").fields().forEachRemaining(entry -> modules.set(entry.getKey(), entry.getValue()));
            frame.path("data").fields().forEachRemaining(entry -> { if (!entry.getKey().equals("modules")) snapshot.set(entry.getKey(), entry.getValue()); });
        }
        repository.save(account, device, new DeviceReportRepository.Stored(stream, revision, reportId, hash, snapshot, Instant.now()));
        return ack.put("accepted", true);
    }
    public ObjectNode get(String account, String device) {
        devices.find(account, device);
        var report = repository.find(account, device, false).filter(value -> value.revision() > 0)
            .orElseThrow(() -> new AgentException(HttpStatus.NOT_FOUND, "DEVICE_REPORT_NOT_FOUND", "设备尚未共享感知报告"));
        ObjectNode data = report.snapshot().deepCopy();
        Instant now = Instant.now();
        data.path("modules").fields().forEachRemaining(entry -> {
            ObjectNode module = (ObjectNode) entry.getValue();
            try {
                long age = java.time.Duration.between(Instant.parse(module.path("observedAt").asText()), now).toMillis();
                module.put("ageMs", Math.max(0, age));
                if ((age < -60000 || age > module.path("ttlMs").asLong()) && !module.path("state").asText().equals("UNKNOWN")) module.put("state", "STALE");
                module.put("clockSkewSuspected", age < -60000);
            } catch (Exception ignored) { module.put("state", "UNKNOWN"); }
        });
        return json.createObjectNode().put("deviceId", device).put("streamId", report.streamId()).put("revision", report.revision())
            .put("reportId", report.reportId()).put("receivedAt", report.updatedAt().toString()).set("data", data);
    }
    private void validate(JsonNode frame, int maxBytes) {
        require(frame.isObject(), "报告必须是对象");
        fields(frame, Set.of("schemaVersion", "reportId", "streamId", "revision", "baseRevision", "mode", "data"));
        require(frame.path("schemaVersion").asText().equals("1.0"), "报告协议版本不支持");
        try {
            for (String key : Set.of("reportId", "streamId"))
                require(UUID.fromString(frame.path(key).asText()).toString().equalsIgnoreCase(frame.path(key).asText()), "报告标识必须是标准 UUID");
        }
        catch (Exception error) { throw invalid("报告标识无效"); }
        for (String key : Set.of("revision", "baseRevision")) require(integer(frame.path(key))
            && frame.path(key).asLong() >= (key.equals("revision") ? 1 : 0)
            && frame.path(key).asLong() <= 9007199254740000L, "报告序号无效");
        String mode = frame.path("mode").asText(); require(Set.of("FULL", "DELTA").contains(mode), "报告模式无效");
        require(frame.path("baseRevision").asLong() < frame.path("revision").asLong(), "报告基线序号无效");
        if (mode.equals("FULL")) require(frame.path("baseRevision").asLong() == 0, "全量报告基线必须为零");
        JsonNode data = frame.path("data"), modules = data.path("modules");
        require(data.isObject() && data.path("schemaVersion").asText().equals("1.0") && modules.isObject(), "报告主体无效");
        fields(data, Set.of("schemaVersion", "generatedAt", "modules", "summary", "privacy"));
        JsonNode privacy = data.path("privacy"); require(privacy.isObject(), "报告隐私字段缺失");
        fields(privacy, Set.of("includeSoftwareNames", "includeNetworkAddresses", "installationPathsShared", "fileContentsShared"));
        for (String key : Set.of("includeSoftwareNames", "includeNetworkAddresses", "installationPathsShared", "fileContentsShared")) require(privacy.path(key).isBoolean(), "报告隐私字段无效");
        require(!privacy.path("installationPathsShared").asBoolean() && !privacy.path("fileContentsShared").asBoolean(), "此协议不共享安装路径或文件正文");
        require(data.path("summary").isTextual() && data.path("summary").asText().length() <= 4096, "报告摘要无效");
        try { Instant.parse(data.path("generatedAt").asText()); } catch (Exception error) { throw invalid("报告时间无效"); }
        fields(modules, MODULES);
        if (mode.equals("FULL")) require(modules.size() == MODULES.size(), "全量报告必须包含全部模块");
        modules.fields().forEachRemaining(entry -> {
            JsonNode module = entry.getValue(); require(module.isObject(), "模块必须是对象");
            fields(module, Set.of("state", "observedAt", "ttlMs", "ageMs", "data"));
            require(Set.of("AVAILABLE", "PARTIAL", "UNKNOWN", "STALE").contains(module.path("state").asText()) && module.path("data").isObject(), "模块状态或数据无效");
            require(module.path("observedAt").isTextual(), "模块观测时间必须是文本");
            require(module.path("ageMs").isNull() || integer(module.path("ageMs")), "模块时间差无效");
            require(integer(module.path("ttlMs")) && module.path("ttlMs").asLong() >= 1000 && module.path("ttlMs").asLong() <= 86400000, "模块时效无效");
            if (!module.path("state").asText().equals("UNKNOWN")) {
                try { Instant.parse(module.path("observedAt").asText()); } catch (Exception error) { throw invalid("模块观测时间无效"); }
            }
        });
        require(frame.toString().getBytes(StandardCharsets.UTF_8).length <= maxBytes, "报告超过传输容量");
        validateTree(frame, 0, new int[]{0});
    }
    private void validateTree(JsonNode node, int depth, int[] nodes) {
        require(depth <= 32 && ++nodes[0] <= 30000, "报告结构过深或节点过多");
        if (node.isTextual()) require(node.asText().length() <= 8192, "报告文本超限");
        if (node.isArray()) require(node.size() <= 2000, "报告数组超限");
        if (node.isContainerNode()) node.forEach(child -> validateTree(child, depth + 1, nodes));
    }
    private void fields(JsonNode node, Set<String> allowed) { node.fieldNames().forEachRemaining(key -> require(allowed.contains(key), "报告含未知字段")); }
    private boolean integer(JsonNode node) { return node.isNumber() && node.canConvertToLong() && Double.isFinite(node.asDouble())
        && node.asDouble() == Math.rint(node.asDouble()) && node.asDouble() >= 0 && node.asDouble() <= 9007199254740000d; }
    private void require(boolean value, String message) { if (!value) throw invalid(message); }
    private AgentException invalid(String message) { return new AgentException(HttpStatus.BAD_REQUEST, "INVALID_DEVICE_REPORT", message); }
    private String hash(String text) {
        try { return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(text.getBytes(StandardCharsets.UTF_8))); }
        catch (Exception error) { throw new IllegalStateException(error); }
    }
}
