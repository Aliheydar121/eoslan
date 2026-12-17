package org.eoslan.mixin;

import net.minecraft.client.Minecraft;
import org.eoslan.EosLanClient;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
public abstract class MinecraftMixin {
    @Inject(method = "tick", at = @At("TAIL"))
    private void eoslan$tick(CallbackInfo ci) {
        EosLanClient.tick(Minecraft.getInstance());
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void eoslan$close(CallbackInfo ci) {
        EosLanClient.shutdown();
    }
}
