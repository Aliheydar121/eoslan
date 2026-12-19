package org.eoslan.nativebridge;

import net.fabricmc.loader.api.FabricLoader;
import org.eoslan.EosLanConfig;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;
import org.tukaani.xz.XZInputStream;

import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.TimeUnit;

/**
 * Detects the current OS/CPU and extracts only that platform's bundled native files next to each
 * other, then loads the JNI bridge. The directory is versioned and platform-specific so a running
 * game never has to overwrite a library that is already loaded.
 */
public final class NativeLoader {
    private static final Logger LOGGER = LoggerFactory.getLogger("EOSLAN");
    private static final String RESOURCE_ROOT = "/natives/";

    record Platform(
            String key,
            String bridgeFile,
            String eosFile,
            List<String> resources,
            String description,
            boolean rosetta
    ) {
    }

    record Detection(Platform platform, String error) {
    }

    private static final Detection DETECTION = detectPlatform();

    private static boolean loaded;
    private static String loadError;

    private NativeLoader() {
    }

    public static boolean isSupportedPlatform() {
        return DETECTION.platform() != null;
    }

    public static String platformError() {
        return DETECTION.error();
    }

    private static Detection detectPlatform() {
        String os = System.getProperty("os.name", "").toLowerCase(Locale.ROOT);
        String arch = System.getProperty("os.arch", "").toLowerCase(Locale.ROOT);
        boolean macX64 = (os.contains("mac") || os.contains("darwin"))
                && (arch.equals("amd64") || arch.equals("x86_64"));
        return detectPlatform(os, arch, macX64 && isRosettaX64());
    }

    static Detection detectPlatform(String osName, String archName, boolean rosetta) {
        String os = osName.toLowerCase(Locale.ROOT);
        String arch = archName.toLowerCase(Locale.ROOT);
        boolean x64 = arch.equals("amd64") || arch.equals("x86_64");
        boolean arm64 = arch.equals("aarch64") || arch.equals("arm64");

        if (os.contains("win")) {
            if (!x64) {
                return new Detection(null, "EOSLAN supports 64-bit x86 Windows only (found " + arch + ").");
            }
            return new Detection(new Platform(
                    "windows-x64",
                    "eoslan_native.dll",
                    "EOSSDK-Win64-Shipping.dll",
                    List.of(
                            "windows-x64/EOSSDK-Win64-Shipping.dll",
                            "windows-x64/xaudio2_9redist.dll",
                            "windows-x64/vcruntime140.dll",
                            "windows-x64/vcruntime140_1.dll",
                            "windows-x64/eoslan_native.dll"
                    ),
                    "Windows x64",
                    false
            ), null);
        }

        if (os.contains("mac") || os.contains("darwin")) {
            if (x64) {
                return new Detection(new Platform(
                        "macos-x64",
                        "libeoslan_native.dylib",
                        "libEOSSDK-Mac-Shipping.dylib",
                        List.of(
                                "macos-x64/libEOSSDK-Mac-Shipping.dylib",
                                "macos-x64/libeoslan_native.dylib"
                        ),
                        rosetta ? "macOS x64 (Rosetta on Apple Silicon)" : "macOS x64",
                        rosetta
                ), null);
            }
            if (arm64) {
                return new Detection(new Platform(
                        "macos-arm64",
                        "libeoslan_native.dylib",
                        "libEOSSDK-Mac-Shipping.dylib",
                        List.of(
                                "macos-arm64/libEOSSDK-Mac-Shipping.dylib",
                                "macos-arm64/libeoslan_native.dylib"
                        ),
                        "macOS arm64",
                        false
                ), null);
            }
            return new Detection(null, "EOSLAN supports 64-bit x86 or arm64 macOS only (found " + arch + ").");
        }

        if (os.contains("linux")) {
            if (x64) {
                return new Detection(new Platform(
                        "linux-x64",
                        "libeoslan_native.so",
                        "libEOSSDK-Linux-Shipping.so",
                        List.of(
                                "linux-x64/libEOSSDK-Linux-Shipping.so",
                                "linux-x64/libeoslan_native.so"
                        ),
                        "Linux x64",
                        false
                ), null);
            }
            if (arm64) {
                return new Detection(new Platform(
                        "linux-arm64",
                        "libeoslan_native.so",
                        "libEOSSDK-LinuxArm64-Shipping.so",
                        List.of(
                                "linux-arm64/libEOSSDK-LinuxArm64-Shipping.so",
                                "linux-arm64/libeoslan_native.so"
                        ),
                        "Linux arm64",
                        false
                ), null);
            }
            return new Detection(null, "EOSLAN supports 64-bit x86 or arm64 Linux only (found " + arch + ").");
        }

        return new Detection(null, "EOSLAN does not support this operating system (" + os + ").");
    }

    private static boolean isRosettaX64() {
        try {
            Process process = new ProcessBuilder("/usr/sbin/sysctl", "-in", "sysctl.proc_translated")
                    .redirectErrorStream(true)
                    .start();
            if (!process.waitFor(1, TimeUnit.SECONDS)) {
                process.destroyForcibly();
                return false;
            }
            String output = new String(process.getInputStream().readAllBytes(), StandardCharsets.UTF_8).trim();
            return output.equals("1");
        } catch (Exception e) {
            return false;
        }
    }

    public static synchronized boolean ensureLoaded() {
        if (loaded) {
            return true;
        }
        if (loadError != null) {
            return false;
        }
        try {
            Platform platform = DETECTION.platform();
            if (platform == null) {
                throw new IOException(DETECTION.error());
            }

            String modVersion = FabricLoader.getInstance().getModContainer("eoslan")
                    .map(c -> c.getMetadata().getVersion().getFriendlyString()).orElse("dev");
            String safeVersion = modVersion.replaceAll("[^0-9A-Za-z._-]", "_");
            Path dir = EosLanConfig.configDir().resolve("natives")
                    .resolve("eos-1.20.1.3-" + safeVersion + "-" + platform.key());
            Files.createDirectories(dir);
            for (String resource : platform.resources()) {
                String name = resource.substring(resource.lastIndexOf('/') + 1);
                copyResource(RESOURCE_ROOT + resource, dir.resolve(name));
            }
            Path eosLib = dir.resolve(platform.eosFile()).toAbsolutePath();
            Path nativeLib = dir.resolve(platform.bridgeFile()).toAbsolutePath();
            System.load(nativeLib.toString());
            if (!NativeBridge.nativeLoadEos(eosLib.toString())) {
                throw new IOException("Could not load the Epic Online Services library from " + eosLib);
            }
            loaded = true;
            if (platform.rosetta()) {
                LOGGER.info("Detected an x64 JVM under Rosetta on Apple Silicon; using macOS x64 natives");
            }
            LOGGER.info("Loaded EOSLAN native bridge for {} from {}", platform.description(), dir);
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

    private static void copyResource(String resourcePath, Path target) throws IOException {
        Path tmp = target.resolveSibling(target.getFileName() + ".tmp");
        try (InputStream raw = NativeLoader.class.getResourceAsStream(resourcePath + ".xz")) {
            if (raw == null) {
                throw new IOException("Missing bundled native file: " + resourcePath);
            }
            try (InputStream in = new XZInputStream(new BufferedInputStream(raw))) {
                Files.copy(in, tmp, StandardCopyOption.REPLACE_EXISTING);
            }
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
