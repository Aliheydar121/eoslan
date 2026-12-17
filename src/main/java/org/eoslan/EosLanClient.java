package org.eoslan;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.ChatFormatting;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.ConnectScreen;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.multiplayer.ServerData;
import net.minecraft.client.multiplayer.resolver.ServerAddress;
import net.minecraft.client.server.IntegratedServer;
import net.minecraft.network.chat.Component;
import org.eoslan.nativebridge.NativeBridge;
import org.eoslan.nativebridge.NativeLoader;
import org.eoslan.ui.IntegratedServerPublisher;
import org.eoslan.ui.ScreenHelper;
import org.eoslan.ui.UiText;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * Client-side coordinator between the Minecraft UI and the native EOS/P2P bridge.
 * All methods are called on Minecraft's main thread; the native side runs its own pump thread.
 */
public final class EosLanClient implements ClientModInitializer {
    private static final Logger LOGGER = LoggerFactory.getLogger("EOSLAN");
    private static final boolean WINDOWS_X64 = System.getProperty("os.name", "").toLowerCase().contains("windows")
            && (System.getProperty("os.arch", "").toLowerCase().contains("amd64")
            || System.getProperty("os.arch", "").toLowerCase().contains("x86_64"));

    private static final int LOGIN_IDLE = 0;
    private static final int LOGIN_STARTING = 1;
    private static final int LOGIN_LOGGING_IN = 2;
    private static final int LOGIN_ONLINE = 3;
    private static final int LOGIN_ERROR = 4;

    public enum JoinPhase {
        WAIT_EOS,
        CONNECTING,
        MINECRAFT_CONNECTING,
        FAILED
    }

    public static final class JoinState {
        final JoinCode code;
        final Screen parent;
        JoinPhase phase;
        String error;

        JoinState(JoinCode code, Screen parent, JoinPhase phase, String error) {
            this.code = code;
            this.parent = parent;
            this.phase = phase;
            this.error = error;
        }
    }

    private record NativeStatus(
            int loginState,
            String selfPuid,
            String loginError,
            boolean hosting,
            int hostPeers,
            int clientState,
            int clientPort,
            String clientError,
            String route,
            int retrySeconds
    ) {
        static NativeStatus parse(String raw) {
            String[] f = raw == null ? new String[0] : raw.split("\t", -1);
            return new NativeStatus(
                    parseInt(f, 0, LOGIN_IDLE),
                    field(f, 1),
                    field(f, 2),
                    parseInt(f, 3, 0) != 0,
                    parseInt(f, 4, 0),
                    parseInt(f, 5, 0),
                    parseInt(f, 6, 0),
                    field(f, 7),
                    field(f, 8),
                    parseInt(f, 9, 0)
            );
        }

        private static String field(String[] f, int index) {
            return index < f.length ? f[index] : "";
        }

        private static int parseInt(String[] f, int index, int fallback) {
            if (index >= f.length || f[index].isEmpty()) {
                return fallback;
            }
            try {
                return Integer.parseInt(f[index]);
            } catch (NumberFormatException e) {
                return fallback;
            }
        }
    }

    private static boolean shutdown;
    private static boolean eosStarted;
    private static boolean nativeLoaded;
    private static String startupError;
    private static EosLanConfig config;
    private static NativeStatus status = new NativeStatus(LOGIN_IDLE, "", "", false, 0, 0, 0, "", "", 0);

    private static boolean hostRequested;
    private static boolean hosting;
    private static JoinCode hostJoinCode;
    private static int hostPort;
    private static boolean hostPublishedByUs;
    private static String hostError;
    private static long copyNoticeUntil;

    private static JoinState join;
    private static boolean pendingMinecraftJoin;
    private static boolean inEosWorld;
    private static long pendingJoinStartMs;

    @Override
    public void onInitializeClient() {
        Thread hook = new Thread(EosLanClient::shutdown, "EOSLAN-Shutdown");
        Runtime.getRuntime().addShutdownHook(hook);
    }

    public static boolean isSupportedPlatform() {
        return WINDOWS_X64;
    }

    public static String startupError() {
        return startupError;
    }

    public static boolean isHosting() {
        return hosting;
    }

    public static String hostCodeDisplay() {
        return hostJoinCode == null ? null : hostJoinCode.format();
    }

    public static boolean hasHostCode() {
        return hosting && hostJoinCode != null;
    }

    public static boolean isJoinBusy() {
        return join != null && (join.phase == JoinPhase.WAIT_EOS || join.phase == JoinPhase.CONNECTING
                || join.phase == JoinPhase.MINECRAFT_CONNECTING);
    }

    public static void onHostScreenOpened() {
        ensureEosStarted();
    }

    public static void onJoinScreenOpened() {
        ensureEosStarted();
    }

    public static void notifyCodeCopied() {
        copyNoticeUntil = System.currentTimeMillis() + 2500;
    }

    private static boolean ensureEosStarted() {
        if (shutdown) {
            startupError = "EOSLAN is shutting down.";
            return false;
        }
        if (startupError != null) {
            return false;
        }
        if (!WINDOWS_X64) {
            startupError = "EOSLAN currently supports Windows x64 only.";
            return false;
        }
        if (!eosStarted) {
            EosLanConfig.Result result = EosLanConfig.load();
            if (result instanceof EosLanConfig.Error error) {
                startupError = error.message();
                return false;
            }
            config = ((EosLanConfig.Ok) result).config();
            if (!NativeLoader.ensureLoaded()) {
                startupError = NativeLoader.loadError() == null ? "Could not load native libraries." : NativeLoader.loadError();
                return false;
            }
            nativeLoaded = true;
            try {
                Path dir = EosLanConfig.configDir();
                Files.createDirectories(dir);
                Path cache = dir.resolve("eos-cache");
                Files.createDirectories(cache);
                Path log = dir.resolve("eoslan.log");
                String displayName = Minecraft.getInstance().getUser().getName();
                String version = FabricLoader.getInstance().getModContainer("eoslan")
                        .map(c -> c.getMetadata().getVersion().getFriendlyString()).orElse("0.1.0");
                if (!NativeBridge.nativeStart(
                        cache.toAbsolutePath().toString(),
                        log.toAbsolutePath().toString(),
                        "EOSLAN",
                        version,
                        config.productId(),
                        config.sandboxId(),
                        config.deploymentId(),
                        config.clientId(),
                        config.clientSecret(),
                        displayName == null ? "Player" : displayName
                )) {
                    startupError = "Could not start the native EOS bridge.";
                    return false;
                }
                eosStarted = true;
                LOGGER.info("Started EOSLAN (EOS login in progress)");
            } catch (Throwable t) {
                LOGGER.error("Could not start EOSLAN", t);
                startupError = "Could not start EOSLAN: " + t.getMessage();
                return false;
            }
        }
        return true;
    }

    public static void requestHostStart() {
        hostError = null;
        if (hosting) {
            return;
        }
        if (!ensureEosStarted()) {
            hostError = startupError;
            return;
        }
        Minecraft mc = Minecraft.getInstance();
        if (!mc.hasSingleplayerServer() || mc.getSingleplayerServer() == null) {
            hostError = "Open a singleplayer world first.";
            return;
        }
        hostRequested = true;
        if (status.loginState() == LOGIN_ONLINE) {
            startHostNow();
        }
    }

    public static void requestHostStop() {
        stopHosting(false);
    }

    public static void cancelHostRequestIfPending() {
        if (!hosting) {
            hostRequested = false;
            hostError = null;
        }
    }

    private static void stopHosting(boolean worldClosing) {
        hostRequested = false;
        boolean wasHosting = hosting || (nativeLoaded && status.hosting());
        if (!wasHosting && !hostPublishedByUs) {
            return;
        }
        hosting = false;
        hostJoinCode = null;
        hostPort = 0;
        hostError = null;
        if (nativeLoaded && !shutdown) {
            NativeBridge.nativeStopHost();
        }
        if (hostPublishedByUs && !worldClosing) {
            Minecraft mc = Minecraft.getInstance();
            IntegratedServer server = mc.getSingleplayerServer();
            if (server != null) {
                IntegratedServerPublisher.unpublish(server);
            }
        }
        hostPublishedByUs = false;
    }

    private static void startHostNow() {
        Minecraft mc = Minecraft.getInstance();
        IntegratedServer server = mc.getSingleplayerServer();
        if (!mc.hasSingleplayerServer() || server == null) {
            hostRequested = false;
            hostError = "The singleplayer world is no longer open.";
            return;
        }
        String puid = status.selfPuid();
        if (puid == null || puid.isEmpty()) {
            hostError = "EOS is not ready yet.";
            return;
        }
        IntegratedServerPublisher.Result published = IntegratedServerPublisher.publish(server);
        if (!published.ok()) {
            hostRequested = false;
            hostError = published.error();
            return;
        }
        int port = published.port();
        JoinCode code = JoinCode.generate(puid);
        NativeBridge.nativeStartHost(port, code.token());
        hostJoinCode = code;
        hostPort = port;
        hostPublishedByUs = published.ownedByUs();
        hosting = true;
        hostRequested = false;
        hostError = null;
        copyNoticeUntil = 0;
        LOGGER.info("Hosting singleplayer world on local port {} (EOS P2P)", port);
    }

    public static void requestJoin(JoinCode code, Screen parent) {
        if (shutdown) {
            return;
        }
        if (hosting) {
            join = new JoinState(code, parent, JoinPhase.FAILED, "Stop hosting before joining another world.");
            return;
        }
        if (!ensureEosStarted()) {
            join = new JoinState(code, parent, JoinPhase.FAILED, startupError);
            return;
        }
        if (nativeLoaded) {
            NativeBridge.nativeCancelConnect();
        }
        join = new JoinState(code, parent, JoinPhase.WAIT_EOS, null);
        if (status.loginState() == LOGIN_ONLINE) {
            startNativeJoin();
        }
    }

    private static void startNativeJoin() {
        if (join == null || !nativeLoaded) {
            return;
        }
        join.phase = JoinPhase.CONNECTING;
        join.error = null;
        NativeBridge.nativeConnect(join.code.hostPuid(), join.code.token());
    }

    public static void cancelJoin() {
        if (join != null && nativeLoaded && !shutdown) {
            NativeBridge.nativeCancelConnect();
        }
        join = null;
        pendingMinecraftJoin = false;
        inEosWorld = false;
    }

    public static void tick(Minecraft mc) {
        if (shutdown) {
            return;
        }
        if (nativeLoaded) {
            pollEvents(mc);
            status = NativeStatus.parse(NativeBridge.nativeGetStatus());
        }

        if (hostRequested && !hosting && status.loginState() == LOGIN_ONLINE) {
            startHostNow();
        }
        if (hosting) {
            IntegratedServer server = mc.getSingleplayerServer();
            if (!mc.hasSingleplayerServer() || server == null) {
                LOGGER.info("Singleplayer world closed; stopping EOSLAN hosting");
                stopHosting(true);
            } else if (server.getPort() != hostPort) {
                LOGGER.info("Published LAN port changed; stopping EOSLAN hosting");
                stopHosting(true);
            }
        }

        if (join != null && join.phase == JoinPhase.WAIT_EOS && status.loginState() == LOGIN_ONLINE) {
            startNativeJoin();
        }

        if (pendingMinecraftJoin) {
            long elapsed = System.currentTimeMillis() - pendingJoinStartMs;
            if (mc.getConnection() != null) {
                pendingMinecraftJoin = false;
                inEosWorld = true;
                join = null;
                LOGGER.info("Connected to EOSLAN host");
            } else if (elapsed > 500 && !(ScreenHelper.getScreen(mc) instanceof ConnectScreen)) {
                pendingMinecraftJoin = false;
                if (nativeLoaded) {
                    NativeBridge.nativeCancelConnect();
                }
                join = null;
                inEosWorld = false;
            } else if (elapsed > 45_000) {
                pendingMinecraftJoin = false;
                if (nativeLoaded) {
                    NativeBridge.nativeCancelConnect();
                }
                join = null;
            }
        }

        if (inEosWorld && mc.getConnection() == null) {
            inEosWorld = false;
            if (nativeLoaded) {
                NativeBridge.nativeCancelConnect();
            }
            join = null;
        }
    }

    private static void pollEvents(Minecraft mc) {
        for (int i = 0; i < 64; i++) {
            String event = NativeBridge.nativePollEvent();
            if (event == null) {
                break;
            }
            String[] parts = event.split("\t", 2);
            String type = parts[0];
            String payload = parts.length > 1 ? parts[1] : "";
            switch (type) {
                case "CONNECT_READY" -> handleConnectReady(mc, payload);
                case "CONNECT_FAILED" -> handleConnectFailed(payload);
                case "CONNECT_CLOSED" -> handleConnectClosed(payload);
                case "HOST_PEER_JOINED" -> LOGGER.info("EOSLAN: player connected ({})", shortenPuid(payload));
                case "HOST_PEER_LEFT" -> LOGGER.info("EOSLAN: player disconnected ({})", shortenPuid(payload));
                case "LOG" -> LOGGER.info("EOSLAN native: {}", payload);
                default -> LOGGER.debug("EOSLAN native event: {} {}", type, payload);
            }
        }
    }

    private static void handleConnectReady(Minecraft mc, String payload) {
        if (join == null || join.phase != JoinPhase.CONNECTING) {
            return;
        }
        int port;
        try {
            port = Integer.parseInt(payload.trim());
        } catch (NumberFormatException e) {
            handleConnectFailed("Invalid local tunnel port");
            return;
        }
        if (port <= 0) {
            handleConnectFailed("Could not open a local tunnel");
            return;
        }
        join.phase = JoinPhase.MINECRAFT_CONNECTING;
        join.error = null;
        pendingMinecraftJoin = true;
        pendingJoinStartMs = System.currentTimeMillis();
        String address = "127.0.0.1:" + port;
        ServerData serverData = new ServerData("EOSLAN", address, ServerData.Type.OTHER);
        ConnectScreen.startConnecting(join.parent, mc, ServerAddress.parseString(address), serverData, false, null);
    }

    private static void handleConnectFailed(String message) {
        if (join != null) {
            join.phase = JoinPhase.FAILED;
            join.error = message == null || message.isEmpty() ? "Could not connect to the host." : message;
        }
        pendingMinecraftJoin = false;
        inEosWorld = false;
        LOGGER.warn("EOSLAN join failed: {}", message);
    }

    private static void handleConnectClosed(String message) {
        if (join != null && join.phase != JoinPhase.WAIT_EOS && join.phase != JoinPhase.CONNECTING) {
            if (join.phase == JoinPhase.MINECRAFT_CONNECTING) {
                join.phase = JoinPhase.FAILED;
                join.error = message;
            }
        }
        if (pendingMinecraftJoin || inEosWorld) {
            LOGGER.warn("EOSLAN tunnel closed: {}", message);
            pendingMinecraftJoin = false;
            inEosWorld = false;
            if (nativeLoaded) {
                NativeBridge.nativeCancelConnect();
            }
            join = null;
        } else if (join != null && join.phase == JoinPhase.FAILED) {
            join.error = message;
        }
    }

    public static List<Component> hostStatusLines() {
        List<Component> lines = new ArrayList<>();
        if (startupError != null) {
            lines.add(Component.literal("EOSLAN is not ready").withStyle(ChatFormatting.RED));
            for (String line : wrap(startupError, 44)) {
                lines.add(Component.literal(line).withStyle(ChatFormatting.GRAY));
            }
            return lines;
        }
        switch (status.loginState()) {
            case LOGIN_ONLINE -> {
                if (hosting) {
                    lines.add(UiText.t("eoslan.host.status.hosting").withStyle(ChatFormatting.GREEN));
                    lines.add(UiText.t("eoslan.host.players", status.hostPeers()));
                    if (hostCodeDisplay() != null) {
                        lines.add(UiText.t("eoslan.host.code_label").withStyle(ChatFormatting.GRAY));
                    }
                } else if (hostRequested) {
                    lines.add(UiText.t("eoslan.host.status.starting").withStyle(ChatFormatting.YELLOW));
                } else {
                    lines.add(UiText.t("eoslan.host.status.ready"));
                }
            }
            case LOGIN_ERROR -> {
                lines.add(UiText.t("eoslan.status.eos_error").withStyle(ChatFormatting.RED));
                String err = status.loginError().isEmpty() ? "Unknown EOS error" : status.loginError();
                for (String line : wrap(err, 44)) {
                    lines.add(Component.literal(line).withStyle(ChatFormatting.GRAY));
                }
                if (status.retrySeconds() > 0) {
                    lines.add(UiText.t("eoslan.status.retrying", status.retrySeconds()).withStyle(ChatFormatting.GRAY));
                }
            }
            default -> lines.add(UiText.t("eoslan.status.connecting_eos").withStyle(ChatFormatting.YELLOW));
        }
        if (hostError != null && !hostError.isEmpty()) {
            for (String line : wrap(hostError, 44)) {
                lines.add(Component.literal(line).withStyle(ChatFormatting.RED));
            }
        }
        if (hosting && System.currentTimeMillis() < copyNoticeUntil) {
            lines.add(UiText.t("eoslan.host.copied").withStyle(ChatFormatting.GREEN));
        }
        return lines;
    }

    public static List<Component> hostCodeLines() {
        List<Component> lines = new ArrayList<>();
        String code = hostCodeDisplay();
        if (code == null) {
            return lines;
        }
        // Split on group boundaries so the code stays readable even on small GUI scales.
        String[] groups = code.split("-");
        StringBuilder current = new StringBuilder();
        for (int i = 0; i < groups.length; i++) {
            if (current.length() > 0) {
                current.append('-');
            }
            current.append(groups[i]);
            if ((i + 1) % 4 == 0 && i + 1 < groups.length) {
                lines.add(Component.literal(current.toString()).withStyle(ChatFormatting.WHITE));
                current.setLength(0);
            }
        }
        if (current.length() > 0) {
            lines.add(Component.literal(current.toString()).withStyle(ChatFormatting.WHITE));
        }
        return lines;
    }

    public static List<Component> joinStatusLines() {
        List<Component> lines = new ArrayList<>();
        if (startupError != null) {
            lines.add(UiText.t("eoslan.status.not_ready").withStyle(ChatFormatting.RED));
            for (String line : wrap(startupError, 44)) {
                lines.add(Component.literal(line).withStyle(ChatFormatting.GRAY));
            }
            return lines;
        }
        if (join != null) {
            switch (join.phase) {
                case WAIT_EOS -> lines.add(UiText.t("eoslan.join.status.wait_eos").withStyle(ChatFormatting.YELLOW));
                case CONNECTING -> {
                    lines.add(UiText.t("eoslan.join.status.connecting").withStyle(ChatFormatting.YELLOW));
                    if (!status.route().isEmpty()) {
                        lines.add(Component.literal(status.route()).withStyle(ChatFormatting.GRAY));
                    }
                }
                case MINECRAFT_CONNECTING -> lines.add(UiText.t("eoslan.join.status.starting").withStyle(ChatFormatting.GREEN));
                case FAILED -> {
                    lines.add(UiText.t("eoslan.join.status.failed").withStyle(ChatFormatting.RED));
                    for (String line : wrap(join.error == null ? "Could not connect to the host." : join.error, 44)) {
                        lines.add(Component.literal(line).withStyle(ChatFormatting.GRAY));
                    }
                }
            }
            return lines;
        }
        switch (status.loginState()) {
            case LOGIN_ONLINE -> lines.add(UiText.t("eoslan.join.status.ready").withStyle(ChatFormatting.GRAY));
            case LOGIN_ERROR -> {
                lines.add(UiText.t("eoslan.status.eos_error").withStyle(ChatFormatting.RED));
                String err = status.loginError().isEmpty() ? "Unknown EOS error" : status.loginError();
                for (String line : wrap(err, 44)) {
                    lines.add(Component.literal(line).withStyle(ChatFormatting.GRAY));
                }
                if (status.retrySeconds() > 0) {
                    lines.add(UiText.t("eoslan.status.retrying", status.retrySeconds()).withStyle(ChatFormatting.GRAY));
                }
            }
            default -> lines.add(UiText.t("eoslan.status.connecting_eos").withStyle(ChatFormatting.YELLOW));
        }
        return lines;
    }

    private static List<String> wrap(String text, int maxChars) {
        List<String> lines = new ArrayList<>();
        String clean = text.replace('\n', ' ').replace('\t', ' ').trim();
        while (clean.length() > maxChars) {
            int cut = clean.lastIndexOf(' ', maxChars);
            if (cut <= 0) {
                cut = maxChars;
            }
            lines.add(clean.substring(0, cut));
            clean = clean.substring(cut).trim();
        }
        if (!clean.isEmpty()) {
            lines.add(clean);
        }
        return lines;
    }

    private static String shortenPuid(String puid) {
        return puid.length() > 8 ? puid.substring(0, 8) : puid;
    }

    public static void shutdown() {
        synchronized (EosLanClient.class) {
            if (shutdown) {
                return;
            }
            shutdown = true;
            if (nativeLoaded) {
                try {
                    NativeBridge.nativeShutdown();
                } catch (Throwable t) {
                    LOGGER.warn("Error while shutting down EOSLAN native bridge", t);
                }
                nativeLoaded = false;
            }
        }
    }
}
