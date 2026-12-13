package xyz.suonan.myfolder_sever.Controller;

import io.swagger.v3.oas.annotations.Operation;
import io.swagger.v3.oas.annotations.tags.Tag;
import jakarta.servlet.http.HttpServletRequest;
import jakarta.servlet.http.HttpServletResponse;
import org.springframework.web.bind.annotation.GetMapping;
import org.springframework.web.bind.annotation.RequestMapping;
import org.springframework.web.bind.annotation.RequestParam;
import org.springframework.web.bind.annotation.RestController;
import xyz.suonan.myfolder_sever.file.DirectoryDownloadService;
import xyz.suonan.myfolder_sever.file.RequestIdentity;
import xyz.suonan.myfolder_sever.file.StorageScopeService;

import java.io.IOException;

@RequestMapping("/directory")
@RestController
@Tag(name = "Directory download", description = "目录 ZIP 下载；旧版目录上传协议已停用")
public class DirectoryHttpController {
    private final DirectoryDownloadService downloads;
    private final StorageScopeService scopes;
    private final RequestIdentity identity;

    public DirectoryHttpController(DirectoryDownloadService downloads,
                                   StorageScopeService scopes, RequestIdentity identity) {
        this.downloads = downloads;
        this.scopes = scopes;
        this.identity = identity;
    }

    @GetMapping("/downloaddirectory")
    @Operation(summary = "下载目录 ZIP")
    public void download(@RequestParam String directoryPathS, @RequestParam(required = false) String owner,
                         HttpServletRequest request, HttpServletResponse response) throws IOException {
        String account = identity.optional(request);
        var scope = scopes.resolve(account, request.getHeader("X-Storage-Scope"),
                request.getHeader("X-Storage-Scope-Id"), owner, false);
        downloads.send(scope, account, directoryPathS, response);
    }
}
