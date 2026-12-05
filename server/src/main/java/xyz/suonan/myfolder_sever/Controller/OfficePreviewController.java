package xyz.suonan.myfolder_sever.Controller;

import io.swagger.v3.oas.annotations.Operation;
import io.swagger.v3.oas.annotations.security.SecurityRequirement;
import jakarta.servlet.http.HttpServletRequest;
import org.springframework.http.CacheControl;
import org.springframework.http.MediaType;
import org.springframework.http.ResponseEntity;
import org.springframework.web.bind.annotation.*;
import xyz.suonan.myfolder_sever.Config.OpenApiConfig;
import xyz.suonan.myfolder_sever.file.FileStorageService;
import xyz.suonan.myfolder_sever.file.OfficePreviewService;
import xyz.suonan.myfolder_sever.file.RequestIdentity;
import xyz.suonan.myfolder_sever.file.StorageScopeService;

@RestController
@RequestMapping("/file")
public class OfficePreviewController {
    private final FileStorageService storage;
    private final StorageScopeService scopes;
    private final RequestIdentity identity;
    private final OfficePreviewService previews;

    public OfficePreviewController(FileStorageService storage, StorageScopeService scopes,
                                   RequestIdentity identity, OfficePreviewService previews) {
        this.storage = storage;
        this.scopes = scopes;
        this.identity = identity;
        this.previews = previews;
    }

    @GetMapping("/previewpdf")
    @Operation(summary = "将旧版 Word 或 PowerPoint 转为静态 PDF 预览")
    @SecurityRequirement(name = OpenApiConfig.JWT_SCHEME)
    public ResponseEntity<byte[]> preview(@RequestParam String filePathS, HttpServletRequest request) {
        String account = identity.required(request);
        String scopeType = request.getHeader("X-Storage-Scope");
        // This endpoint has no public-owner mode. A PRIVATE scope must stay
        // bound to the authenticated account, regardless of client headers.
        String group = scopeType != null && "GROUP".equalsIgnoreCase(scopeType.trim())
                ? request.getHeader("X-Storage-Scope-Id") : null;
        var scope = scopes.resolve(account, scopeType, group, null, false);
        scopes.authorizePath(scope, account, filePathS, false);
        byte[] pdf = previews.convert(storage.download(scope.root(), filePathS));
        return ResponseEntity.ok().contentType(MediaType.APPLICATION_PDF).contentLength(pdf.length)
                .cacheControl(CacheControl.noStore()).header("X-Content-Type-Options", "nosniff").body(pdf);
    }
}
