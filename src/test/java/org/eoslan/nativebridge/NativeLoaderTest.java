package org.eoslan.nativebridge;

import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

class NativeLoaderTest {
    @Test
    void mapsSupportedPlatforms() {
        assertPlatform("Windows 11", "amd64", false, "windows-x64");
        assertPlatform("Linux", "x86_64", false, "linux-x64");
        assertPlatform("Linux", "aarch64", false, "linux-arm64");
        assertPlatform("Mac OS X", "x86_64", false, "macos-x64");
        assertPlatform("Mac OS X", "aarch64", false, "macos-arm64");
    }

    @Test
    void marksRosettaX64() {
        NativeLoader.Platform platform = NativeLoader.detectPlatform("Mac OS X", "x86_64", true).platform();
        assertNotNull(platform);
        assertEquals("macos-x64", platform.key());
        assertTrue(platform.rosetta());
        assertTrue(platform.description().contains("Rosetta"));
    }

    @Test
    void rejectsUnsupportedPlatforms() {
        assertUnsupported("Windows 11", "aarch64");
        assertUnsupported("Linux", "riscv64");
        assertUnsupported("Mac OS X", "ppc64");
        assertUnsupported("Plan 9", "amd64");
        assertEquals(5, NativeLoader.detectPlatform("Windows 11", "amd64", false).platform().resources().size());
        assertEquals(2, NativeLoader.detectPlatform("Linux", "x86_64", false).platform().resources().size());
        assertEquals(2, NativeLoader.detectPlatform("Mac OS X", "aarch64", false).platform().resources().size());
    }

    private static void assertPlatform(String os, String arch, boolean rosetta, String key) {
        NativeLoader.Detection detection = NativeLoader.detectPlatform(os, arch, rosetta);
        assertNull(detection.error());
        assertNotNull(detection.platform());
        assertEquals(key, detection.platform().key());
        assertFalse(detection.platform().resources().isEmpty());
    }

    private static void assertUnsupported(String os, String arch) {
        NativeLoader.Detection detection = NativeLoader.detectPlatform(os, arch, false);
        assertNull(detection.platform());
        assertNotNull(detection.error());
    }
}
