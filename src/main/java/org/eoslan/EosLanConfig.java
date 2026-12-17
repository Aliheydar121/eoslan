package org.eoslan;

import net.fabricmc.loader.api.FabricLoader;

import java.io.IOException;
import java.io.InputStream;
import java.io.Reader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Properties;

/**
 * Loads the Epic Online Services application credentials.
 *
 * <p>Credentials are read from (in increasing priority): an optional embedded
 * {@code /eoslan-credentials.properties} resource, {@code config/eoslan/credentials.properties},
 * and {@code -Deoslan.*} system properties. The client ID/secret of an EOS client application are
 * not confidential (they ship in every EOS game), but the application must exist in an Epic
 * developer organization with a Live sandbox.</p>
 */
public record EosLanConfig(
        String productId,
        String sandboxId,
        String deploymentId,
        String clientId,
        String clientSecret
) {
    public static final String RESOURCE_NAME = "/eoslan-credentials.properties";

    public sealed interface Result permits Ok, Error {
    }

    public record Ok(EosLanConfig config) implements Result {
    }

    public record Error(String message) implements Result {
    }

    public static Path configDir() {
        return FabricLoader.getInstance().getConfigDir().resolve("eoslan");
    }

    public static Result load() {
        Properties props = new Properties();
        try (InputStream in = EosLanConfig.class.getResourceAsStream(RESOURCE_NAME)) {
            if (in != null) {
                props.load(new java.io.InputStreamReader(in, StandardCharsets.UTF_8));
            }
        } catch (IOException ignored) {
            // An unreadable embedded config is treated the same as a missing one.
        }

        Path file = configDir().resolve("credentials.properties");
        if (Files.isRegularFile(file)) {
            try (Reader reader = Files.newBufferedReader(file, StandardCharsets.UTF_8)) {
                props.load(reader);
            } catch (IOException e) {
                return new Error("Could not read " + file + ": " + e.getMessage());
            }
        }

        EosLanConfig config = new EosLanConfig(
                pick(props, "product_id", "productId", "eoslan.productId"),
                pick(props, "sandbox_id", "sandboxId", "eoslan.sandboxId"),
                pick(props, "deployment_id", "deploymentId", "eoslan.deploymentId"),
                pick(props, "client_id", "clientId", "eoslan.clientId"),
                pick(props, "client_secret", "clientSecret", "eoslan.clientSecret")
        );
        if (config.productId().isEmpty() || config.sandboxId().isEmpty() || config.deploymentId().isEmpty()
                || config.clientId().isEmpty() || config.clientSecret().isEmpty()) {
            return new Error("EOSLAN is not configured. Create config/eoslan/credentials.properties "
                    + "with product_id, sandbox_id, deployment_id, client_id and client_secret.");
        }
        return new Ok(config);
    }

    private static String pick(Properties props, String key, String altKey, String systemKey) {
        String value = System.getProperty(systemKey);
        if (value == null) {
            value = props.getProperty(key);
        }
        if (value == null) {
            value = props.getProperty(altKey);
        }
        return value == null ? "" : value.trim();
    }
}
