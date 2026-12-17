package org.eoslan.nativebridge;

/**
 * JNI surface of the EOSLAN native bridge. Everything here is implemented in
 * {@code native/src/eoslan_native.cpp}; the native side owns the EOS SDK, its pump thread, the P2P
 * tunnels and the loopback sockets.
 */
public final class NativeBridge {
    private NativeBridge() {
    }

    public static native boolean nativeLoadEos(String eosDllPath);

    public static native boolean nativeStart(
            String cacheDir,
            String logPath,
            String productName,
            String productVersion,
            String productId,
            String sandboxId,
            String deploymentId,
            String clientId,
            String clientSecret,
            String displayName
    );

    public static native void nativeStartHost(int localPort, byte[] token);

    public static native void nativeStopHost();

    public static native void nativeConnect(String hostPuid, byte[] token);

    public static native void nativeCancelConnect();

    public static native String nativeGetStatus();

    public static native String nativePollEvent();

    public static native void nativeShutdown();
}
