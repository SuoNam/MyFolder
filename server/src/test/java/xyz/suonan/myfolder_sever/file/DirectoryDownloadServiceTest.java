package xyz.suonan.myfolder_sever.file;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.springframework.http.ContentDisposition;
import org.springframework.http.HttpHeaders;
import org.springframework.http.HttpStatus;
import org.springframework.mock.web.MockHttpServletResponse;
import org.springframework.test.web.servlet.setup.MockMvcBuilders;
import xyz.suonan.myfolder_sever.Controller.DirectoryHttpController;
import xyz.suonan.myfolder_sever.Utils.FileZipService;
import xyz.suonan.myfolder_sever.auth.AuthException;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

import static org.junit.jupiter.api.Assertions.*;
import static org.junit.jupiter.api.Assumptions.assumeTrue;
import static org.mockito.Mockito.*;
import static org.springframework.test.web.servlet.request.MockMvcRequestBuilders.get;
import static org.springframework.test.web.servlet.result.MockMvcResultMatchers.request;
import static org.springframework.test.web.servlet.result.MockMvcResultMatchers.status;

class DirectoryDownloadServiceTest {
    @TempDir Path root;
    private final StorageScopeService scopes = mock(StorageScopeService.class);
    private final FileZipService zip = new FileZipService();

    private DirectoryDownloadService service() {
        return new DirectoryDownloadService(zip, new StoragePathResolver(root.toString()), scopes);
    }

    @Test
    void oldEndpointStreamsSynchronousZipWithUtf8NameAndEmptyDirectory() throws Exception {
        var scope = new StorageScopeService.Scope("PRIVATE", "alice", root);
        var identity = mock(RequestIdentity.class);
        when(identity.optional(any())).thenReturn("alice");
        when(scopes.resolve("alice", null, null, null, false)).thenReturn(scope);
        Files.createDirectories(root.resolve("中文 空格/empty"));
        Files.writeString(root.resolve("中文 空格/hello.txt"), "你好");
        var mvc = MockMvcBuilders.standaloneSetup(new DirectoryHttpController(service(), scopes, identity)).build();
        var response = mvc.perform(get("/directory/downloaddirectory").param("directoryPathS", "中文 空格"))
                .andExpect(status().isOk()).andExpect(request().asyncNotStarted()).andReturn().getResponse();
        assertEquals("no", response.getHeader("X-Accel-Buffering"));
        assertEquals("中文 空格.zip", ContentDisposition.parse(response.getHeader(HttpHeaders.CONTENT_DISPOSITION)).getFilename());
        assertEquals(Map.of("empty/", "", "hello.txt", "你好"), entries(response));
    }

    @Test
    void groupChecksEachDirectoryBeforeIncludingItAndCommitsHeadersBeforeTraversal() throws Exception {
        var scope = new StorageScopeService.Scope("GROUP", "group", root);
        Files.createDirectories(root.resolve("docs/private/hidden"));
        Files.writeString(root.resolve("docs/private/hidden/no.txt"), "hidden");
        Files.createDirectory(root.resolve("docs/read"));
        Files.writeString(root.resolve("docs/read/one.txt"), "one");
        Files.writeString(root.resolve("docs/read/two.txt"), "two");
        var response = new MockHttpServletResponse();
        doAnswer(call -> {
            assertTrue(response.isCommitted(), "do not wait for a whole ZIP before sending headers");
            throw new AuthException(HttpStatus.FORBIDDEN, "FOLDER_ACCESS_DENIED", "denied");
        }).when(scopes).authorizePath(scope, "alice", "docs/private", false);
        service().send(scope, "alice", "docs", response);
        assertEquals(Map.of("read/", "", "read/one.txt", "one", "read/two.txt", "two"), entries(response));
        verify(scopes).authorizePath(scope, "alice", "docs", false);
        verify(scopes).authorizePath(scope, "alice", "docs/read", false);
        verify(scopes).authorizePath(scope, "alice", "docs/private", false);
        verifyNoMoreInteractions(scopes);
    }

    @Test
    void authorizationIsRepeatedBeforeStartingResponseAndEmptyRootProducesAnArchive() throws Exception {
        var scope = new StorageScopeService.Scope("GROUP", "group", root);
        var response = new MockHttpServletResponse();
        service().send(scope, "alice", "", response);
        assertTrue(response.getContentAsByteArray().length >= 22);
        assertTrue(entries(response).isEmpty());
        doThrow(new AuthException(HttpStatus.FORBIDDEN, "FOLDER_ACCESS_DENIED", "denied"))
                .when(scopes).authorizePath(scope, "alice", "", false);
        var denied = new MockHttpServletResponse();
        assertThrows(AuthException.class, () -> service().send(scope, "alice", "", denied));
        assertFalse(denied.isCommitted());
    }

    @Test
    void disconnectStopsWritingAtTheFirstEntryWithoutTryingToFinishTheArchive() throws IOException {
        Files.writeString(root.resolve("one"), "one");
        AtomicInteger attempts = new AtomicInteger();
        OutputStream disconnected = new OutputStream() {
            @Override public void write(int value) throws IOException {
                attempts.incrementAndGet();
                throw new IOException("disconnected");
            }
        };
        IOException failure = assertThrows(IOException.class, () -> zip.streamFolder(root, disconnected, dir -> true));
        assertEquals("disconnected", failure.getMessage());
        assertEquals(1, attempts.get());
    }

    @Test
    void symlinksDoNotExposeFilesOrAliasAnAuthorizedDirectory() throws IOException {
        var scope = new StorageScopeService.Scope("PRIVATE", "alice", root);
        Files.createDirectory(root.resolve("folder"));
        Files.createDirectories(root.resolve("hidden/nested"));
        Files.writeString(root.resolve("hidden/secret"), "hidden");
        try {
            Files.createSymbolicLink(root.resolve("folder/alias"), root.resolve("hidden"));
            Files.createSymbolicLink(root.resolve("folder/link"), root.resolve("hidden/secret"));
        } catch (IOException | UnsupportedOperationException unavailable) {
            assumeTrue(false, "symlinks unavailable: " + unavailable);
        }
        var response = new MockHttpServletResponse();
        service().send(scope, "alice", "folder", response);
        assertTrue(entries(response).isEmpty());
        assertThrows(FileOperationException.class, () -> service().resolve(scope, "alice", "folder/alias/nested"));
    }

    private static Map<String, String> entries(MockHttpServletResponse response) throws IOException {
        Map<String, String> entries = new HashMap<>();
        try (ZipInputStream input = new ZipInputStream(new ByteArrayInputStream(response.getContentAsByteArray()))) {
            ZipEntry entry;
            while ((entry = input.getNextEntry()) != null) {
                entries.put(entry.getName(), new String(input.readAllBytes(), StandardCharsets.UTF_8));
            }
        }
        return entries;
    }
}
