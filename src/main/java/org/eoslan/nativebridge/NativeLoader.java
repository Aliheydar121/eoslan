package org.eoslan.nativebridge;

import net.fabricmc.loader.api.FabricLoader;
import org.eoslan.EosLanConfig;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.List;
import java.util.Locale;

/**
 * Extracts the bundled Windows x64 binaries next to each other and loads the JNI bridge.
 * The directory is versioned so a running game never has to overwrite a DLL that is already loaded.
 */
public final class NativeLoader {
    private static final Logger LOGGER = LoggerFactory.getLogger("EOSLAN");
    private static final String RESOURCE_DIR = "/natives/windows-x64/";
    private static final List<String> FILES = List.of(
            "EOSSDK-Win64-Shipping.dll",
            "xaudio2_9redist.dll",
            "vcruntime140.dll",
            "vcruntime140_1.dll",
            "eoslan_native.dll"
    );

    private static boolean loaded;
    private static String loadError;
    private static Path eosDllPath;

    private NativeLoader() {
    }

    public static synchronized boolean ensureLoaded() {
        if (loaded) {
            return true;
        }
        if (loadError != null) {
            return false;
        }
        try {
            String os = System.getProperty("os.name", "").toLowerCase(Locale.ROOT);
            String arch = System.getProperty("os.arch", "").toLowerCase(Locale.ROOT);
            if (!os.contains("windows")) {
                throw new IOException("EOSLAN currently supports Windows x64 only.");
            }
            if (!(arch.equals("amd64") || arch.equals("x86_64"))) {
                throw new IOException("EOSLAN requires a 64-bit x86 Windows installation (found " + arch + ").");
            }

            String modVersion = FabricLoader.getInstance().getModContainer("eoslan")
                    .map(c -> c.getMetadata().getVersion().getFriendlyString()).orElse("dev");
            String safeVersion = modVersion.replaceAll("[^0-9A-Za-z._-]", "_");
            Path dir = EosLanConfig.configDir().resolve("natives").resolve("eos-1.20.1.3-" + safeVersion);
            Files.createDirectories(dir);
            for (String name : FILES) {
                copyResource(name, dir.resolve(name));
            }
            eosDllPath = dir.resolve("EOSSDK-Win64-Shipping.dll").toAbsolutePath();
            Path nativeDll = dir.resolve("eoslan_native.dll").toAbsolutePath();
            System.load(nativeDll.toString());
            if (!NativeBridge.nativeLoadEos(eosDllPath.toString())) {
                throw new IOException("Could not load the Epic Online Services library from " + eosDllPath);
            }
            loaded = true;
            LOGGER.info("Loaded EOSLAN native bridge from {}", dir);
            return true;
        } catch (Throwable t) {
            loadError = t.getMessage() == null ? t.getClass().getSimpleName() : t.getMessage();
            LOGGER.error("Failed to load EOSLAN native bridge", t);
            return false;
        }
    }

    public static synchronized String loadError() {
        return loadError;
    }

    private static void copyResource(String name, Path target) throws IOException {
        Path tmp = target.resolveSibling(target.getFileName() + ".tmp");
        try (InputStream in = NativeLoader.class.getResourceAsStream(RESOURCE_DIR + name)) {
            if (in == null) {
                throw new IOException("Missing bundled native file: " + name);
            }
            Files.copy(in, tmp, StandardCopyOption.REPLACE_EXISTING);
        }
        if (Files.isRegularFile(target) && Files.size(target) == Files.size(tmp)) {
            Files.deleteIfExists(tmp);
            return;
        }
        try {
            Files.move(tmp, target, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
        } catch (IOException e) {
            Files.move(tmp, target, StandardCopyOption.REPLACE_EXISTING);
        }
    }
}
