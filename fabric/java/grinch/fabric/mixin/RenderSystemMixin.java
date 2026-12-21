package grinch.fabric.mixin;

import grinch.fabric.GrinchClient;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = "com.mojang.blaze3d.systems.RenderSystem", remap = false)
abstract class RenderSystemMixin {
    // This is the 1.21.11 production intermediary descriptor. The backbuffer
    // already contains the game frame when GLFW is about to present it.
    @Inject(
        method = "flipFrame(Lnet/minecraft/class_1041;Lnet/minecraft/class_10219;)V",
        at = @At(value = "INVOKE", target = "Lorg/lwjgl/glfw/GLFW;glfwSwapBuffers(J)V"),
        remap = false
    )
    private static void grinch$renderBeforePresent(CallbackInfo ci) {
        GrinchClient.beforePresent();
    }
}
