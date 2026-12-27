package com.nfsu2.androidevolved;

import java.io.*;
import java.lang.reflect.Constructor;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.zip.*;

/**
 * Bounded driver package extraction and ELF64 validation (.zip, .adpkg.zip, .wcp/.tar.xz, .tar.gz, .tar,
 * and standalone .so libraries). No Android dependencies so packages can be tested on the host JVM.
 */
final class DriverArchive {
    private static final long LIMIT = 256L * 1024 * 1024;
    private static final int MAX_ENTRIES = 1024;

    static final class ElfInfo {
        final boolean glibc;
        final boolean vulkanEntry;
        ElfInfo(boolean glibc, boolean vulkanEntry) {
            this.glibc = glibc;
            this.vulkanEntry = vulkanEntry;
        }
    }

    static void extract(InputStream input, File root) throws IOException {
        extract(input, root, null);
    }

    static void extract(InputStream input, File root, String sourceName) throws IOException {
        BufferedInputStream in = new BufferedInputStream(input, 65536);
        in.mark(16);
        byte[] magic = new byte[8];
        int read = readUpTo(in, magic, magic.length);
        in.reset();
        if (read <= 0) throw new IOException("El archivo del driver está vacío.");

        if (read >= 4 && magic[0] == 0x7F && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') {
            extractSingleLibrary(in, root, sanitizeLibraryName(sourceName));
            return;
        }
        if (read >= 2 && magic[0] == 'M' && magic[1] == 'Z') {
            throw new IOException("Este archivo es un binario de Windows (.dll/.exe), no un driver Vulkan (.so) de Android.");
        }
        if (read >= 4 && magic[0] == 'P' && magic[1] == 'K' && (magic[2] == 3 || magic[2] == 5)) {
            extractZip(in, root);
            return;
        }
        if (read >= 2 && (magic[0] & 0xFF) == 0x1F && (magic[1] & 0xFF) == 0x8B) {
            try (InputStream gz = new GZIPInputStream(in)) {
                extractDecompressedStream(gz, root, sourceName);
            }
            return;
        }
        if (read >= 6 && (magic[0] & 0xFF) == 0xFD && magic[1] == '7' && magic[2] == 'z'
                && magic[3] == 'X' && magic[4] == 'Z' && magic[5] == 0) {
            try (InputStream xz = openXzStream(in)) {
                extractDecompressedStream(xz, root, sourceName);
            }
            return;
        }
        if (read >= 4 && (magic[0] & 0xFF) == 0x28 && (magic[1] & 0xFF) == 0xB5
                && (magic[2] & 0xFF) == 0x2F && (magic[3] & 0xFF) == 0xFD) {
            try (InputStream zst = openZstdStream(in)) {
                extractDecompressedStream(zst, root, sourceName);
            }
            return;
        }
        if (looksLikeTar(in)) {
            extractTar(in, root);
            return;
        }
        throw new IOException("Formato no compatible. Selecciona un driver .zip, .adpkg.zip, .wcp (.tar.xz), .tar.gz o un archivo .so ARM64.");
    }

    private static void extractDecompressedStream(InputStream stream, File root, String sourceName) throws IOException {
        BufferedInputStream in = new BufferedInputStream(stream, 65536);
        in.mark(16);
        byte[] magic = new byte[4];
        int read = readUpTo(in, magic, 4);
        in.reset();
        if (read >= 4 && magic[0] == 0x7F && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') {
            extractSingleLibrary(in, root, sanitizeLibraryName(sourceName));
        } else {
            extractTar(in, root);
        }
    }

    static String sanitizeLibraryName(String sourceName) {
        String base = sourceName == null ? "" : sourceName.trim();
        int slash = Math.max(base.lastIndexOf('/'), base.lastIndexOf('\\'));
        if (slash >= 0) base = base.substring(slash + 1);
        int colon = base.lastIndexOf(':');
        if (colon >= 0) base = base.substring(colon + 1);
        for (String suffix : new String[] {".gz", ".xz", ".zst"}) {
            if (base.toLowerCase(Locale.ROOT).endsWith(suffix))
                base = base.substring(0, base.length() - suffix.length());
        }
        if (base.toLowerCase(Locale.ROOT).endsWith(".so")) {
            base = base.substring(0, base.length() - 3);
        }
        base = base.replaceAll("[^A-Za-z0-9_.+-]", "_");
        while (base.startsWith(".")) base = base.substring(1);
        if (base.isEmpty()) base = "libvulkan_custom";
        if (base.length() > 96) base = base.substring(0, 96);
        return base + ".so";
    }

    private static void extractSingleLibrary(InputStream in, File root, String fileName) throws IOException {
        File target = safeTarget(root, root.getCanonicalPath() + File.separator, fileName);
        copyBounded(in, target, LIMIT / 2, new long[] {0L}, false);
    }

    private static void extractZip(InputStream input, File root) throws IOException {
        String prefix = root.getCanonicalPath() + File.separator;
        Set<String> seen = new HashSet<>();
        long[] total = {0L};
        int entries = 0;
        try (ZipInputStream zip = new ZipInputStream(input)) {
            ZipEntry entry;
            while ((entry = zip.getNextEntry()) != null) {
                if (++entries > MAX_ENTRIES) throw new IOException("El paquete contiene demasiados archivos.");
                String name = normalizeEntryName(entry.getName());
                if (name.isEmpty() || isIgnoredMetadataEntry(name)) continue;
                File file = safeTarget(root, prefix, name);
                if (!seen.add(file.getCanonicalPath()))
                    throw new IOException("El ZIP contiene rutas no válidas o repetidas.");
                if (entry.isDirectory()) {
                    if (!file.isDirectory() && !file.mkdirs()) throw new IOException("No se pudo crear la carpeta.");
                    continue;
                }
                if (!file.getParentFile().isDirectory() && !file.getParentFile().mkdirs())
                    throw new IOException("No se pudo crear la carpeta.");
                copyBounded(zip, file, LIMIT / 2, total, isSmallJsonManifest(file.getName()));
            }
        }
    }

    private static boolean looksLikeTar(BufferedInputStream in) throws IOException {
        in.mark(520);
        byte[] header = new byte[512];
        int read = readUpTo(in, header, 512);
        in.reset();
        return read == 512 && !isAllZero(header) && validTarChecksum(header);
    }

    private static void extractTar(InputStream input, File root) throws IOException {
        String prefix = root.getCanonicalPath() + File.separator;
        Set<String> seen = new HashSet<>();
        long[] total = {0L};
        int entries = 0;
        byte[] header = new byte[512];
        String nextLongName = null;
        boolean sawValidHeader = false;
        while (true) {
            int read = readUpTo(input, header, 512);
            if (read == 0) break;
            if (read < 512) throw new IOException("El archivo TAR/WCP está truncado.");
            if (isAllZero(header)) break;
            if (!validTarChecksum(header)) {
                if (!sawValidHeader) throw new IOException("El paquete TAR/WCP no tiene una cabecera válida.");
                throw new IOException("Cabecera TAR corrupta en el paquete.");
            }
            sawValidHeader = true;
            if (++entries > MAX_ENTRIES) throw new IOException("El paquete contiene demasiados archivos.");

            byte type = header[156];
            long entrySize = parseTarOctal(header, 124, 12);
            if (entrySize < 0 || entrySize > LIMIT / 2 || total[0] + entrySize > LIMIT)
                throw new IOException("El paquete de driver es demasiado grande.");

            if (type == 'L') {
                byte[] nameBytes = readExactBytes(input, (int) entrySize);
                skipTarPadding(input, entrySize);
                int len = nameBytes.length;
                while (len > 0 && nameBytes[len - 1] == 0) len--;
                nextLongName = new String(nameBytes, 0, len, StandardCharsets.UTF_8);
                continue;
            }
            if (type == 'x' || type == 'g') {
                skipExact(input, entrySize);
                skipTarPadding(input, entrySize);
                continue;
            }

            String rawName = nextLongName != null ? nextLongName : parseTarName(header);
            nextLongName = null;
            boolean isDir = type == '5' || rawName.endsWith("/");
            String name = normalizeEntryName(rawName);
            if (name.isEmpty() || isIgnoredMetadataEntry(name)) {
                skipExact(input, entrySize);
                skipTarPadding(input, entrySize);
                continue;
            }
            if (type != 0 && type != '0' && type != '5') {
                throw new IOException("Enlace o entrada especial inesperada en el paquete.");
            }
            File file = safeTarget(root, prefix, name);
            if (isDir) {
                if (!file.isDirectory() && !file.mkdirs()) throw new IOException("No se pudo crear la carpeta.");
                skipExact(input, entrySize);
                skipTarPadding(input, entrySize);
                continue;
            }
            if (!seen.add(file.getCanonicalPath()))
                throw new IOException("El paquete contiene rutas repetidas.");
            if (!file.getParentFile().isDirectory() && !file.getParentFile().mkdirs())
                throw new IOException("No se pudo crear la carpeta.");
            copyExactBounded(input, file, entrySize, total, isSmallJsonManifest(file.getName()));
            skipTarPadding(input, entrySize);
        }
    }

    private static InputStream openXzStream(InputStream in) throws IOException {
        try {
            Class<?> xzClass = Class.forName("org.tukaani.xz.XZInputStream");
            try {
                Constructor<?> ctor = xzClass.getConstructor(InputStream.class, int.class);
                return (InputStream) ctor.newInstance(in, 65536);
            } catch (NoSuchMethodException ignored) {
                Constructor<?> ctor = xzClass.getConstructor(InputStream.class);
                return (InputStream) ctor.newInstance(in);
            }
        } catch (ReflectiveOperationException ignored) {
            return openCliDecompressor(in, new String[] {"xz", "-dc"},
                    "No se pudo descomprimir el paquete XZ (.wcp/.tar.xz).");
        }
    }

    private static InputStream openZstdStream(InputStream in) throws IOException {
        try {
            Class<?> zstdClass = Class.forName("com.github.luben.zstd.ZstdInputStream");
            Constructor<?> ctor = zstdClass.getConstructor(InputStream.class);
            return (InputStream) ctor.newInstance(in);
        } catch (ReflectiveOperationException ignored) {
            return openCliDecompressor(in, new String[] {"zstd", "-dc"},
                    "Este archivo .wcp/.tzst usa compresión Zstandard (Winlator/GameHub). Descomprímelo primero o descarga la variante .zip / .adpkg.zip o el archivo .so para Android.");
        }
    }

    private static InputStream openCliDecompressor(InputStream in, String[] command, String unavailableMessage) throws IOException {
        final File temp = File.createTempFile("nfsu2-drv-", ".pkg");
        try {
            copyBounded(in, temp, LIMIT, new long[] {0L}, false);
            final Process process = new ProcessBuilder(command)
                    .redirectInput(temp)
                    .redirectError(new File(File.separatorChar == '\\' ? "NUL" : "/dev/null"))
                    .start();
            final InputStream stdout = process.getInputStream();
            return new FilterInputStream(stdout) {
                @Override public void close() throws IOException {
                    try { super.close(); } finally {
                        process.destroy();
                        temp.delete();
                    }
                }
            };
        } catch (IOException error) {
            temp.delete();
            throw new IOException(unavailableMessage);
        }
    }

    private static String normalizeEntryName(String raw) throws IOException {
        if (raw == null) return "";
        String name = raw.trim();
        while (name.startsWith("./")) name = name.substring(2);
        while (name.endsWith("/")) name = name.substring(0, name.length() - 1);
        if (name.isEmpty() || name.equals(".")) return "";
        if (name.startsWith("/") || name.contains("\\") || name.contains(":") || name.split("/").length > 32)
            throw new IOException("El paquete contiene rutas no válidas.");
        for (String part : name.split("/")) {
            if (part.isEmpty() || part.equals(".") || part.equals(".."))
                throw new IOException("El paquete contiene rutas no válidas.");
        }
        return name;
    }

    private static boolean isIgnoredMetadataEntry(String normalized) {
        if (normalized.equals("__MACOSX") || normalized.startsWith("__MACOSX/")) return true;
        int slash = normalized.lastIndexOf('/');
        String base = slash >= 0 ? normalized.substring(slash + 1) : normalized;
        return base.startsWith("._") || base.equals(".DS_Store");
    }

    private static boolean isSmallJsonManifest(String fileName) {
        return fileName.equals("meta.json") || fileName.equals("profile.json") || fileName.equals("driver.json");
    }

    private static File safeTarget(File root, String canonicalPrefix, String relative) throws IOException {
        File file = new File(root, relative);
        if (!file.getCanonicalPath().startsWith(canonicalPrefix))
            throw new IOException("El paquete contiene rutas fuera del destino.");
        return file;
    }

    private static void copyBounded(InputStream in, File target, long maxFile, long[] total, boolean smallManifest) throws IOException {
        byte[] buffer = new byte[65536];
        long size = 0;
        try (FileOutputStream output = new FileOutputStream(target)) {
            int n;
            while ((n = in.read(buffer)) != -1) {
                size += n;
                total[0] += n;
                if (size > maxFile || total[0] > LIMIT || (smallManifest && size > 262144))
                    throw new IOException("El paquete de driver es demasiado grande.");
                output.write(buffer, 0, n);
            }
        }
    }

    private static void copyExactBounded(InputStream in, File target, long expected, long[] total, boolean smallManifest) throws IOException {
        if (smallManifest && expected > 262144)
            throw new IOException("El manifiesto JSON del paquete es demasiado grande.");
        byte[] buffer = new byte[65536];
        long remaining = expected;
        try (FileOutputStream output = new FileOutputStream(target)) {
            while (remaining > 0) {
                int chunk = (int) Math.min(buffer.length, remaining);
                int n = in.read(buffer, 0, chunk);
                if (n <= 0) throw new IOException("El paquete TAR/WCP está truncado.");
                remaining -= n;
                total[0] += n;
                if (total[0] > LIMIT) throw new IOException("El paquete de driver es demasiado grande.");
                output.write(buffer, 0, n);
            }
        }
    }

    private static int readUpTo(InputStream in, byte[] buf, int len) throws IOException {
        int off = 0;
        while (off < len) {
            int n = in.read(buf, off, len - off);
            if (n < 0) break;
            off += n;
        }
        return off;
    }

    private static byte[] readExactBytes(InputStream in, int len) throws IOException {
        if (len < 0 || len > 65536) throw new IOException("Ruta demasiado larga en el paquete TAR.");
        byte[] buf = new byte[len];
        if (readUpTo(in, buf, len) != len) throw new IOException("El paquete TAR está truncado.");
        return buf;
    }

    private static void skipExact(InputStream in, long bytes) throws IOException {
        byte[] discard = new byte[8192];
        long left = bytes;
        while (left > 0) {
            int n = in.read(discard, 0, (int) Math.min(discard.length, left));
            if (n <= 0) throw new IOException("El paquete TAR está truncado.");
            left -= n;
        }
    }

    private static void skipTarPadding(InputStream in, long entrySize) throws IOException {
        long pad = ((entrySize + 511L) & ~511L) - entrySize;
        if (pad > 0) skipExact(in, pad);
    }

    private static boolean isAllZero(byte[] block) {
        for (byte b : block) if (b != 0) return false;
        return true;
    }

    private static boolean validTarChecksum(byte[] header) {
        long stored = parseTarOctal(header, 148, 8);
        if (stored <= 0) return false;
        long unsignedSum = 0, signedSum = 0;
        for (int i = 0; i < 512; i++) {
            int u = (i >= 148 && i < 156) ? 0x20 : (header[i] & 0xFF);
            int s = (i >= 148 && i < 156) ? 0x20 : header[i];
            unsignedSum += u;
            signedSum += s;
        }
        return stored == unsignedSum || stored == signedSum;
    }

    private static long parseTarOctal(byte[] header, int offset, int length) {
        long value = 0;
        int end = offset + length;
        int i = offset;
        while (i < end && (header[i] == 0 || header[i] == ' ')) i++;
        if (i == end) return 0;
        for (; i < end; i++) {
            byte b = header[i];
            if (b == 0 || b == ' ') break;
            if (b < '0' || b > '7') return -1;
            value = (value << 3) + (b - '0');
        }
        return value;
    }

    private static String parseTarName(byte[] header) {
        String name = cString(header, 0, 100);
        String prefix = cString(header, 345, 155);
        return prefix.isEmpty() ? name : (prefix + "/" + name);
    }

    private static String cString(byte[] buf, int offset, int maxLen) {
        int len = 0;
        while (len < maxLen && buf[offset + len] != 0) len++;
        return new String(buf, offset, len, StandardCharsets.UTF_8);
    }

    static void validateLibrary(File library) throws IOException {
        ElfInfo info = inspectLibrary(library);
        if (info.glibc) {
            throw new IOException("Este driver está compilado para Linux/glibc (contenedores de Winlator), no para Android nativo (Bionic). Descarga la variante Android / adrenotools / adpkg del driver.");
        }
    }

    static ElfInfo inspectLibrary(File library) throws IOException {
        if (!library.isFile() || library.length() < 64) {
            throw new IOException("Falta la biblioteca (.so) del driver o está incompleta.");
        }
        byte[] h = new byte[64];
        try (DataInputStream input = new DataInputStream(new FileInputStream(library))) {
            input.readFully(h);
        }
        if (h[0] == 'M' && h[1] == 'Z') {
            throw new IOException("Este archivo es una biblioteca de Windows (.dll), no un driver Vulkan (.so) de Android.");
        }
        if (h[0] != 127 || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[4] != 2 || h[5] != 1
                || u16(h, 16) != 3 || u16(h, 18) != 183) {
            throw new IOException("El driver debe ser una biblioteca Android ARM64 (.so), no de PC ni de 32 bits.");
        }

        long phoff = i64(h, 32);
        int phentsize = u16(h, 54);
        int phnum = u16(h, 56);
        if (phoff <= 0 || phentsize < 56 || phnum <= 0 || phnum > 128) {
            return new ElfInfo(false, false);
        }

        boolean glibc = false;
        boolean vulkanEntry = false;
        long fileLen = library.length();
        try (RandomAccessFile raf = new RandomAccessFile(library, "r")) {
            if (phoff + (long) phentsize * phnum > fileLen) return new ElfInfo(false, false);
            List< long[] > loads = new ArrayList<>();
            long dynOffset = -1, dynSize = 0;
            byte[] ph = new byte[56];
            for (int i = 0; i < phnum; i++) {
                raf.seek(phoff + (long) i * phentsize);
                raf.readFully(ph);
                int pType = i32(ph, 0);
                long pOffset = i64(ph, 8);
                long pVaddr = i64(ph, 16);
                long pFilesz = i64(ph, 32);
                if (pType == 1 && pFilesz > 0 && pOffset >= 0 && pOffset + pFilesz <= fileLen) {
                    loads.add(new long[] {pVaddr, pFilesz, pOffset});
                } else if (pType == 2 && pFilesz >= 16 && pOffset >= 0 && pOffset + pFilesz <= fileLen) {
                    dynOffset = pOffset;
                    dynSize = Math.min(pFilesz, 65536L);
                }
            }
            if (dynOffset < 0) return new ElfInfo(false, false);

            byte[] dyn = new byte[(int) dynSize];
            raf.seek(dynOffset);
            raf.readFully(dyn);
            long strtabVaddr = -1, strtabSize = 0;
            List<Long> neededOffsets = new ArrayList<>();
            for (int off = 0; off + 16 <= dyn.length; off += 16) {
                long tag = i64(dyn, off);
                long val = i64(dyn, off + 8);
                if (tag == 0) break;
                if (tag == 1) neededOffsets.add(val);
                else if (tag == 5) strtabVaddr = val;
                else if (tag == 10) strtabSize = val;
            }
            long strtabFileOffset = mapVaddr(loads, strtabVaddr);
            if (strtabFileOffset >= 0 && strtabSize > 0 && strtabSize <= 16L * 1024 * 1024
                    && strtabFileOffset + strtabSize <= fileLen) {
                byte[] dynstr = new byte[(int) strtabSize];
                raf.seek(strtabFileOffset);
                raf.readFully(dynstr);
                for (long off : neededOffsets) {
                    if (off >= 0 && off < dynstr.length) {
                        String needed = readNullTerminated(dynstr, (int) off);
                        if (needed.equals("libc.so.6") || needed.equals("libm.so.6")
                                || needed.equals("libpthread.so.0") || needed.equals("libdl.so.2")
                                || needed.startsWith("ld-linux-aarch64.so")) {
                            glibc = true;
                        }
                    }
                }
                vulkanEntry = containsSymbol(dynstr, "vkGetInstanceProcAddr")
                        || containsSymbol(dynstr, "vk_icdGetInstanceProcAddr")
                        || containsSymbol(dynstr, "HMI");
            }
        }
        return new ElfInfo(glibc, vulkanEntry);
    }

    private static long mapVaddr(List<long[]> loads, long vaddr) {
        if (vaddr < 0) return -1;
        for (long[] seg : loads) {
            if (vaddr >= seg[0] && vaddr < seg[0] + seg[1]) {
                return seg[2] + (vaddr - seg[0]);
            }
        }
        return -1;
    }

    private static String readNullTerminated(byte[] table, int start) {
        int end = start;
        while (end < table.length && table[end] != 0) end++;
        return new String(table, start, end - start, StandardCharsets.UTF_8);
    }

    private static boolean containsSymbol(byte[] dynstr, String symbol) {
        byte[] target = symbol.getBytes(StandardCharsets.UTF_8);
        if (target.length == 0 || dynstr.length < target.length + 1) return false;
        for (int i = 0; i <= dynstr.length - target.length; i++) {
            if (i > 0 && dynstr[i - 1] != 0) continue;
            if (i + target.length < dynstr.length && dynstr[i + target.length] != 0) continue;
            boolean match = true;
            for (int j = 0; j < target.length; j++) {
                if (dynstr[i + j] != target[j]) { match = false; break; }
            }
            if (match) return true;
        }
        return false;
    }

    private static int u16(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8);
    }

    private static int i32(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8) | ((b[o + 2] & 0xFF) << 16) | ((b[o + 3] & 0xFF) << 24);
    }

    private static long i64(byte[] b, int o) {
        return (i32(b, o) & 0xFFFFFFFFL) | (((long) i32(b, o + 4)) << 32);
    }

    static void delete(File file) throws IOException {
        if (Files.isSymbolicLink(file.toPath())) throw new IOException("Enlace inesperado en el paquete.");
        File[] children = file.listFiles();
        if (children != null) for (File child : children) delete(child);
        if (file.exists() && !file.delete()) throw new IOException("No se pudo eliminar " + file.getName());
    }
}
