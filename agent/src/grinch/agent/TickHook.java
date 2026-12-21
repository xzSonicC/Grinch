// The game tick hook (reference: OpenPrestige's mixins into LocalPlayer). Uses
// java.lang.instrument to retransform LocalPlayer and inject Hooks.preSend /
// Hooks.postSend around sendPosition() -- the method that sends our movement +
// rotation to the server. That is the window where a silent rotation must be
// in place for the server to see the aim, while the camera stays untouched.
// Bytecode via the JDK's internal ASM copy (java.base exports it to us first).
package grinch.agent;

import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.security.ProtectionDomain;
import java.util.Map;
import java.util.Set;

final class TickHook {
  private TickHook() {}

  static final String LOCAL_PLAYER = "net/minecraft/class_746"; // LocalPlayer (intermediary)
  static final String SEND_POSITION = "method_3136";             // sendPosition()V
  static final String MINECRAFT = "net/minecraft/class_310";     // Minecraft (intermediary)
  static final String RUN_TICK = "method_1523";                  // runTick(Z)V: one game frame
  static volatile boolean patched = false, framePatched = false;

  // Returns "ok" or "off: <reason>". Never throws.
  static String install(Instrumentation inst, ClassLoader gameLoader) {
    try {
      if (inst == null) return "off: no Instrumentation (old attach)";
      if (!inst.isRetransformClassesSupported()) return "off: retransform unsupported";
      // let our (unnamed) module use the JDK's internal ASM
      Module base = Object.class.getModule();
      inst.redefineModule(base, Set.of(),
          Map.of("jdk.internal.org.objectweb.asm", Set.of(TickHook.class.getModule())),
          Map.of(), Set.of(), Map.of());
      Class<?> lp = Class.forName(LOCAL_PLAYER.replace('/', '.'), false, gameLoader);
      Hooks.publish(); // the consumers must exist before the patched method can run
      ClassFileTransformer t = new ClassFileTransformer() {
        @Override
        public byte[] transform(Module module, ClassLoader loader, String name, Class<?> cls,
                                ProtectionDomain pd, byte[] buf) {
          if (!LOCAL_PLAYER.equals(name) && !MINECRAFT.equals(name)) return null;
          try {
            return MINECRAFT.equals(name) ? Xform.patchFrame(buf) : Xform.patch(buf);
          } catch (Throwable e) {
            Agent.logHook("transform failed: " + e);
            return null; // keep the original bytecode
          }
        }
      };
      inst.addTransformer(t, true);
      inst.retransformClasses(lp);
      // its own try: without it the agent falls back on its timer, the tick hook stays
      try {
        inst.retransformClasses(Class.forName(MINECRAFT.replace('/', '.'), false, gameLoader));
        Agent.logHook(framePatched ? "frame hook ok" : "frame hook off: runTick not found");
      } catch (Throwable e) {
        Agent.logHook("frame hook off: " + e);
      }
      return patched ? "ok" : "off: sendPosition not found";
    } catch (Throwable e) {
      return "off: " + e;
    }
  }

  // Kept in its own class: it links against jdk.internal ASM, which is only
  // accessible once install() has exported the package to us.
  static final class Xform {
    // ((Consumer) System.getProperties().get(FRAME)).accept(null) at the top of runTick
    static byte[] patchFrame(byte[] buf) {
      jdk.internal.org.objectweb.asm.ClassReader cr = new jdk.internal.org.objectweb.asm.ClassReader(buf);
      jdk.internal.org.objectweb.asm.ClassWriter cw =
          new jdk.internal.org.objectweb.asm.ClassWriter(cr, jdk.internal.org.objectweb.asm.ClassWriter.COMPUTE_MAXS);
      final int api = jdk.internal.org.objectweb.asm.Opcodes.ASM9;
      cr.accept(new jdk.internal.org.objectweb.asm.ClassVisitor(api, cw) {
        @Override
        public jdk.internal.org.objectweb.asm.MethodVisitor visitMethod(int access, String name, String desc,
                                                                       String sig, String[] ex) {
          jdk.internal.org.objectweb.asm.MethodVisitor mv = super.visitMethod(access, name, desc, sig, ex);
          if (!RUN_TICK.equals(name) || !"(Z)V".equals(desc)) return mv;
          framePatched = true;
          return new jdk.internal.org.objectweb.asm.MethodVisitor(api, mv) {
            @Override public void visitCode() {
              super.visitCode();
              super.visitMethodInsn(jdk.internal.org.objectweb.asm.Opcodes.INVOKESTATIC,
                  "java/lang/System", "getProperties", "()Ljava/util/Properties;", false);
              super.visitLdcInsn(Hooks.FRAME);
              super.visitMethodInsn(jdk.internal.org.objectweb.asm.Opcodes.INVOKEVIRTUAL,
                  "java/util/Properties", "get", "(Ljava/lang/Object;)Ljava/lang/Object;", false);
              super.visitTypeInsn(jdk.internal.org.objectweb.asm.Opcodes.CHECKCAST, "java/util/function/Consumer");
              super.visitInsn(jdk.internal.org.objectweb.asm.Opcodes.ACONST_NULL);
              super.visitMethodInsn(jdk.internal.org.objectweb.asm.Opcodes.INVOKEINTERFACE,
                  "java/util/function/Consumer", "accept", "(Ljava/lang/Object;)V", true);
            }
          };
        }
      }, 0);
      return cw.toByteArray();
    }

    static byte[] patch(byte[] buf) {
      jdk.internal.org.objectweb.asm.ClassReader cr = new jdk.internal.org.objectweb.asm.ClassReader(buf);
      jdk.internal.org.objectweb.asm.ClassWriter cw =
          new jdk.internal.org.objectweb.asm.ClassWriter(cr, jdk.internal.org.objectweb.asm.ClassWriter.COMPUTE_MAXS);
      final int api = jdk.internal.org.objectweb.asm.Opcodes.ASM9;
      cr.accept(new jdk.internal.org.objectweb.asm.ClassVisitor(api, cw) {
        @Override
        public jdk.internal.org.objectweb.asm.MethodVisitor visitMethod(int access, String name, String desc,
                                                                       String sig, String[] ex) {
          jdk.internal.org.objectweb.asm.MethodVisitor mv = super.visitMethod(access, name, desc, sig, ex);
          if (!SEND_POSITION.equals(name) || !"()V".equals(desc)) return mv;
          patched = true;
          return new jdk.internal.org.objectweb.asm.MethodVisitor(api, mv) {
            // ((Consumer) System.getProperties().get(key)).accept(this): JDK types
            // only, so the game's class loader can resolve it (see Hooks). No
            // branches, so the method needs no new stack map frames.
            private void call(String key, boolean withThis) {
              super.visitMethodInsn(jdk.internal.org.objectweb.asm.Opcodes.INVOKESTATIC,
                  "java/lang/System", "getProperties", "()Ljava/util/Properties;", false);
              super.visitLdcInsn(key);
              super.visitMethodInsn(jdk.internal.org.objectweb.asm.Opcodes.INVOKEVIRTUAL,
                  "java/util/Properties", "get", "(Ljava/lang/Object;)Ljava/lang/Object;", false);
              super.visitTypeInsn(jdk.internal.org.objectweb.asm.Opcodes.CHECKCAST, "java/util/function/Consumer");
              // at a return `this` may already be dead in the frame (javac drops it):
              // only the entry call passes it; the exit call passes null
              if (withThis) super.visitVarInsn(jdk.internal.org.objectweb.asm.Opcodes.ALOAD, 0);
              else super.visitInsn(jdk.internal.org.objectweb.asm.Opcodes.ACONST_NULL);
              super.visitMethodInsn(jdk.internal.org.objectweb.asm.Opcodes.INVOKEINTERFACE,
                  "java/util/function/Consumer", "accept", "(Ljava/lang/Object;)V", true);
            }
            @Override public void visitCode() { super.visitCode(); call(Hooks.PRE, true); }
            @Override public void visitInsn(int op) {
              if (op == jdk.internal.org.objectweb.asm.Opcodes.RETURN) call(Hooks.POST, false);
              super.visitInsn(op);
            }
          };
        }
      }, 0);
      return cw.toByteArray();
    }
  }
}
