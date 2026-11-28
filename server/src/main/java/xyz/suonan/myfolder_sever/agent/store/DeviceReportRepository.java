package xyz.suonan.myfolder_sever.agent.store;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import lombok.RequiredArgsConstructor;
import org.springframework.jdbc.core.JdbcTemplate;
import org.springframework.stereotype.Repository;
import java.sql.Timestamp;
import java.time.Instant;
import java.util.Optional;

@Repository
@RequiredArgsConstructor
public class DeviceReportRepository {
    private final JdbcTemplate jdbc;
    private final ObjectMapper json;
    public record Stored(String streamId, long revision, String reportId, String frameHash, JsonNode snapshot, Instant updatedAt) {}
    public void initialize(String account, String device) {
        jdbc.update("INSERT INTO device_perception_report(account_id,device_id,snapshot_json) VALUES(?,?,'{}') ON DUPLICATE KEY UPDATE account_id=account_id", account, device);
    }
    public Optional<Stored> find(String account, String device, boolean lock) {
        return jdbc.query("SELECT stream_id,revision,report_id,frame_hash,snapshot_json,updated_at FROM device_perception_report WHERE account_id=? AND device_id=?" + (lock ? " FOR UPDATE" : ""),
            (rs, row) -> new Stored(rs.getString(1), rs.getLong(2), rs.getString(3), rs.getString(4), parse(rs.getString(5)), rs.getTimestamp(6).toInstant()), account, device).stream().findFirst();
    }
    public void save(String account, String device, Stored report) {
        jdbc.update("UPDATE device_perception_report SET stream_id=?,revision=?,report_id=?,frame_hash=?,snapshot_json=?,updated_at=? WHERE account_id=? AND device_id=?",
            report.streamId(), report.revision(), report.reportId(), report.frameHash(), report.snapshot().toString(), Timestamp.from(report.updatedAt()), account, device);
    }
    private JsonNode parse(String value) {
        try { return json.readTree(value); } catch (Exception error) { throw new IllegalStateException("Stored report is corrupt", error); }
    }
}
