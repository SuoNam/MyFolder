package xyz.suonan.myfolder_sever.file;

import jakarta.servlet.http.HttpServletResponse;
import org.springframework.http.ContentDisposition;
import org.springframework.http.HttpHeaders;
import org.springframework.http.HttpStatus;
import org.springframework.stereotype.Service;
import xyz.suonan.myfolder_sever.Utils.FileZipService;
import xyz.suonan.myfolder_sever.auth.AuthException;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;

@Service
public class DirectoryDownloadService {
    private final FileZipService zip;
    private final StoragePathResolver paths;
    private final StorageScopeService scopes;

    public DirectoryDownloadService(FileZipService zip, StoragePathResolver paths, StorageScopeService scopes) {
        this.zip = zip;
        this.paths = paths;
        this.scopes = scopes;
    }

    public Path resolve(StorageScopeService.Scope scope, String account, String path) {
        scopes.authorizePath(scope, account, path, false);
        Path source = paths.resolveExisting(scope.root(), path);
        // An in-scope symlink can still alias a directory with a different group ACL.
        Path root = scope.root().toAbsolutePath().normalize();
        for (Path cursor = source; cursor != null && cursor.startsWith(root); cursor = cursor.getParent()) {
            if (Files.isSymbolicLink(cursor)) {
                throw new FileOperationException(HttpStatus.FORBIDDEN, "INVALID_PATH", "不能通过符号链接下载目录");
            }
        }
        if (!Files.isDirectory(source, LinkOption.NOFOLLOW_LINKS)) {
            throw new FileOperationException(HttpStatus.BAD_REQUEST, "NOT_A_DIRECTORY", "请求路径不是目录");
        }
        return source;
    }

    public void send(StorageScopeService.Scope scope, String account, String path,
                     HttpServletResponse response) throws IOException {
        Path source = resolve(scope, account, path);
        String name = source.getFileName() == null ? "files.zip" : source.getFileName() + ".zip";
        response.setContentType("application/zip");
        response.setHeader(HttpHeaders.CONTENT_DISPOSITION,
                ContentDisposition.attachment().filename(name, StandardCharsets.UTF_8).build().toString());
        response.setHeader(HttpHeaders.ACCESS_CONTROL_EXPOSE_HEADERS, HttpHeaders.CONTENT_DISPOSITION);
        response.setHeader(HttpHeaders.CACHE_CONTROL, "no-store");
        response.setHeader("X-Accel-Buffering", "no");
        // Start the native download before walking the tree. Synchronous servlet I/O
        // avoids the async request deadline without changing unrelated endpoints.
        response.flushBuffer();
        zip.streamFolder(source, response.getOutputStream(), directory -> {
            if (!"GROUP".equals(scope.type())) return true;
            try {
                scopes.authorizePath(scope, account, paths.relative(scope.root(), directory), false);
                return true;
            } catch (AuthException denied) {
                if ("FOLDER_ACCESS_DENIED".equals(denied.code())) return false;
                throw denied;
            }
        });
    }
}
