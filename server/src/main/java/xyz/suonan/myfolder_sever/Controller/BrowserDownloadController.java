package xyz.suonan.myfolder_sever.Controller;

import io.swagger.v3.oas.annotations.security.SecurityRequirement;
import jakarta.servlet.http.HttpServletRequest;
import jakarta.servlet.http.HttpServletResponse;
import org.springframework.http.ContentDisposition;
import org.springframework.http.HttpHeaders;
import org.springframework.http.HttpStatus;
import org.springframework.http.MediaType;
import org.springframework.web.bind.annotation.*;
import xyz.suonan.myfolder_sever.Config.OpenApiConfig;
import xyz.suonan.myfolder_sever.Utils.SafeRelativePath;
import xyz.suonan.myfolder_sever.auth.DownloadTickets;
import xyz.suonan.myfolder_sever.file.*;

import java.io.IOException;
import java.nio.charset.StandardCharsets;

@RestController
@RequestMapping("/file")
public class BrowserDownloadController {
    public record Selection(String path, boolean directory) {}
    public record Ticket(String ticket) {}

    private final RequestIdentity identity;
    private final StorageScopeService scopes;
    private final FileStorageService files;
    private final DirectoryDownloadService directories;
    private final DownloadTickets tickets;

    public BrowserDownloadController(RequestIdentity identity, StorageScopeService scopes, FileStorageService files,
                                     DirectoryDownloadService directories, DownloadTickets tickets) {
        this.identity = identity;
        this.scopes = scopes;
        this.files = files;
        this.directories = directories;
        this.tickets = tickets;
    }

    @PostMapping("/download-ticket")
    @SecurityRequirement(name = OpenApiConfig.JWT_SCHEME)
    public Ticket create(@RequestBody Selection selection, HttpServletRequest request, HttpServletResponse response)
            throws IOException {
        String account = identity.required(request);
        String type = request.getHeader("X-Storage-Scope");
        boolean group = type != null && "GROUP".equalsIgnoreCase(type.trim());
        String groupId = group ? request.getHeader("X-Storage-Scope-Id") : null;
        if (group && (groupId == null || groupId.isBlank())) {
            throw new FileOperationException(HttpStatus.BAD_REQUEST, "GROUP_REQUIRED", "请选择群组。");
        }
        // Private downloads cannot select another user's storage via an owner or scope header.
        var scope = scopes.resolve(account, type, groupId, null, false);
        String path;
        try {
            path = selection.directory() && "".equals(selection.path()) ? "" : SafeRelativePath.normalize(selection.path());
        } catch (IllegalArgumentException e) {
            throw new FileOperationException(HttpStatus.BAD_REQUEST, "INVALID_PATH", "下载路径无效。");
        }
        if (selection.directory()) {
            directories.resolve(scope, account, path);
        } else {
            scopes.authorizePath(scope, account, path, false);
            files.download(scope.root(), path);
        }
        response.setHeader(HttpHeaders.CACHE_CONTROL, "no-store");
        return new Ticket(tickets.issue(new DownloadTickets.Grant(account, groupId, path, selection.directory())));
    }

    @PostMapping(value = "/download-content", consumes = MediaType.APPLICATION_FORM_URLENCODED_VALUE)
    public void download(@RequestParam String ticket, HttpServletRequest request, HttpServletResponse response)
            throws IOException {
        if (request.getQueryString() != null) {
            throw new FileOperationException(HttpStatus.BAD_REQUEST, "INVALID_DOWNLOAD", "下载凭证必须通过表单提交。");
        }
        var grant = tickets.redeem(ticket);
        var scope = scopes.resolve(grant.account(), grant.groupId() == null ? "PRIVATE" : "GROUP",
                grant.groupId(), null, false);
        response.setHeader(HttpHeaders.CACHE_CONTROL, "private, no-store");
        response.setHeader("X-Content-Type-Options", "nosniff");
        response.setHeader("X-Accel-Buffering", "no");
        if (grant.directory()) {
            directories.send(scope, grant.account(), grant.path(), response);
            return;
        }
        scopes.authorizePath(scope, grant.account(), grant.path(), false);
        var file = files.download(scope.root(), grant.path());
        String name = file.getFilename() == null ? "download" : file.getFilename();
        response.setContentType(MediaType.APPLICATION_OCTET_STREAM_VALUE);
        response.setHeader(HttpHeaders.CONTENT_DISPOSITION, ContentDisposition.attachment()
                .filename(name, StandardCharsets.UTF_8).build().toString());
        try (var input = file.getInputStream()) {
            response.setContentLengthLong(file.contentLength());
            response.flushBuffer();
            input.transferTo(response.getOutputStream());
        }
    }
}
