package com.nfsu2.androidevolved;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import org.json.JSONObject;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;

/**
 * User-provided Android ARM64 Vulkan drivers: AdrenoTools / .adpkg ZIPs, Winlator/GameHub ZIPs or .wcp
 * archives, .tar.xz/.tar.gz packages, and standalone .so files (PanVK for Mali, Turnip for Adreno, etc.).
 * The app ships no driver; an imported one is loaded in the game and probe processes only.
 */
final class GpuDrivers {
    static final class Driver {
        final String id, name, library;
        final File directory;
        final int minApi;
        Driver(String id, String name, File directory, String library) {
            this(id, name, directory, library, 0);
        }
        Driver(String id, String name, File directory, String library, int minApi) {
            this.id = id;
            this.name = name;
            this.directory = directory;
            this.library = library;
            this.minApi = minApi;
        }
    }

    static final class ResolvedPackage {
        final File packageRoot;
        final String libraryName;
        final String displayName;
        final int minApi;
        ResolvedPackage(File packageRoot, String libraryName, String displayName, int minApi) {
            this.packageRoot = packageRoot;
            this.libraryName = libraryName;
            this.displayName = displayName;
            this.minApi = minApi;
        }
    }

    private static File root(Context context) {
        File root = new File(context.getFilesDir(), "gpu_drivers");
        root.mkdirs();
        return root;
    }

    static List<Driver> list(Context context) {
        List<Driver> result = new ArrayList<>();
        File[] dirs = root(context).listFiles(File::isDirectory);
        if (dirs != null) for (File dir : dirs) {
            try {
                if (dir.getName().startsWith(".")) continue;
                JSONObject meta = new JSONObject(new String(Files.readAllBytes(new File(dir, "driver.json").toPath()), StandardCharsets.UTF_8));
                String library = meta.getString("libraryName");
                if (!library.matches("[A-Za-z0-9_.+-]+\\.so")) continue;
                File loadDir = new File(dir, meta.getString("folder"));
                if (!loadDir.getCanonicalPath().startsWith(dir.getCanonicalPath() + "/")) continue;
                if (new File(loadDir, library).isFile())
                    result.add(new Driver(dir.getName(), meta.getString("name"), loadDir, library, meta.optInt("minApi", 0)));
            } catch (Exception ignored) { }
        }
        result.sort(Comparator.comparing(d -> d.name.toLowerCase(Locale.ROOT)));
        return result;
    }

    static String selectedId(Context context) {
        return GameOptions.prefs(context).getString("gpu_driver", "");
    }

    static Driver selected(Context context) {
        String id = selectedId(context);
        for (Driver driver : list(context)) if (driver.id.equals(id)) return driver;
        return null;
    }

    static void select(Context context, String id) {
        GameOptions.prefs(context).edit().putString("gpu_driver", id).apply();
    }

    static Driver importZip(Context context, Uri uri) throws Exception {
        return importPackage(context, uri);
    }

    static Driver importPackage(Context context, Uri uri) throws Exception {
        File stage = new File(root(context), ".import-" + UUID.randomUUID());
        if (!stage.mkdirs()) throw new IOException("No se pudo crear la carpeta del driver.");
        try {
            String sourceName = queryDisplayName(context, uri);
            try (InputStream input = context.getContentResolver().openInputStream(uri)) {
                if (input == null) throw new IOException("No se pudo abrir el archivo del driver.");
                DriverArchive.extract(input, stage, sourceName);
            }
            ResolvedPackage resolved = resolveExtractedPackage(stage, sourceName);
            String relative = "payload";
            File installed = new File(root(context), UUID.randomUUID().toString());
            if (!installed.mkdirs()) throw new IOException("No se pudo instalar el driver.");
            try {
                File destination = new File(installed, relative);
                if (resolved.packageRoot.equals(stage)) {
                    if (!destination.mkdirs()) throw new IOException("No se pudo instalar el paquete.");
                    File[] files = stage.listFiles();
                    if (files != null) for (File child : files) {
                        if (!child.renameTo(new File(destination, child.getName())))
                            throw new IOException("No se pudo mover " + child.getName());
                    }
                } else if (!resolved.packageRoot.renameTo(destination)) {
                    throw new IOException("No se pudo instalar el paquete.");
                }
                JSONObject record = new JSONObject()
                        .put("name", resolved.displayName)
                        .put("libraryName", resolved.libraryName)
                        .put("folder", relative)
                        .put("minApi", resolved.minApi);
                Files.write(new File(installed, "driver.json").toPath(), record.toString().getBytes(StandardCharsets.UTF_8));
                readOnly(destination);
            } catch (Exception error) {
                DriverArchive.delete(installed);
                throw error;
            }
            return new Driver(installed.getName(), resolved.displayName, new File(installed, relative),
                    resolved.libraryName, resolved.minApi);
        } finally {
            if (stage.exists()) DriverArchive.delete(stage);
        }
    }

    static ResolvedPackage resolveExtractedPackage(File stage, String sourceName) throws Exception {
        String stagePrefix = stage.getCanonicalPath() + File.separator;
        File metaFile = findSingleFile(stage, "meta.json", true);
        String displayName = "";
        String rawLibrary = "";
        int minApi = 0;
        File searchRoot = stage;

        if (metaFile != null) {
            JSONObject meta = readJson(metaFile);
            searchRoot = metaFile.getParentFile();
            displayName = meta.optString("name", "").trim();
            String version = meta.optString("driverVersion", "").trim();
            if (displayName.isEmpty() && !version.isEmpty()) displayName = version;
            rawLibrary = meta.optString("libraryName", "").trim();
            // Do not reject higher minApi values declared in meta.json (many PanVK packages declare 35/36
            // while linking NDK API 29 Bionic symbols); GpuProbeActivity tests actual dlopen compatibility.
            minApi = meta.optInt("minApi", 0);
        } else {
            for (String candidateName : new String[] {"profile.json", "driver.json", "manifest.json", "MANIFEST.json"}) {
                File manifest = findSingleFile(stage, candidateName, false);
                if (manifest == null) continue;
                try {
                    JSONObject json = readJson(manifest);
                    String n = json.optString("name", json.optString("driverName", "")).trim();
                    String v = json.optString("versionName", json.optString("driverVersion", json.optString("version", ""))).trim();
                    if (!n.isEmpty() && !v.isEmpty() && !n.toLowerCase(Locale.ROOT).contains(v.toLowerCase(Locale.ROOT))) {
                        displayName = n + " " + v;
                    } else if (!n.isEmpty()) {
                        displayName = n;
                    } else if (!v.isEmpty()) {
                        displayName = v;
                    }
                    if (rawLibrary.isEmpty()) rawLibrary = json.optString("libraryName", "").trim();
                    if (minApi == 0) minApi = json.optInt("minApi", 0);
                    searchRoot = manifest.getParentFile();
                    break;
                } catch (Exception ignored) { }
            }
            if (rawLibrary.isEmpty()) {
                File icdFile = findIcdJson(stage);
                if (icdFile != null) {
                    try {
                        JSONObject icdRoot = readJson(icdFile);
                        JSONObject icd = icdRoot.optJSONObject("ICD");
                        if (icd != null) {
                            String libPath = icd.optString("library_path", "").trim().replace('\\', '/');
                            int slash = libPath.lastIndexOf('/');
                            rawLibrary = slash >= 0 ? libPath.substring(slash + 1) : libPath;
                        }
                    } catch (Exception ignored) { }
                }
            }
        }

        File libraryFile = null;
        if (!rawLibrary.isEmpty()) {
            String normalized = rawLibrary.replace('\\', '/');
            while (normalized.startsWith("./")) normalized = normalized.substring(2);
            File direct = new File(searchRoot, normalized);
            if (direct.getCanonicalPath().startsWith(stagePrefix) && direct.isFile()) {
                libraryFile = direct;
            } else {
                int slash = normalized.lastIndexOf('/');
                String baseName = slash >= 0 ? normalized.substring(slash + 1) : normalized;
                libraryFile = findSingleFile(stage, baseName, false);
            }
        }

        if (libraryFile == null) {
            libraryFile = autoDetectVulkanLibrary(searchRoot.isDirectory() ? searchRoot : stage, stage);
        }

        DriverArchive.validateLibrary(libraryFile);

        File packageRoot = libraryFile.getParentFile();
        String libraryName = libraryFile.getName();
        if (!libraryName.matches("[A-Za-z0-9_.+-]+\\.so")) {
            String safe = DriverArchive.sanitizeLibraryName(libraryName);
            File renamed = new File(packageRoot, safe);
            if (!libraryFile.renameTo(renamed)) throw new IOException("Nombre de biblioteca .so no válido.");
            libraryFile = renamed;
            libraryName = safe;
        }

        if (displayName.isEmpty()) {
            displayName = cleanDisplayName(sourceName, libraryName);
        }
        if (displayName.length() > 120) displayName = displayName.substring(0, 120).trim();
        if (displayName.isEmpty()) displayName = libraryName;

        return new ResolvedPackage(packageRoot, libraryName, displayName, minApi);
    }

    private static File autoDetectVulkanLibrary(File preferredRoot, File fullStage) throws IOException {
        List<File> libraries = new ArrayList<>();
        collectBySuffix(preferredRoot, ".so", libraries);
        if (libraries.isEmpty() && !preferredRoot.equals(fullStage)) {
            collectBySuffix(fullStage, ".so", libraries);
        }
        if (libraries.isEmpty()) {
            List<File> dlls = new ArrayList<>();
            collectBySuffix(fullStage, ".dll", dlls);
            if (!dlls.isEmpty()) {
                throw new IOException("Este paquete contiene bibliotecas de Windows (.dll para Winlator, como DXVK/VKD3D), no un driver Vulkan nativo (.so) para Android.");
            }
            throw new IOException("No se encontró ninguna biblioteca de driver Vulkan (.so) en el paquete.");
        }

        File best = null;
        long bestScore = Long.MIN_VALUE;
        IOException bestError = null;
        boolean sawGlibcError = false;

        for (File candidate : libraries) {
            try {
                DriverArchive.ElfInfo info = DriverArchive.inspectLibrary(candidate);
                if (info.glibc) {
                    sawGlibcError = true;
                    bestError = new IOException("Este driver está compilado para Linux/glibc (contenedores de Winlator), no para Android nativo (Bionic). Descarga la variante Android / adrenotools / adpkg del driver.");
                    continue;
                }
                String lower = candidate.getName().toLowerCase(Locale.ROOT);
                long score = Math.min(candidate.length() / 1024L, 40_000L);
                if (info.vulkanEntry) score += 1_000_000L;
                if (lower.contains("vulkan") || lower.contains("panfrost") || lower.contains("panvk")
                        || lower.contains("turnip") || lower.contains("freedreno")
                        || lower.contains("adreno") || lower.contains("mali")) {
                    score += 500_000L;
                }
                if (lower.startsWith("libc++") || lower.startsWith("libstdc++") || lower.startsWith("libz.")
                        || lower.startsWith("libunwind") || lower.startsWith("libgcc")) {
                    score -= 800_000L;
                }
                if (score > bestScore) {
                    bestScore = score;
                    best = candidate;
                }
            } catch (IOException error) {
                if (!sawGlibcError) bestError = error;
            }
        }
        if (best != null) return best;
        if (bestError != null) throw bestError;
        throw new IOException("No se encontró una biblioteca Android ARM64 (.so) válida en el paquete.");
    }

    private static void collectBySuffix(File dir, String suffix, List<File> out) {
        File[] children = dir.listFiles();
        if (children == null) return;
        for (File child : children) {
            if (child.getName().startsWith("._") || child.getName().equals("__MACOSX")) continue;
            if (child.isDirectory()) collectBySuffix(child, suffix, out);
            else if (child.isFile() && child.getName().toLowerCase(Locale.ROOT).endsWith(suffix)) out.add(child);
        }
    }

    private static File findSingleFile(File root, String exactName, boolean failOnAmbiguous) throws IOException {
        if (new File(root, exactName).isFile()) return new File(root, exactName);
        File found = null;
        File[] children = root.listFiles(File::isDirectory);
        if (children != null) for (File child : children) {
            if (child.getName().equals("__MACOSX") || child.getName().startsWith(".")) continue;
            File candidate = findSingleFile(child, exactName, failOnAmbiguous);
            if (candidate != null) {
                if (found != null) {
                    if (failOnAmbiguous) throw new IOException("Hay varios " + exactName + "; el paquete es ambiguo.");
                    return found;
                }
                found = candidate;
            }
        }
        return found;
    }

    private static File findIcdJson(File dir) {
        File[] children = dir.listFiles();
        if (children == null) return null;
        for (File child : children) {
            if (child.getName().equals("__MACOSX") || child.getName().startsWith(".")) continue;
            if (child.isFile()) {
                String lower = child.getName().toLowerCase(Locale.ROOT);
                if (lower.endsWith(".json") && lower.contains("icd")) return child;
            } else if (child.isDirectory()) {
                File nested = findIcdJson(child);
                if (nested != null) return nested;
            }
        }
        return null;
    }

    private static JSONObject readJson(File file) throws Exception {
        String content = new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
        if (!content.isEmpty() && content.charAt(0) == '\uFEFF') content = content.substring(1);
        return new JSONObject(content);
    }

    private static String cleanDisplayName(String sourceName, String libraryName) {
        String raw = (sourceName != null && !sourceName.trim().isEmpty()) ? sourceName.trim() : libraryName;
        int slash = Math.max(raw.lastIndexOf('/'), raw.lastIndexOf('\\'));
        if (slash >= 0) raw = raw.substring(slash + 1);
        for (String ext : new String[] {".adpkg.zip", ".tar.xz", ".tar.gz", ".tar.zst", ".adpkg", ".zip", ".wcp", ".tzst", ".txz", ".tgz", ".tar", ".so"}) {
            if (raw.toLowerCase(Locale.ROOT).endsWith(ext)) {
                raw = raw.substring(0, raw.length() - ext.length());
                break;
            }
        }
        raw = raw.trim();
        return raw.isEmpty() ? libraryName : raw;
    }

    private static String queryDisplayName(Context context, Uri uri) {
        try (Cursor cursor = context.getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) {
                String name = cursor.getString(0);
                if (name != null && !name.trim().isEmpty()) return name.trim();
            }
        } catch (Exception ignored) { }
        String seg = uri.getLastPathSegment();
        return seg != null ? seg : "";
    }

    private static void readOnly(File file) throws IOException {
        File[] children = file.listFiles();
        if (children != null) for (File child : children) readOnly(child);
        else if (!file.setReadOnly()) throw new IOException("No se pudo proteger la biblioteca del driver.");
    }

    static void remove(Context context, Driver driver) throws IOException {
        File target = new File(root(context), driver.id);
        if (!target.getCanonicalFile().getParentFile().equals(root(context).getCanonicalFile()))
            throw new IOException("Ruta de driver no válida.");
        DriverArchive.delete(target);
        if (selectedId(context).equals(driver.id)) select(context, "");
    }

    /** {hooks dir, temp dir, driver dir, library}; empty driver fields select the system driver. */
    static String[] loaderArguments(Context context) {
        Driver driver = android.os.Process.is64Bit() ? selected(context) : null;
        return new String[] {context.getApplicationInfo().nativeLibraryDir, context.getCacheDir().getAbsolutePath(),
                driver == null ? "" : driver.directory.getAbsolutePath() + "/", driver == null ? "" : driver.library};
    }
}
