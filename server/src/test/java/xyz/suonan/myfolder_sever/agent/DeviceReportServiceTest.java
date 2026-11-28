package xyz.suonan.myfolder_sever.agent;

import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.node.ObjectNode;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import xyz.suonan.myfolder_sever.agent.api.AgentException;
import xyz.suonan.myfolder_sever.agent.service.DeviceReportService;
import xyz.suonan.myfolder_sever.agent.service.DeviceReportChunks;
import xyz.suonan.myfolder_sever.agent.store.DeviceReportRepository;
import xyz.suonan.myfolder_sever.device.service.DeviceService;
import java.time.Instant;
import java.util.Optional;
import java.util.UUID;
import java.util.Base64;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicReference;
import static org.junit.jupiter.api.Assertions.*;
import static org.mockito.ArgumentMatchers.*;
import static org.mockito.Mockito.*;

class DeviceReportServiceTest {
    private final ObjectMapper json = new ObjectMapper();
    private DeviceService devices;
    private DeviceReportRepository repository;
    private DeviceReportService service;
    private AtomicReference<DeviceReportRepository.Stored> stored;
    private String stream;
    @BeforeEach void setup() {
        devices = mock(DeviceService.class); repository = mock(DeviceReportRepository.class);
        service = new DeviceReportService(devices, repository, json); stream = UUID.randomUUID().toString();
        stored = new AtomicReference<>(new DeviceReportRepository.Stored("", 0, "", "", json.createObjectNode(), Instant.now()));
        when(repository.find(eq("alice"), eq("device"), anyBoolean())).thenAnswer(call -> Optional.of(stored.get()));
        doAnswer(call -> { stored.set(call.getArgument(2)); return null; }).when(repository).save(eq("alice"), eq("device"), any());
    }
    private ObjectNode frame(long revision, long base, String mode) {
        ObjectNode frame = json.createObjectNode().put("schemaVersion", "1.0").put("reportId", UUID.randomUUID().toString())
            .put("streamId", stream).put("revision", revision).put("baseRevision", base).put("mode", mode);
        ObjectNode data = frame.putObject("data").put("schemaVersion", "1.0").put("generatedAt", Instant.now().toString()).put("summary", "Test report");
        data.putObject("privacy").put("includeSoftwareNames", true).put("includeNetworkAddresses", false).put("installationPathsShared", false).put("fileContentsShared", false);
        ObjectNode modules = data.putObject("modules");
        for (String name : java.util.List.of("system", "software", "resources", "network", "capabilities")) {
            ObjectNode module = modules.putObject(name).put("state", "AVAILABLE").put("observedAt", Instant.now().minusSeconds(30).toString()).put("ttlMs", 15000).put("ageMs", 30000);
            module.putObject("data").put("test", 1);
        }
        return frame;
    }
    @Test void acceptsFullAndMergesDeltaThenHandlesDuplicate() {
        ObjectNode full = frame(1, 0, "FULL");
        assertTrue(service.ingest("alice", "device", "token", full).path("accepted").asBoolean());
        verify(devices).authenticate("alice", "device", "token");
        assertTrue(service.ingest("alice", "device", "token", full).path("duplicate").asBoolean());
        ObjectNode delta = frame(2, 1, "DELTA");
        ObjectNode modules = (ObjectNode) delta.path("data").path("modules");
        modules.remove(java.util.List.of("system", "software", "network", "capabilities"));
        ((ObjectNode) modules.path("resources").path("data")).put("test", 2);
        assertTrue(service.ingest("alice", "device", "token", delta).path("accepted").asBoolean());
        assertEquals(1, stored.get().snapshot().path("modules").path("software").path("data").path("test").asInt());
        assertEquals(2, stored.get().snapshot().path("modules").path("resources").path("data").path("test").asInt());
        assertEquals("STALE", service.get("alice", "device").path("data").path("modules").path("resources").path("state").asText());
    }
    @Test void mismatchedBaseAndStaleRevisionNeverOverwrite() {
        service.ingest("alice", "device", "token", frame(5, 0, "FULL"));
        var original = stored.get();
        assertTrue(service.ingest("alice", "device", "token", frame(6, 1, "DELTA")).path("needFull").asBoolean());
        assertTrue(service.ingest("alice", "device", "token", frame(3, 0, "FULL")).path("needFull").asBoolean());
        assertSame(original, stored.get());
    }
    @Test void rejectsUnknownFieldsMalformedModulesAndOversize() {
        ObjectNode bad = frame(1, 0, "FULL"); bad.put("command", "must-not-execute");
        assertThrows(AgentException.class, () -> service.ingest("alice", "device", "token", bad));
        bad.remove("command"); ((ObjectNode) bad.path("data").path("modules")).remove("system");
        assertThrows(AgentException.class, () -> service.ingest("alice", "device", "token", bad));
        ObjectNode large = frame(1, 0, "FULL"); ((ObjectNode) large.path("data")).put("summary", "x".repeat(200000));
        assertThrows(AgentException.class, () -> service.ingest("alice", "device", "token", large));
        verify(repository, never()).save(anyString(), anyString(), any());
    }
    @Test void checksOwnershipBeforeReadAndWrite() {
        doThrow(new DeviceService.DeviceException("DEVICE_NOT_FOUND", "Not found")).when(devices).authenticate("bob", "device", "token");
        doThrow(new DeviceService.DeviceException("DEVICE_NOT_FOUND", "Not found")).when(devices).find("bob", "device");
        assertThrows(DeviceService.DeviceException.class, () -> service.ingest("bob", "device", "token", frame(1, 0, "FULL")));
        assertThrows(DeviceService.DeviceException.class, () -> service.get("bob", "device"));
        verifyNoInteractions(repository);
    }
    @Test void largeReportArrivesWholeAndRejectsMissingChunks() throws Exception {
        ObjectNode large = frame(1, 0, "FULL");
        var modules = large.path("data").path("modules");
        var catalog = ((ObjectNode) modules.path("software").path("data")).putArray("records");
        var capabilities = ((ObjectNode) modules.path("capabilities").path("data")).putArray("records");
        for (int i = 0; i < 266; ++i) {
            catalog.addObject().put("name", "Fixture " + i);
            capabilities.addObject().put("description", "中".repeat(1100) + i);
        }
        assertThrows(AgentException.class, () -> service.ingest("alice", "device", "token", large));
        byte[] bytes = json.writeValueAsBytes(large);
        int block = DeviceReportChunks.CHUNK_BYTES, count = (bytes.length + block - 1) / block;
        ObjectNode[] parts = new ObjectNode[count];
        for (int index = 0; index < count; ++index) {
            parts[index] = json.createObjectNode().put("reportId", large.path("reportId").asText())
                .put("index", index).put("count", count)
                .put("data", Base64.getEncoder().encodeToString(Arrays.copyOfRange(bytes, index * block, Math.min(bytes.length, (index + 1) * block))));
        }
        var chunks = new DeviceReportChunks();
        assertNull(chunks.accept(parts[0], json));
        assertThrows(AgentException.class, () -> chunks.accept(parts[2], json));
        assertThrows(AgentException.class, () -> chunks.accept(parts[1], json));
        for (int index = 0; index < count - 1; ++index) assertNull(chunks.accept(parts[index], json));
        verify(repository, never()).save(anyString(), anyString(), any());
        JsonNode assembled = chunks.accept(parts[count - 1], json);
        assertTrue(Arrays.equals(bytes, json.writeValueAsBytes(assembled)), "reassembled payload must match byte for byte");
        assertTrue(service.ingestChunked("alice", "device", "token", assembled).path("accepted").asBoolean());
        var result = service.get("alice", "device").path("data").path("modules");
        assertEquals(266, result.path("software").path("data").path("records").size());
        assertEquals(266, result.path("capabilities").path("data").path("records").size());
    }
}
