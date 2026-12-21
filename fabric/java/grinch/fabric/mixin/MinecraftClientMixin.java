package grinch.fabric.mixin;

import grinch.fabric.GrinchClient;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = "net.minecraft.class_310", remap = false)
abstract class MinecraftClientMixin {
    @Inject(method = "close()V", at = @At("HEAD"), remap = false)
    private void grinch$close(CallbackInfo ci) {
        GrinchClient.stop();
    }
}
