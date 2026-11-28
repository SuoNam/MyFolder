package xyz.suonan.myfolder_sever.agent.service;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import org.springframework.http.HttpStatus;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.util.Base64;
import java.util.UUID;

/** One bounded, ordered report in progress per authenticated WebSocket session. */
public final class DeviceReportChunks {
    public static final int REPORT_BYTES = 24 * 1024 * 1024;
    public static final int CHUNK_BYTES = 96 * 1024;
    private static final int MAX_COUNT = REPORT_BYTES / CHUNK_BYTES;
    private static final long MAX_AGE_NS = 180_000_000_000L;
    public static final String FEATURE = "device.report.chunks.v1";
    private String reportId;
    private int count, next;
    private long started;
    private ByteArrayOutputStream pending;

    public synchronized JsonNode accept(JsonNode part, ObjectMapper json) {
        try {
            String id = part.path("reportId").asText();
            JsonNode indexNode = part.path("index"), countNode = part.path("count");
            require(part.isObject() && part.size() == 4 && UUID.fromString(id).toString().equalsIgnoreCase(id)
                && indexNode.isIntegralNumber() && indexNode.canConvertToInt()
                && countNode.isIntegralNumber() && countNode.canConvertToInt());
            int index = indexNode.intValue(), total = countNode.intValue();
            require(total > 1 && total <= MAX_COUNT && index >= 0 && index < total);
            JsonNode encoded = part.path("data");
            require(encoded.isTextual() && encoded.textValue().length() <= CHUNK_BYTES / 3 * 4);
            byte[] bytes = Base64.getDecoder().decode(encoded.textValue());
            require(bytes.length > 0 && bytes.length <= CHUNK_BYTES && (index == total - 1 || bytes.length == CHUNK_BYTES));
            if (index == 0) {
                reportId = id; count = total; next = 0; started = System.nanoTime();
                pending = new ByteArrayOutputStream(CHUNK_BYTES);
            }
            require(pending != null && id.equals(reportId) && count == total && next == index
                && System.nanoTime() - started <= MAX_AGE_NS && pending.size() + bytes.length <= REPORT_BYTES);
            pending.writeBytes(bytes);
            if (++next < count) return null;
            byte[] report = pending.toByteArray(); pending = null;
            JsonNode frame = json.reader().with(com.fasterxml.jackson.databind.DeserializationFeature.FAIL_ON_TRAILING_TOKENS).readTree(report);
            require(frame != null && id.equals(frame.path("reportId").asText()));
            return frame;
        } catch (IllegalArgumentException | IOException error) {
            pending = null;
            throw invalid();
        } catch (AgentException error) {
            pending = null;
            throw error;
        }
    }

    private static void require(boolean condition) { if (!condition) throw invalid(); }
    private static AgentException invalid() {
        return new AgentException(HttpStatus.BAD_REQUEST, "INVALID_REPORT_CHUNK", "设备报告分包无效、缺失或已过期");
    }
}
