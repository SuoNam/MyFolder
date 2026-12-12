package xyz.suonan.myfolder_sever.auth;

import com.fasterxml.jackson.core.JsonProcessingException;
import com.fasterxml.jackson.databind.ObjectMapper;
import org.springframework.data.redis.core.StringRedisTemplate;
import org.springframework.http.HttpStatus;
import org.springframework.stereotype.Service;
import xyz.suonan.myfolder_sever.file.FileOperationException;

import java.time.Duration;

/** Single-use handoff from a JWT-authenticated request to a native browser download. */
@Service
public class DownloadTickets {
    public record Grant(String account, String groupId, String path, boolean directory) {}
    private static final Duration TTL = Duration.ofSeconds(60);
    private static final String PREFIX = "myfolder:download:v1:";
    private final StringRedisTemplate redis;
    private final ObjectMapper json;

    public DownloadTickets(StringRedisTemplate redis, ObjectMapper json) {
        this.redis = redis;
        this.json = json;
    }

    public String issue(Grant grant) throws JsonProcessingException {
        String ticket = CryptoTokens.randomUrlToken(32);
        redis.opsForValue().set(PREFIX + CryptoTokens.sha256(ticket), json.writeValueAsString(grant), TTL);
        return ticket;
    }

    public Grant redeem(String ticket) throws JsonProcessingException {
        if (ticket == null || !ticket.matches("[A-Za-z0-9_-]{43}")) throw expired();
        // Redis GETDEL is atomic, including when the browser retries concurrently.
        String value = redis.opsForValue().getAndDelete(PREFIX + CryptoTokens.sha256(ticket));
        if (value == null) throw expired();
        return json.readValue(value, Grant.class);
    }

    private FileOperationException expired() {
        return new FileOperationException(HttpStatus.GONE, "DOWNLOAD_TICKET_EXPIRED", "下载凭证已过期或已使用，请重新点击下载。");
    }
}
