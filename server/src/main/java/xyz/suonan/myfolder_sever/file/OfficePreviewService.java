package xyz.suonan.myfolder_sever.file;

import org.springframework.beans.factory.annotation.Value;
import org.springframework.core.io.Resource;
import org.springframework.http.HttpStatus;
import org.springframework.stereotype.Service;

import java.io.IOException;
import java.net.HttpURLConnection;
import java.net.Proxy;
import java.net.SocketTimeoutException;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.Set;
import java.util.UUID;
import java.util.concurrent.Semaphore;

@Service
public class OfficePreviewService {
    static final int SOURCE_LIMIT = 16 * 1024 * 1024;
    static final int PDF_LIMIT = 32 * 1024 * 1024;
    private static final Set<String> TYPES = Set.of("doc", "docx", "ppt", "pptx");
    private final URI endpoint;
    private final Semaphore conversions = new Semaphore(2);

    public OfficePreviewService(@Value("${myfolder.office-preview.port:0}") int port) {
        if (port < 0 || port > 65535) throw new IllegalArgumentException("Invalid Office preview port");
        // The optional converter is self-hosted, on this machine only. Never forward
        // source files, cookies or credentials to a URL chosen by a browser request.
        endpoint = port == 0 ? null : URI.create("http://127.0.0.1:" + port + "/forms/libreoffice/convert");
    }

    public byte[] convert(Resource source) {
        String filename = source.getFilename();
        int dot = filename == null ? -1 : filename.lastIndexOf('.');
        String extension = dot < 0 ? "" : filename.substring(dot + 1).toLowerCase(Locale.ROOT);
        if (!TYPES.contains(extension)) {
            throw error(HttpStatus.UNSUPPORTED_MEDIA_TYPE, "OFFICE_PREVIEW_FORMAT", "不支持转换此文件格式");
        }
        if (endpoint == null || !conversions.tryAcquire()) throw unavailable();
        HttpURLConnection connection = null;
        try {
            if (source.contentLength() > SOURCE_LIMIT) throw tooLarge();
            byte[] input;
            try (var body = source.getInputStream()) {
                input = body.readNBytes(SOURCE_LIMIT + 1);
            }
            if (input.length > SOURCE_LIMIT) throw tooLarge();
            if (input.length == 0) throw invalidDocument();

            String boundary = "myfolder-" + UUID.randomUUID();
            byte[] prefix = ("--" + boundary + "\r\nContent-Disposition: form-data; name=\"files\"; filename=\"document."
                    + extension + "\"\r\nContent-Type: application/octet-stream\r\n\r\n").getBytes(StandardCharsets.US_ASCII);
            byte[] suffix = ("\r\n--" + boundary + "--\r\n").getBytes(StandardCharsets.US_ASCII);

            connection = (HttpURLConnection) endpoint.toURL().openConnection(Proxy.NO_PROXY);
            connection.setConnectTimeout(2_000);
            connection.setReadTimeout(24_000);
            connection.setInstanceFollowRedirects(false);
            connection.setRequestMethod("POST");
            connection.setDoOutput(true);
            connection.setRequestProperty("Content-Type", "multipart/form-data; boundary=" + boundary);
            connection.setFixedLengthStreamingMode(prefix.length + input.length + suffix.length);
            try (var body = connection.getOutputStream()) {
                body.write(prefix);
                body.write(input);
                body.write(suffix);
            }
            int status = connection.getResponseCode();
            if (status == 413) throw tooLarge();
            if (status == 400 || status == 422) throw invalidDocument();
            if (status == 504) throw timedOut();
            if (status != 200) throw unavailable();
            String contentType = connection.getContentType();
            if (contentType == null || !contentType.split(";", 2)[0].strip().equalsIgnoreCase("application/pdf")) {
                throw invalidDocument();
            }
            if (connection.getContentLengthLong() > PDF_LIMIT) throw tooLarge();
            try (var body = connection.getInputStream()) {
                byte[] pdf = body.readNBytes(PDF_LIMIT + 1);
                if (pdf.length > PDF_LIMIT) throw tooLarge();
                if (pdf.length < 5 || !new String(pdf, 0, 5, StandardCharsets.US_ASCII).equals("%PDF-")) {
                    throw invalidDocument();
                }
                return pdf;
            }
        } catch (SocketTimeoutException exception) {
            throw timedOut();
        } catch (IOException exception) {
            throw unavailable();
        } finally {
            if (connection != null) connection.disconnect();
            conversions.release();
        }
    }

    private static FileOperationException tooLarge() {
        return error(HttpStatus.PAYLOAD_TOO_LARGE, "OFFICE_PREVIEW_TOO_LARGE", "Office 文件或转换后的 PDF 超出预览大小");
    }

    private static FileOperationException invalidDocument() {
        return error(HttpStatus.UNPROCESSABLE_ENTITY, "OFFICE_PREVIEW_INVALID", "无法转换此 Office 文件");
    }

    private static FileOperationException unavailable() {
        return error(HttpStatus.SERVICE_UNAVAILABLE, "OFFICE_PREVIEW_UNAVAILABLE", "Office 预览服务暂不可用");
    }

    private static FileOperationException timedOut() {
        return error(HttpStatus.GATEWAY_TIMEOUT, "OFFICE_PREVIEW_TIMEOUT", "Office 预览转换超时");
    }

    private static FileOperationException error(HttpStatus status, String code, String message) {
        return new FileOperationException(status, code, message);
    }
}
