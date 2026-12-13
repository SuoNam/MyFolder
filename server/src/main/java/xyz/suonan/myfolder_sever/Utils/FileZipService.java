package xyz.suonan.myfolder_sever.Utils;

import org.springframework.stereotype.Component;

import java.io.*;
import java.nio.file.*;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.function.Predicate;
import java.util.zip.*;

@Component
public class FileZipService {

    public void zipFolder(Path sourceDirPath, Path zipFilePath) throws IOException {
        try (OutputStream output = Files.newOutputStream(zipFilePath)) {
            streamFolder(sourceDirPath, output, directory -> true);
        }
    }

    /** The caller owns the output and has already authorized the root directory. */
    public void streamFolder(Path source, OutputStream output, Predicate<Path> allowDirectory) throws IOException {
        try (ZipOutputStream zip = new ZipOutputStream(new BufferedOutputStream(output, 64 * 1024)) {
            // Only finish on success: close() would otherwise add a valid central
            // directory to a partial download after a read error or cancellation.
            @Override public void close() { def.end(); }
        }) {
            zip.setLevel(Deflater.BEST_SPEED);
            Files.walkFileTree(source, new SimpleFileVisitor<>() {
                private boolean first = true;

                private void begin(Path path, boolean directory) throws IOException {
                    String name = source.relativize(path).toString().replace(File.separatorChar, '/');
                    zip.putNextEntry(new ZipEntry(name + (directory ? "/" : "")));
                    if (first) {
                        zip.flush();
                        first = false;
                    }
                }

                @Override
                public FileVisitResult preVisitDirectory(Path directory, BasicFileAttributes attrs) throws IOException {
                    if (directory.equals(source)) return FileVisitResult.CONTINUE;
                    if (!portableName(directory) || !allowDirectory.test(directory)) return FileVisitResult.SKIP_SUBTREE;
                    begin(directory, true);
                    zip.closeEntry();
                    return FileVisitResult.CONTINUE;
                }

                @Override
                public FileVisitResult visitFile(Path file, BasicFileAttributes attrs) throws IOException {
                    if (!attrs.isRegularFile() || !portableName(file)) return FileVisitResult.CONTINUE;
                    try (InputStream input = Files.newInputStream(file, LinkOption.NOFOLLOW_LINKS)) {
                        begin(file, false);
                        input.transferTo(zip);
                        zip.closeEntry();
                    }
                    return FileVisitResult.CONTINUE;
                }
            });
            zip.finish();
            zip.flush();
        }
    }

    private static boolean portableName(Path path) {
        String name = path.getFileName().toString();
        // A literal backslash on Unix is a path separator in Windows ZIP readers.
        return name.indexOf('\\') < 0 && !(name.length() > 1 && name.charAt(1) == ':');
    }

    public void unzip(Path zipFilePath, Path destDir) throws IOException {
        File dir = destDir.toFile();
        if (!dir.exists()) dir.mkdirs();

        try (
                FileInputStream fis = new FileInputStream(zipFilePath.toFile());
                ZipInputStream zis = new ZipInputStream(fis)
        ) {
            ZipEntry entry;
            while ((entry = zis.getNextEntry()) != null) {
                File newFile = Paths.get(destDir.toString(), entry.getName()).toFile();
                if (entry.isDirectory()) {
                    newFile.mkdirs();
                } else {
                    new File(newFile.getParent()).mkdirs();
                    try (FileOutputStream fos = new FileOutputStream(newFile)) {
                        byte[] buffer = new byte[1024];
                        int len;
                        while ((len = zis.read(buffer)) > 0) {
                            fos.write(buffer, 0, len);
                        }
                    }
                }
                zis.closeEntry();
            }
        }
    }
}
