package org.eoslan.ui;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.Screen;

import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * Minecraft 26.2 moved screen switching from {@code Minecraft.setScreen} to {@code Gui.setScreen}.
 * A single jar supports 26.1 through 26.4, so this is resolved once at runtime.
 */
public final class ScreenHelper {
    private static volatile Method guiSetScreen;
    private static volatile Method guiGetScreen;
    private static volatile Method mcSetScreen;
    private static volatile Field mcScreenField;
    private static volatile boolean resolved;

    private ScreenHelper() {
    }

    private static synchronized void resolve() {
        if (resolved) {
            return;
        }
        try {
            guiSetScreen = Minecraft.class.getField("gui").getType().getMethod("setScreen", Screen.class);
        } catch (ReflectiveOperationException ignored) {
        }
        try {
            guiGetScreen = Minecraft.class.getField("gui").getType().getMethod("screen");
        } catch (ReflectiveOperationException ignored) {
        }
        try {
            mcSetScreen = Minecraft.class.getMethod("setScreen", Screen.class);
        } catch (ReflectiveOperationException ignored) {
        }
        try {
            mcScreenField = Minecraft.class.getField("screen");
        } catch (ReflectiveOperationException ignored) {
        }
        resolved = true;
    }

    public static void setScreen(Minecraft mc, Screen screen) {
        resolve();
        try {
            if (guiSetScreen != null) {
                guiSetScreen.invoke(mc.gui, screen);
                return;
            }
            if (mcSetScreen != null) {
                mcSetScreen.invoke(mc, screen);
                return;
            }
        } catch (ReflectiveOperationException e) {
            throw new RuntimeException("Could not change Minecraft screen", e);
        }
        throw new IllegalStateException("No supported setScreen method found");
    }

    public static Screen getScreen(Minecraft mc) {
        resolve();
        try {
            if (guiGetScreen != null) {
                return (Screen) guiGetScreen.invoke(mc.gui);
            }
            if (mcScreenField != null) {
                return (Screen) mcScreenField.get(mc);
            }
        } catch (ReflectiveOperationException e) {
            throw new RuntimeException("Could not read Minecraft screen", e);
        }
        throw new IllegalStateException("No supported screen accessor found");
    }
}
