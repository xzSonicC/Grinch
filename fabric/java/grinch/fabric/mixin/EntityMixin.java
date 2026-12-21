package grinch.fabric.mixin;

import grinch.fabric.GrinchClient;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = "net.minecraft.class_1297", remap = false)
abstract class EntityMixin {
    @Inject(method = "method_5872(DD)V", at = @At("HEAD"), cancellable = true)
    private void grinch$turnFreecam(double dx, double dy, CallbackInfo ci) {
        if (GrinchClient.turnCamera(this, dx, dy)) ci.cancel();
    }
}
