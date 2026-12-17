package org.eoslan.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.layouts.HeaderAndFooterLayout;
import net.minecraft.client.gui.layouts.LinearLayout;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.multiplayer.JoinMultiplayerScreen;
import net.minecraft.network.chat.Component;
import org.eoslan.ui.EosLanJoinScreen;
import org.eoslan.ui.ScreenHelper;
import org.spongepowered.asm.mixin.Final;
import org.eoslan.ui.UiText;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(JoinMultiplayerScreen.class)
public abstract class JoinMultiplayerScreenMixin {
    @Shadow
    @Final
    private HeaderAndFooterLayout layout;

    @Inject(
            method = "init",
            at = @At(
                    value = "INVOKE",
                    target = "Lnet/minecraft/client/gui/layouts/HeaderAndFooterLayout;visitWidgets(Ljava/util/function/Consumer;)V",
                    shift = At.Shift.BEFORE
            )
    )
    private void eoslan$addJoinButton(CallbackInfo ci, @Local(ordinal = 0) LinearLayout footer) {
        this.layout.setFooterHeight(84);
        LinearLayout row = footer.addChild(LinearLayout.horizontal().spacing(4));
        row.defaultCellSetting().alignHorizontallyCenter();
        Minecraft mc = Minecraft.getInstance();
        Screen self = (Screen) (Object) this;
        row.addChild(Button.builder(UiText.t("eoslan.join.button"), button ->
                ScreenHelper.setScreen(mc, new EosLanJoinScreen(self))).width(308).build());
    }
}
