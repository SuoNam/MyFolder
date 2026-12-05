package xyz.suonan.myfolder_sever.file;

import com.sun.net.httpserver.HttpServer;
import org.junit.jupiter.api.Test;
import org.springframework.core.io.ByteArrayResource;
import org.springframework.http.HttpStatus;
import org.springframework.mock.web.MockHttpServletRequest;
import xyz.suonan.myfolder_sever.Controller.OfficePreviewController;

import java.io.IOException;
import java.net.InetSocketAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

import static org.junit.jupiter.api.Assertions.*;
import static org.mockito.Mockito.*;

class OfficePreviewTest {
    @Test void postsSupportedFormatsToLoopbackAndRejectsInvalidResponses() throws IOException {
        byte[] pdf = "%PDF-1.7\npreview fixture".getBytes(StandardCharsets.US_ASCII);
        var requests = new CopyOnWriteArrayList<String>();
        HttpServer server = HttpServer.create(new InetSocketAddress("127.0.0.1", 0), 0);
        server.createContext("/forms/libreoffice/convert", exchange -> {
            try {
                String form = new String(exchange.getRequestBody().readAllBytes(), StandardCharsets.US_ASCII);
                requests.add(exchange.getRequestMethod() + " " + exchange.getRequestHeaders().getFirst("Content-Type") + "\n" + form);
                if (form.contains("bad fixture")) {
                    exchange.getResponseHeaders().set("Content-Type", "text/html");
                } else {
                    exchange.getResponseHeaders().set("Content-Type", "application/pdf");
                }
                exchange.sendResponseHeaders(200, pdf.length);
                exchange.getResponseBody().write(pdf);
            } finally {
                exchange.close();
            }
        });
        server.start();
        try {
            var service = new OfficePreviewService(server.getAddress().getPort());
            List<String> extensions = List.of("doc", "docx", "ppt", "pptx");
            for (String ext : extensions) {
                assertArrayEquals(pdf, service.convert(resource("private-file." + ext.toUpperCase(java.util.Locale.ROOT), "original fixture")));
            }
            for (int i = 0; i < extensions.size(); i++) {
                assertTrue(requests.get(i).startsWith("POST multipart/form-data; boundary="));
                assertTrue(requests.get(i).contains("name=\"files\"; filename=\"document." + extensions.get(i) + "\""));
                assertTrue(requests.get(i).contains("original fixture"));
                assertFalse(requests.get(i).contains("private-file"));
            }
            assertStatus(HttpStatus.UNPROCESSABLE_ENTITY, () -> service.convert(resource("bad.doc", "bad fixture")));
            assertStatus(HttpStatus.UNSUPPORTED_MEDIA_TYPE, () -> service.convert(resource("source.html", "not office")));
            assertStatus(HttpStatus.SERVICE_UNAVAILABLE, () -> new OfficePreviewService(0).convert(resource("word.doc", "disabled")));
        } finally {
            server.stop(0);
        }
    }

    @Test void oversizedSourceIsRejectedBeforeOpeningTheConverter() {
        var huge = new ByteArrayResource(new byte[0]) {
            @Override public long contentLength() { return OfficePreviewService.SOURCE_LIMIT + 1L; }
            @Override public String getFilename() { return "huge.ppt"; }
        };
        assertStatus(HttpStatus.PAYLOAD_TOO_LARGE, () -> new OfficePreviewService(1).convert(huge));
    }

    @Test void requiresLoginAndIgnoresForgedPrivateOwnerBeforeConverting() {
        var storage = mock(FileStorageService.class);
        var scopes = mock(StorageScopeService.class);
        var identity = mock(RequestIdentity.class);
        var converter = mock(OfficePreviewService.class);
        var controller = new OfficePreviewController(storage, scopes, identity, converter);
        var request = new MockHttpServletRequest();
        request.addHeader("X-Storage-Scope", "PRIVATE");
        request.addHeader("X-Storage-Scope-Id", "other-account");
        when(identity.required(request)).thenThrow(new FileOperationException(HttpStatus.UNAUTHORIZED, "UNAUTHORIZED", "login"));
        assertStatus(HttpStatus.UNAUTHORIZED, () -> controller.preview("file.pptx", request));
        verifyNoInteractions(scopes, storage, converter);
        doReturn("alice").when(identity).required(request);
        var scope = new StorageScopeService.Scope("PRIVATE", "alice", Path.of("alice"));
        when(scopes.resolve("alice", "PRIVATE", null, null, false)).thenReturn(scope);
        when(storage.download(scope.root(), "file.pptx")).thenReturn(resource("file.pptx", "payload"));
        when(converter.convert(any())).thenReturn(new byte[]{1, 2});
        var response = controller.preview("file.pptx", request);
        verify(scopes).authorizePath(scope, "alice", "file.pptx", false);
        assertEquals("application/pdf", response.getHeaders().getContentType().toString());
        assertEquals("no-store", response.getHeaders().getCacheControl());
    }

    private static ByteArrayResource resource(String filename, String text) {
        return new ByteArrayResource(text.getBytes(StandardCharsets.US_ASCII)) {
            @Override public String getFilename() { return filename; }
        };
    }

    private static void assertStatus(HttpStatus status, org.junit.jupiter.api.function.Executable op) {
        assertEquals(status, assertThrows(FileOperationException.class, op).getStatus());
    }
}
