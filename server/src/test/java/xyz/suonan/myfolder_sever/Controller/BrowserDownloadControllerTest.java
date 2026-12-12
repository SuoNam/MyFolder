package xyz.suonan.myfolder_sever.Controller;

import com.fasterxml.jackson.databind.ObjectMapper;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.springframework.data.redis.core.StringRedisTemplate;
import org.springframework.data.redis.core.ValueOperations;
import org.springframework.http.ContentDisposition;
import org.springframework.http.HttpStatus;
import org.springframework.http.MediaType;
import org.springframework.test.web.servlet.MockMvc;
import org.springframework.test.web.servlet.setup.MockMvcBuilders;
import xyz.suonan.myfolder_sever.Utils.FileZipService;
import xyz.suonan.myfolder_sever.Utils.JwtGen;
import xyz.suonan.myfolder_sever.auth.DownloadTickets;
import xyz.suonan.myfolder_sever.file.*;

import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.HashMap;
import java.util.Map;

import static org.junit.jupiter.api.Assertions.*;
import static org.mockito.Mockito.*;
import static org.springframework.test.web.servlet.request.MockMvcRequestBuilders.post;
import static org.springframework.test.web.servlet.result.MockMvcResultMatchers.*;

class BrowserDownloadControllerTest {
    @TempDir Path root;
    private final StorageScopeService scopes = mock(StorageScopeService.class);
    private final Map<String, String> redisValues = new HashMap<>();
    private final ObjectMapper json = new ObjectMapper();
    private MockMvc mvc;
    private StorageScopeService.Scope personal;
    private StorageScopeService.Scope group;

    @BeforeEach
    @SuppressWarnings("unchecked")
    void setUp() {
        var redis = mock(StringRedisTemplate.class);
        ValueOperations<String, String> values = mock(ValueOperations.class);
        when(redis.opsForValue()).thenReturn(values);
        doAnswer(call -> {
            redisValues.put(call.getArgument(0), call.getArgument(1));
            return null;
        }).when(values).set(anyString(), anyString(), eq(Duration.ofSeconds(60)));
        when(values.getAndDelete(anyString())).thenAnswer(call -> redisValues.remove((String)call.getArgument(0)));
        var jwt = mock(JwtGen.class);
        when(jwt.verifyJwt("fixture")).thenReturn(true);
        when(jwt.subject("fixture")).thenReturn("alice");
        var paths = new StoragePathResolver(root.toString());
        personal = new StorageScopeService.Scope("PRIVATE", "alice", paths.privateRoot("alice"));
        group = new StorageScopeService.Scope("GROUP", "lab", paths.groupRoot("lab"));
        when(scopes.resolve("alice", "PRIVATE", null, null, false)).thenReturn(personal);
        when(scopes.resolve("alice", "GROUP", "lab", null, false)).thenReturn(group);
        var downloads = new BrowserDownloadController(new RequestIdentity(jwt), scopes,
                new FileStorageService(paths, null, null),
                new DirectoryDownloadService(new FileZipService(), paths, scopes), new DownloadTickets(redis, json));
        mvc = MockMvcBuilders.standaloneSetup(downloads).setControllerAdvice(new FileExceptionHandler()).build();
    }

    String issue(String scope, String path, boolean folder) throws Exception {
        String body = mvc.perform(post("/file/download-ticket")
                        .header("Authorization", "fixture").header("X-Storage-Scope", scope)
                        .header("X-Storage-Scope-Id", "lab").param("owner", "mallory")
                        .contentType(MediaType.APPLICATION_JSON)
                        .content(json.writeValueAsBytes(new BrowserDownloadController.Selection(path, folder))))
                .andExpect(status().isOk()).andExpect(header().string("Cache-Control", "no-store"))
                .andReturn().getResponse().getContentAsString();
        String ticket = json.readTree(body).get("ticket").asText();
        assertTrue(ticket.matches("[A-Za-z0-9_-]{43}"));
        assertFalse(redisValues.keySet().iterator().next().contains(ticket));
        assertFalse(redisValues.values().iterator().next().contains("fixture"));
        return ticket;
    }

    @Test
    void nativeDownloadBindsPrivateUserAndPathAndRejectsReplay() throws Exception {
        byte[] bytes = new byte[65537];
        new java.util.Random(42).nextBytes(bytes);
        Files.write(personal.root().resolve("资料 A.bin"), bytes);
        String ticket = issue("PRIVATE", "资料 A.bin", false);
        var response = mvc.perform(post("/file/download-content").contentType(MediaType.APPLICATION_FORM_URLENCODED)
                        .param("ticket", ticket).param("path", "other").header("X-Storage-Scope", "GROUP"))
                .andExpect(status().isOk()).andExpect(request().asyncNotStarted())
                .andExpect(header().string("Content-Length", "65537"))
                .andExpect(content().bytes(bytes)).andReturn().getResponse();
        assertEquals("资料 A.bin", ContentDisposition.parse(response.getHeader("Content-Disposition")).getFilename());
        mvc.perform(post("/file/download-content").contentType(MediaType.APPLICATION_FORM_URLENCODED)
                .param("ticket", ticket)).andExpect(status().isGone());
        verify(scopes, times(2)).authorizePath(personal, "alice", "资料 A.bin", false);
    }

    @Test
    void groupFolderIsReauthorizedBeforeWriting() throws Exception {
        Files.createDirectories(group.root().resolve("docs"));
        String ticket = issue("GROUP", "docs", true);
        doThrow(new FileOperationException(HttpStatus.FORBIDDEN, "DENIED", "denied"))
                .when(scopes).authorizePath(group, "alice", "docs", false);
        mvc.perform(post("/file/download-content").contentType(MediaType.APPLICATION_FORM_URLENCODED)
                .param("ticket", ticket)).andExpect(status().isForbidden());
        assertTrue(redisValues.isEmpty());
    }

    @Test
    void noGrantForAnonymousMissingOrUnsafePaths() throws Exception {
        mvc.perform(post("/file/download-ticket").contentType(MediaType.APPLICATION_JSON)
                .content("{\"path\":\"a\"}")).andExpect(status().isUnauthorized());
        for (String path : new String[]{"../outside", "missing"}) {
            mvc.perform(post("/file/download-ticket").contentType(MediaType.APPLICATION_JSON)
                    .header("Authorization", "fixture").header("X-Storage-Scope", "PRIVATE")
                    .content(json.writeValueAsBytes(new BrowserDownloadController.Selection(path, false))))
                    .andExpect(status().is4xxClientError());
        }
        assertTrue(redisValues.isEmpty());
    }
}
