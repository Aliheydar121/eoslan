package org.eoslan.ui;

import net.minecraft.client.server.IntegratedServer;
import net.minecraft.world.level.GameType;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.util.ArrayList;
import java.util.List;

/**
 * Opens the singleplayer integrated server's TCP listener without making the host go through the
 * vanilla "Open to LAN" screen. Minecraft keeps the host's own player on an in-memory channel and
 * only starts a TCP listener when the world is published.
 *
 * <p>The publish/unpublish API changed between 26.1 (GameType-based), 26.2 (adds
 * MultiplayerScope and a 4-arg overload), and 26.3+ (MultiplayerScope with 3 args), so the calls
 * are resolved reflectively at runtime.</p>
 */
public final class IntegratedServerPublisher {
    private static final Logger LOGGER = LoggerFactory.getLogger("EOSLAN");

    public record Result(int port, boolean ownedByUs, String error) {
        public boolean ok() {
            return error == null && port > 0;
        }
    }

    private IntegratedServerPublisher() {
    }

    public static Result publish(IntegratedServer server) {
        try {
            if (server.isPublished()) {
                int existing = server.getPort();
                if (existing > 0) {
                    return new Result(existing, false, null);
                }
            }
            int port = findFreePort();
            Method method = null;
            Object[] args = null;
            for (Method candidate : server.getClass().getMethods()) {
                if (!candidate.getName().equals("publishServer")) {
                    continue;
                }
                Class<?>[] params = candidate.getParameterTypes();
                if (params.length == 2
                        && params[0].getName().equals("net.minecraft.server.MinecraftServer$MultiplayerScope")
                        && params[1] == int.class) {
                    Object scope = Enum.valueOf(params[0].asSubclass(Enum.class), "LAN");
                    method = candidate;
                    args = new Object[]{scope, port};
                    break;
                }
                if (params.length == 3 && params[0] == GameType.class && params[1] == boolean.class && params[2] == int.class) {
                    GameType mode = server.getDefaultGameType();
                    boolean commands = server.getWorldData().isAllowCommands();
                    method = candidate;
                    args = new Object[]{mode, commands, port};
                }
            }
            if (method == null) {
                return new Result(-1, false, "This Minecraft version is not supported for hosting.");
            }
            Object result = method.invoke(server, args);
            if (!Boolean.TRUE.equals(result)) {
                return new Result(-1, false, "Could not open the world to other players.");
            }
            int actualPort = server.getPort();
            if (actualPort <= 0) {
                actualPort = port;
            }
            LOGGER.info("Published integrated server on port {}", actualPort);
            return new Result(actualPort, true, null);
        } catch (Throwable t) {
            LOGGER.error("Failed to publish integrated server", t);
            return new Result(-1, false, "Could not open the world to other players.");
        }
    }

    public static void unpublish(IntegratedServer server) {
        if (server == null || !server.isPublished()) {
            return;
        }
        try {
            Method unpublish = null;
            for (Method candidate : server.getClass().getMethods()) {
                if (candidate.getName().equals("unpublishServer") && candidate.getParameterCount() == 0) {
                    unpublish = candidate;
                    break;
                }
            }
            if (unpublish != null) {
                unpublish.invoke(server);
                LOGGER.info("Unpublished integrated server");
                return;
            }
            // Minecraft 26.1 has no unpublishServer(); close only the TCP listener channel, stop
            // the LAN pinger and reset publishedPort while leaving the host's memory channel alone.
            stopTcpChannelAndPinger(server);
        LOGGER.info("Closed integrated server TCP listener (26.1 fallback)");
        } catch (Throwable t) {
            LOGGER.warn("Could not unpublish integrated server cleanly", t);
        }
    }

    private static void stopTcpChannelAndPinger(IntegratedServer server) throws Exception {
        Object listener = server.getConnection();
        Field channelsField = listener.getClass().getDeclaredField("channels");
        channelsField.setAccessible(true);
        Object rawChannels = channelsField.get(listener);
        if (rawChannels instanceof List<?> channels) {
            synchronized (channels) {
                for (Object cf : new ArrayList<>(channels)) {
                    Object channel = cf.getClass().getMethod("channel").invoke(cf);
                    Object local = channel.getClass().getMethod("localAddress").invoke(channel);
                    if (local instanceof InetSocketAddress) {
                        Object closeFuture = channel.getClass().getMethod("close").invoke(channel);
                        if (closeFuture != null) {
                            closeFuture.getClass().getMethod("sync").invoke(closeFuture);
                        }
                        channels.remove(cf);
                    }
                }
            }
        }
        Field pingerField = IntegratedServer.class.getDeclaredField("lanPinger");
        pingerField.setAccessible(true);
        Object pinger = pingerField.get(server);
        if (pinger != null) {
            pinger.getClass().getMethod("interrupt").invoke(pinger);
            pingerField.set(server, null);
        }
        Field portField = IntegratedServer.class.getDeclaredField("publishedPort");
        portField.setAccessible(true);
        portField.setInt(server, -1);
    }

    private static int findFreePort() throws Exception {
        try (ServerSocket socket = new ServerSocket(0)) {
            return socket.getLocalPort();
        }
    }
}
