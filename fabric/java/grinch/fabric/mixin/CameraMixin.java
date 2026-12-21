package grinch.fabric.mixin;

import grinch.fabric.GrinchClient;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = "net.minecraft.class_4184", remap = false)
abstract class CameraMixin {
    @Inject(method = "method_19321(Lnet/minecraft/class_1937;Lnet/minecraft/class_1297;ZZF)V", at = @At("TAIL"))
    private void grinch$positionFreecam(CallbackInfo ci) {
        GrinchClient.cameraUpdated(this);
    }
}
