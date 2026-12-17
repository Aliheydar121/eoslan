package org.eoslan.ui;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import net.minecraft.network.chat.Component;
import net.minecraft.network.chat.MutableComponent;

import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;

/**
 * Reads the bundled English strings straight from the mod classpath. This keeps EOSLAN independent
 * of Fabric API's resource loader while still keeping all user-facing text in one editable file.
 */
public final class UiText {
    private static final Map<String, String> STRINGS = load();

    private UiText() {
    }

    private static Map<String, String> load() {
        Map<String, String> map = new HashMap<>();
        try (InputStream in = UiText.class.getResourceAsStream("/assets/eoslan/lang/en_us.json")) {
            if (in != null) {
                JsonObject object = JsonParser.parseString(new String(in.readAllBytes(), StandardCharsets.UTF_8)).getAsJsonObject();
                for (Map.Entry<String, JsonElement> entry : object.entrySet()) {
                    if (entry.getValue().isJsonPrimitive()) {
                        map.put(entry.getKey(), entry.getValue().getAsString());
                    }
                }
            }
        } catch (Exception ignored) {
        }
        return Map.copyOf(map);
    }

    public static String raw(String key, Object... args) {
        String pattern = STRINGS.getOrDefault(key, key);
        if (args.length == 0) {
            return pattern;
        }
        try {
            return String.format(pattern, args);
        } catch (RuntimeException e) {
            return pattern;
        }
    }

    public static MutableComponent t(String key, Object... args) {
        return Component.literal(raw(key, args));
    }
}
