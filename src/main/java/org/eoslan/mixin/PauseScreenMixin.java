package org.eoslan.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.layouts.GridLayout;
import net.minecraft.client.gui.screens.PauseScreen;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.Component;
import org.eoslan.ui.EosLanHostScreen;
import org.eoslan.ui.ScreenHelper;
import org.eoslan.ui.UiText;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(PauseScreen.class)
public abstract class PauseScreenMixin {
    @Inject(
            method = "createPauseMenu",
            at = @At(
                    value = "INVOKE",
                    target = "Lnet/minecraft/client/gui/layouts/GridLayout;arrangeElements()V",
                    shift = At.Shift.BEFORE
            )
    )
    private void eoslan$addHostButton(CallbackInfo ci, @Local GridLayout.RowHelper helper) {
        Minecraft mc = Minecraft.getInstance();
        if (mc.hasSingleplayerServer()) {
            Screen self = (Screen) (Object) this;
            helper.addChild(Button.builder(UiText.t("eoslan.button"), button ->
                    ScreenHelper.setScreen(mc, new EosLanHostScreen(self))).width(204).build(), 2);
        }
    }
}
