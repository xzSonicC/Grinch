// GRINCH external-mode agent for Minecraft 1.21.11 (external mode).
//
// Loaded into the running game via the JVM Attach API (agentmain), connects OUT to
// the external client on 127.0.0.1:<port> and mirrors what the internal DLL does
// via JNI -- same intermediary names (Names.java, generated from core/interop/mc_names.h).
//
//   'S' frames: snapshot at ~20 Hz -- camera, self, 37 inventory stacks, entities,
//              player list, chat, open container (byte-identical semantics to the
//              internal buildSnapshot; ExternalGame.cpp decodes)
//   'B' frames: 48x64x48 block volume around the player (palette-compressed),
//              pushed on chunk-cross or every 5 s
//   'R' frames: replies ('block <name>', 'pong')
//   commands in: ASCII lines (attack/useon/rot/key/click/...) run on the render thread
//
// Threading: all game access happens on the render thread, marshalled through
// Minecraft.executeIfPossible(Runnable) (method_40000, inherited from class_1255).
// A daemon IO thread owns the socket; the render thread only enqueues into a
// drop-oldest queue, so a stalled overlay can never stall the game.
package grinch.agent;

import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.InputStreamReader;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Executors;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

final class Agent {
  private Agent() {}

  private static final int MAGIC = 0x47524E31; // 'GRN1'

  // ---------------- connection state ----------------
  private static volatile int g_port = 7866;
  private static volatile Socket g_sock = null;
  private static final LinkedBlockingQueue<byte[]> g_sendQ = new LinkedBlockingQueue<>(256);

  // ---------------- game caches ----------------
  private static volatile Object g_mc = null;                            // Minecraft instance
  private static final Map<Integer, Object> g_entById = new HashMap<>();  // network id -> entity (this frame)
  private static final IdentityHashMap<Object, String> g_stateNames = new IdentityHashMap<>(); // BlockState -> name
  private static int g_lastVolChunkX = Integer.MIN_VALUE, g_lastVolChunkZ = Integer.MIN_VALUE;
  private static long g_lastVolMs = 0L;

  // Reflection caches.
  private static ClassLoader g_loader = null;
  private static final Map<String, Class<?>> g_classes = new HashMap<>();
  private static final Map<String, Field> g_fields = new HashMap<>();
  private static final Map<String, Method> g_methods = new HashMap<>();
  private static final Map<String, Constructor<?>> g_ctors = new HashMap<>();
  private static final Map<String, Object> g_statics = new HashMap<>(); // static fields: enums, registries

  // ================================================================ entry
  private static volatile boolean g_ioLive = false;
  private static volatile java.lang.instrument.Instrumentation g_inst = null;
  private static boolean g_hookTried = false;
  static volatile String g_hookState = "off: not installed";

  // ---- tick hook callbacks (Hooks -> here), LocalPlayer.sendPosition on the
  // game thread. silent_hold N: for the next N movement packets the server is
  // sent the held rotation; the camera rotation is put back right after.
  private static volatile float g_holdYaw, g_holdPitch;
  private static volatile int g_holdPackets = 0;
  private static float g_preYaw, g_prePitch;
  private static boolean g_preSwapped = false;
  private static Object g_prePlayer = null;
  static volatile long g_hookCalls = 0;

  static void hookPreSend(Object pl) {
    g_hookCalls++;
    if (g_holdPackets <= 0 || pl == null) return;
    g_preYaw = ff(pl, Names.Ent.f_yRot);
    g_prePitch = ff(pl, Names.Ent.f_xRot);
    sf(pl, Names.Ent.f_yRot, g_holdYaw);
    sf(pl, Names.Ent.f_xRot, g_holdPitch);
    g_preSwapped = true;
    g_prePlayer = pl;
  }
  // post: the injected code passes null (at a return the method may have dropped
  // `this` from its locals, so loading it there fails verification); the player
  // saved by the matching pre call is used instead
  static void hookPostSend(Object ignored) {
    Object pl = g_prePlayer;
    g_prePlayer = null;
    if (!g_preSwapped || pl == null) return;
    g_preSwapped = false;
    sf(pl, Names.Ent.f_yRot, g_preYaw);
    sf(pl, Names.Ent.f_xRot, g_prePitch);
    g_holdPackets--;
  }
  static void logHook(String m) { log("tick hook: " + m); }
  private static volatile ScheduledExecutorService g_sched = null;

  // The JVM prefers this overload: it hands us Instrumentation for the tick hook.
  public static void agentmain(String args, java.lang.instrument.Instrumentation inst) {
    if (inst != null) g_inst = inst;
    agentmain(args);
  }

  public static void agentmain(String args) {
    try {
      int prevPort = g_port;
      if (args != null) {
        for (String p : args.split(",")) {
          if (p.startsWith("port=")) {
            try { g_port = Integer.parseInt(p.substring(5).trim()); } catch (NumberFormatException ignored) {}
          }
        }
      }
      g_loader = findGameLoader();
      if (g_loader == null) { log("no game classloader found"); return; }
      synchronized (Agent.class) { // the tick hook: once per game JVM
        if (!g_hookTried) {
          g_hookTried = true;
          g_hookState = TickHook.install(g_inst, g_loader);
          log("tick hook: " + g_hookState);
        }
      }

      // Re-attach safe: another engine (mode switch, engine restart) runs this
      // method again. The io loop and tick scheduler are single-flight -- a
      // second pair would fight over the shared g_sock, flapping the engine's
      // agent socket every couple of seconds and dropping one-shot RPCs.
      // Both read the live g_port, so updating it (and dropping the socket
      // serving the previous port) is all a re-attach needs.
      synchronized (Agent.class) {
        if (!g_ioLive) {
          g_ioLive = true;
          Thread io = new Thread(Agent::ioLoop, "GRINCH-IO");
          io.setDaemon(true);
          io.start();
        }
        if (g_sched == null) {
          g_sched = Executors.newSingleThreadScheduledExecutor(r -> {
            Thread t = new Thread(r, "GRINCH-Tick");
            t.setDaemon(true);
            return t;
          });
          g_sched.scheduleAtFixedRate(Agent::gameTick, 50, 50, TimeUnit.MILLISECONDS);
          // only without the frame hook (hookFrame): Windows wakes this timer about 64 times a second
          g_sched.scheduleAtFixedRate(Agent::aimPump, 4, 4, TimeUnit.MILLISECONDS);
          g_sched.scheduleAtFixedRate(Agent::fcPump, 4, 4, TimeUnit.MILLISECONDS);
        }
      }
      if (g_port != prevPort) {
        Socket old = g_sock; // serving the previous engine: drop it so the io
        if (old != null)    // loop reconnects to the new port
          try { old.close(); } catch (Throwable ignored) {}
      }
      log("agent up (port " + g_port + ")");
    } catch (Throwable t) {
      log("agentmain failed: " + t);
    }
  }

  // The Knot classloader: probe live threads' context classloaders for one that can
  // see net.minecraft.class_310 (the render thread's context classloader is Knot).
  private static ClassLoader findGameLoader() {
    List<ClassLoader> candidates = new ArrayList<>();
    for (Thread t : Thread.getAllStackTraces().keySet()) {
      ClassLoader cl = t.getContextClassLoader();
      if (cl != null && !candidates.contains(cl)) candidates.add(cl);
    }
    ClassLoader ccl = Thread.currentThread().getContextClassLoader();
    if (ccl != null && !candidates.contains(ccl)) candidates.add(ccl);
    if (!candidates.contains(ClassLoader.getSystemClassLoader()))
      candidates.add(ClassLoader.getSystemClassLoader());
    ClassLoader mine = Agent.class.getClassLoader();
    if (mine != null && !candidates.contains(mine)) candidates.add(mine);
    for (ClassLoader cl : candidates) {
      try {
        Class.forName(Names.Mc.kClass, false, cl);
        return cl;
      } catch (Throwable ignored) {}
    }
    return null;
  }

  // ================================================================ reflection core
  private static Class<?> C(String name) {
    Class<?> c = g_classes.get(name);
    if (c == null) {
      try { c = Class.forName(name, true, g_loader); }
      catch (Throwable t) { c = void.class; } // negative cache marker
      g_classes.put(name, c);
    }
    return c == void.class ? null : c;
  }

  private static Field F(Class<?> c, String name) {
    if (c == null) return null;
    String key = c.getName() + "#" + name;
    Field f = g_fields.get(key);
    if (f == null && !g_fields.containsKey(key)) {
      Class<?> k = c;
      while (k != null) {
        try {
          f = k.getDeclaredField(name);
          f.setAccessible(true);
          break;
        } catch (NoSuchFieldException e) {
          k = k.getSuperclass();
        } catch (Throwable t) {
          break;
        }
      }
      g_fields.put(key, f);
    }
    return f;
  }

  // JNI-style exact descriptor matching with a hierarchy walk (mirrors the C++ side).
  private static Method M(Class<?> c, String name, String desc) {
    if (c == null) return null;
    String key = c.getName() + "#" + name + desc;
    Method found = g_methods.get(key);
    if (found == null && !g_methods.containsKey(key)) {
      Class<?> k = c;
      while (k != null) {
        for (Method m : k.getDeclaredMethods()) {
          if (m.getName().equals(name) && descOf(m).equals(desc)) {
            m.setAccessible(true);
            found = m;
            break;
          }
        }
        if (found != null) break;
        k = k.getSuperclass();
      }
      // interface default methods (e.g. LevelAccessor.getDifficulty): the class
      // chain never declares them, so search every implemented interface too
      if (found == null) found = interfaceMethod(c, name, desc, new java.util.HashSet<>());
      g_methods.put(key, found);
    }
    return found;
  }

  private static Method interfaceMethod(Class<?> c, String name, String desc, java.util.Set<Class<?>> seen) {
    for (Class<?> k = c; k != null; k = k.getSuperclass()) {
      for (Class<?> i : k.getInterfaces()) {
        if (!seen.add(i)) continue;
        for (Method m : i.getDeclaredMethods()) {
          if (m.getName().equals(name) && descOf(m).equals(desc)) {
            m.setAccessible(true);
            return m;
          }
        }
        Method sub = interfaceMethod(i, name, desc, seen);
        if (sub != null) return sub;
      }
    }
    return null;
  }

  private static Constructor<?> CT(Class<?> c, String desc) {
    if (c == null) return null;
    String key = c.getName() + "#" + desc;
    Constructor<?> found = g_ctors.get(key);
    if (found == null && !g_ctors.containsKey(key)) {
      for (Constructor<?> ctor : c.getDeclaredConstructors()) {
        if (ctorOf(ctor).equals(desc)) {
          ctor.setAccessible(true);
          found = ctor;
          break;
        }
      }
      g_ctors.put(key, found);
    }
    return found;
  }

  private static String descOf(Method m) {
    StringBuilder sb = new StringBuilder("(");
    for (Class<?> p : m.getParameterTypes()) typeDesc(sb, p);
    sb.append(')');
    typeDesc(sb, m.getReturnType());
    return sb.toString();
  }

  private static String ctorOf(Constructor<?> c) {
    StringBuilder sb = new StringBuilder("(");
    for (Class<?> p : c.getParameterTypes()) typeDesc(sb, p);
    sb.append(")V");
    return sb.toString();
  }

  private static void typeDesc(StringBuilder sb, Class<?> t) {
    if (t == int.class) sb.append('I');
    else if (t == boolean.class) sb.append('Z');
    else if (t == byte.class) sb.append('B');
    else if (t == short.class) sb.append('S');
    else if (t == long.class) sb.append('J');
    else if (t == char.class) sb.append('C');
    else if (t == float.class) sb.append('F');
    else if (t == double.class) sb.append('D');
    else if (t == void.class) sb.append('V');
    else if (t.isArray()) sb.append('L').append(t.getName().replace('.', '/')).append(';');
    else sb.append('L').append(t.getName().replace('.', '/')).append(';');
  }

  // ---- typed accessors (exceptions become null/0, like the C++ clearEx() behavior) ----
  private static Object gf(Object o, String name) {
    if (o == null) return null;
    try {
      Field f = F(o.getClass(), name);
      return f != null ? f.get(o) : null;
    } catch (Throwable t) { return null; }
  }
  private static void sf(Object o, String name, Object v) {
    if (o == null) return;
    try {
      Field f = F(o.getClass(), name);
      if (f != null) f.set(o, v);
    } catch (Throwable ignored) {}
  }
  private static float ff(Object o, String name) {
    Object v = gf(o, name);
    return v instanceof Number ? ((Number) v).floatValue() : 0f;
  }
  private static double df(Object o, String name) {
    Object v = gf(o, name);
    return v instanceof Number ? ((Number) v).doubleValue() : 0.0;
  }
  private static int fi(Object o, String name) {
    Object v = gf(o, name);
    return v instanceof Number ? ((Number) v).intValue() : 0;
  }
  private static boolean fb(Object o, String name) {
    Object v = gf(o, name);
    return v instanceof Boolean && (Boolean) v;
  }
  private static Object call(Object o, String name, String desc, Object... args) {
    if (o == null) return null;
    try {
      Method m = M(o.getClass(), name, desc);
      return m != null ? m.invoke(o, args) : null;
    } catch (Throwable t) {
      return null;
    }
  }
  private static float callF(Object o, String name, String desc, Object... args) {
    Object r = call(o, name, desc, args);
    return r instanceof Number ? ((Number) r).floatValue() : 0f;
  }
  private static int callI(Object o, String name, String desc, Object... args) {
    Object r = call(o, name, desc, args);
    return r instanceof Number ? ((Number) r).intValue() : 0;
  }
  private static boolean callB(Object o, String name, String desc, Object... args) {
    Object r = call(o, name, desc, args);
    return r instanceof Boolean && (Boolean) r;
  }
  private static Object newInst(String cls, String ctorDesc, Object... args) {
    try {
      Constructor<?> c = CT(C(cls), ctorDesc);
      return c != null ? c.newInstance(args) : null;
    } catch (Throwable t) {
      return null;
    }
  }
  // Cached static field value (enum constants, registries).
  private static Object sv(String cls, String field) {
    String key = cls + "#" + field;
    if (!g_statics.containsKey(key)) {
      Object v = null;
      try {
        Field f = F(C(cls), field);
        if (f != null && Modifier.isStatic(f.getModifiers())) v = f.get(null);
      } catch (Throwable ignored) {}
      g_statics.put(key, v);
    }
    return g_statics.get(key);
  }

  // ================================================================ singletons (render thread)
  private static Object mc() {
    Object m = g_mc;
    if (m != null) return m;
    Class<?> c = C(Names.Mc.kClass);
    // static method_1551: Method.invoke ignores the receiver for statics
    try {
      Method mm = M(c, Names.Mc.m_getInstance, Names.Mc.md_getInstance);
      if (mm != null) m = mm.invoke(null);
    } catch (Throwable ignored) {}
    g_mc = m;
    return m;
  }
  private static Object player()   { return gf(mc(), Names.Mc.f_player); }
  private static Object level()    { return gf(mc(), Names.Mc.f_level); }
  private static Object gameMode() { return gf(mc(), Names.Mc.f_gameMode); }
  private static Object options()  { return gf(mc(), Names.Mc.f_options); }
  private static Object server()   { return gf(mc(), Names.Mc.f_singleplayerServer); }

  // Marshal work onto the render thread via executeIfPossible (inherited class_1255).
  private static void mcExecute(Runnable r) {
    call(mc(), Names.Mc.m_executeIfPossible, Names.Mc.md_executeIfPossible, r);
  }

  private static void gameTick() {
    try {
      if (g_sock == null) return;
      mcExecute(Agent::runSnapshot);
    } catch (Throwable ignored) {}
  }

  // ---- every game frame, render thread (Minecraft.runTick, see TickHook): what internal
  // mode gets from its render hook. Aim and Freecam step here, so they move in the same
  // frames as the mouse, and the engine gets the live view.
  private static volatile boolean g_frameHooked = false;
  private static final long LIVE_GAP_NS = 4_000_000L;
  private static long g_liveLastNs;
  private static int g_perfFrames, g_perfAim, g_perfLive;

  static void hookFrame() {
    g_frameHooked = true;
    g_perfFrames++;
    if (g_fcWant || g_fcCam != null) fcStep(); // hands the camera back after the engine is gone too
    if (g_sock == null) return;
    aimStep();
    liveStep();
  }

  // Between snapshots the engine would decide from a view up to 50 ms old: "L" is the rotation
  // and camera only, cheap enough for every frame.
  private static void liveStep() {
    try {
      long now = System.nanoTime();
      if (g_silentSaved || now - g_liveLastNs < LIVE_GAP_NS) return; // a silent aim is not where the player looks
      Object pl = player();
      Object m = mc();
      if (pl == null || m == null) return;
      Object cam = gf(gf(m, Names.Mc.f_gameRenderer), Names.Gr.f_mainCamera);
      Object camPos = cam != null ? gf(cam, Names.Cam.f_position) : null;
      if (camPos == null) return;
      g_liveLastNs = now;
      java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(1 + 7 * 4);
      b.put((byte) 'L');
      b.putFloat(ff(pl, Names.Ent.f_yRot));
      b.putFloat(ff(pl, Names.Ent.f_xRot));
      b.putFloat((float) df(camPos, Names.V3.f_x));
      b.putFloat((float) df(camPos, Names.V3.f_y));
      b.putFloat((float) df(camPos, Names.V3.f_z));
      b.putFloat(ff(cam, Names.Cam.f_yRot));
      b.putFloat(ff(cam, Names.Cam.f_xRot));
      enqueue(b.array());
      g_perfLive++;
    } catch (Throwable t) { log("live: " + t); }
  }

  // ---- live aim. An absolute "rot" computed in the engine overwrites the mouse movement
  // made since, and lags the target. "aimto" hands over the goal + rate instead, and the
  // render thread steps from the LIVE rotation (same exponential curve as the engine's
  // rotation manager). The goal expires when the engine stops refreshing it.
  // silent rotation scope (silent_begin / silent_end / silent_commit), render thread
  private static boolean g_silentSaved = false;
  private static float g_sYaw, g_sPitch, g_sYawO, g_sPitchO;

  private static final long AIM_HOLD_NS = 50_000_000L;
  private static volatile float g_aimYaw, g_aimPitch, g_aimRateY, g_aimRateP;
  // aimat: the goal is entity(g_aimEnt).position + offset, re-aimed every frame
  private static volatile int g_aimEnt = -1;
  private static volatile float g_aimOx, g_aimOy, g_aimOz, g_aimJitter;
  private static volatile long g_aimUntilNs = 0, g_aimLastNs = 0;
  private static final java.util.concurrent.atomic.AtomicBoolean g_aimQueued =
      new java.util.concurrent.atomic.AtomicBoolean(false);

  private static void aimPump() { // scheduler thread: at most one step queued at a time
    try {
      if (g_frameHooked) return;
      if (g_sock == null || System.nanoTime() > g_aimUntilNs) { g_aimLastNs = 0; return; }
      if (g_aimQueued.compareAndSet(false, true)) mcExecute(Agent::aimStep);
    } catch (Throwable ignored) { g_aimQueued.set(false); }
  }

  private static void aimStep() { // render thread
    g_aimQueued.set(false);
    try {
      long now = System.nanoTime();
      if (now > g_aimUntilNs) { g_aimLastNs = 0; return; }
      float dt = g_aimLastNs == 0 ? 0.016f : Math.min(0.1f, (now - g_aimLastNs) / 1e9f);
      g_aimLastNs = now;
      Object pl = player();
      if (pl == null) return;
      g_perfAim++;
      float yaw = ff(pl, Names.Ent.f_yRot), pitch = ff(pl, Names.Ent.f_xRot);
      if (g_aimEnt >= 0) { // live goal: our eye -> the entity's current position + offset
        Object ent = g_entById.get(g_aimEnt);
        // aim where both are DRAWN this frame (between the last two ticks): the raw
        // tick position made the goal jump 20 times a second
        Object dtr = call(mc(), Names.Mc.m_getDeltaTracker, Names.Mc.md_getDeltaTracker);
        float pt = dtr != null ? callF(dtr, Names.Dt.m_getGameTimeDeltaPartialTick,
                                       Names.Dt.md_getGameTimeDeltaPartialTick, Boolean.TRUE) : 1f;
        Object eye = call(pl, Names.Ent.m_getEyePosition, Names.Ent.md_getEyePosition, Float.valueOf(pt));
        Object epos = ent != null ? gf(ent, Names.Ent.f_position) : null;
        if (eye == null || epos == null) { g_aimUntilNs = 0; return; } // target gone: stop
        double ex = df(ent, Names.Ent.f_xo), ey = df(ent, Names.Ent.f_yo), ez = df(ent, Names.Ent.f_zo);
        double tx = ex + (df(epos, Names.V3.f_x) - ex) * pt;
        double ty = ey + (df(epos, Names.V3.f_y) - ey) * pt;
        double tz = ez + (df(epos, Names.V3.f_z) - ez) * pt;
        double dx = tx + g_aimOx - df(eye, Names.V3.f_x);
        double dy = ty + g_aimOy - df(eye, Names.V3.f_y);
        double dz = tz + g_aimOz - df(eye, Names.V3.f_z);
        g_aimYaw = (float) Math.toDegrees(Math.atan2(dz, dx)) - 90f + g_aimJitter;
        g_aimPitch = (float) -Math.toDegrees(Math.atan2(dy, Math.sqrt(dx * dx + dz * dz)));
      }
      float ay = 1f - (float) Math.exp(-g_aimRateY * 2.2f * dt);
      float dy = g_aimYaw - yaw;
      dy = ((dy % 360f) + 540f) % 360f - 180f; // wrap to [-180, 180)
      // move the previous-tick rotation by the same step, exactly like mouse input
      // (Entity.turn): frames are drawn BETWEEN yRotO and yRot, so moving yRot alone
      // smeared each step across the tick and snapped at every tick boundary
      float stepY = dy * ay;
      sf(pl, Names.Ent.f_yRot, yaw + stepY);
      sf(pl, Names.Ent.f_yRotO, ff(pl, Names.Ent.f_yRotO) + stepY);
      if (g_aimRateP >= 0f) {
        float ap = 1f - (float) Math.exp(-g_aimRateP * 2.2f * dt);
        float np = Math.max(-89f, Math.min(89f, pitch + (g_aimPitch - pitch) * ap));
        sf(pl, Names.Ent.f_xRot, np);
        sf(pl, Names.Ent.f_xRotO, Math.max(-90f, Math.min(90f, ff(pl, Names.Ent.f_xRotO) + (np - pitch))));
      }
    } catch (Throwable t) { log("aim: " + t); }
  }

  // ---- freecam. The camera leaves the body through the game's own camera entity
  // (what spectating uses): a stand-in player, never added to the world, moved here
  // every frame. LocalPlayer then ignores its input and stops sending movement, so
  // the body gets an empty input (held keys must not reach the server) and its
  // movement packets go out from here, once per tick: the server sees a player
  // standing where you left it, falling and taking knockback as usual.
  // Frame order: tasks (this step) -> ticks -> mouse -> render. Mouse movement lands on
  // the body's rotation after the ticks and is moved to the camera before the next.
  private static volatile boolean g_fcWant = false;
  private static volatile float g_fcSpeed = 1.2f, g_fcVertical = 0.9f;
  private static volatile Object g_fcCam = null;
  private static Object g_fcPlayer, g_fcLevel, g_fcInput, g_fcPerspective, g_missHit;
  private static float g_fcYaw, g_fcPitch, g_fcBodyYaw, g_fcBodyPitch, g_fcPinPitch;
  private static double g_fcX, g_fcY, g_fcZ;
  private static long g_fcLastNs;
  private static int g_fcTick;
  private static boolean g_fcFailed = false;
  private static final java.util.concurrent.atomic.AtomicBoolean g_fcQueued =
      new java.util.concurrent.atomic.AtomicBoolean(false);

  private static void fcPump() { // scheduler thread: at most one step queued at a time
    try {
      if (g_frameHooked || (!g_fcWant && g_fcCam == null)) return;
      if (g_fcQueued.compareAndSet(false, true)) mcExecute(Agent::fcStep);
    } catch (Throwable ignored) { g_fcQueued.set(false); }
  }

  private static Object missHit() {
    if (g_missHit == null) {
      try {
        g_missHit = M(C(Names.Bhr.kClass), Names.Bhr.m_miss, Names.Bhr.md_miss).invoke(null,
            newInst(Names.V3C.kClass, Names.V3C.cd_ctor, Double.valueOf(0), Double.valueOf(0), Double.valueOf(0)),
            sv(Names.Dir.kClass, Names.Dir.sf_UP),
            newInst(Names.BpC.kClass, Names.BpC.cd_ctor, Integer.valueOf(0), Integer.valueOf(0), Integer.valueOf(0)));
      } catch (Throwable t) { log("miss hit: " + t); }
    }
    return g_missHit;
  }

  // Minecraft.handleKeybinds: no clicks behind a screen or while using an item
  private static boolean canClick(Object m, Object pl) {
    return m != null && pl != null && gf(m, Names.Mc.f_screen) == null
        && !callB(pl, Names.Liv.m_isUsingItem, Names.Liv.md_isUsingItem);
  }

  // Every GRINCH click is the game's own, what the mouse button runs: Minecraft.startAttack or
  // startUseItem. It swings, sends and costs what it does in the game's code, not here.
  // aim stands in for the crosshair's hit result during that one call.
  private static void gameClick(Object m, Object pl, boolean left, Object aim) {
    if (!canClick(m, pl)) return;
    Object crosshair = gf(m, Names.Mc.f_hitResult);
    if (aim != null) sf(m, Names.Mc.f_hitResult, aim);
    if (left) {
      sf(m, Names.Mc.f_missTime, Integer.valueOf(0)); // a miss holds clicks back until the button is let go: this is a new press
      call(m, Names.Mc.m_startAttack, Names.Mc.md_startAttack);
      if (g_fcCam != null) sf(m, Names.Mc.f_missTime, Integer.valueOf(10000)); // Freecam keeps the mouse's clicks off
    } else {
      call(m, Names.Mc.m_startUseItem, Names.Mc.md_startUseItem);
    }
    if (aim != null) sf(m, Names.Mc.f_hitResult, crosshair);
  }

  // a left click on ent, wherever the crosshair is
  private static void clickEntity(Object m, Object pl, Object ent) {
    Object hr = m != null ? gf(m, Names.Mc.f_hitResult) : null;
    // already under the crosshair: the game's own result, with its real hit point
    if (hr != null && isInst(hr, Names.Ehr.kClass) && call(hr, Names.Ehr.m_getEntity, Names.Ehr.md_getEntity) == ent) {
      gameClick(m, pl, true, null);
      return;
    }
    Object aim = newInst(Names.EhrC.kClass, Names.EhrC.cd_ctor, ent);
    if (aim != null) gameClick(m, pl, true, aim);
  }

  private static boolean fcEnter(Object m, Object pl, Object lv) {
    if (g_fcFailed) return false;
    Object opt = options();
    Object perspective = call(opt, Names.Opt.m_getCameraType, Names.Opt.md_getCameraType);
    Object cam = newInst(Names.Rp.kClass, Names.Rp.cd_ctor, lv,
        call(pl, Names.Pl.m_getGameProfile, Names.Pl.md_getGameProfile));
    Object input = newInst(Names.Inp.kClass, Names.Inp.cd_ctor);
    Object currentCamera = gf(gf(m, Names.Mc.f_gameRenderer), Names.Gr.f_mainCamera);
    boolean cameraReady = fb(currentCamera, Names.Cam.f_initialized);
    Object eye = cameraReady ? gf(currentCamera, Names.Cam.f_position)
        : call(pl, Names.Ent.m_getEyePosition, Names.Ent.md_getEyePosition, Float.valueOf(1f));
    if (cam == null || input == null || missHit() == null || eye == null || perspective == null) {
      log("freecam: setup failed");
      g_fcFailed = true;
      return false;
    }
    // the HUD reads the camera entity: your hotbar, armor and hunger, not the stand-in's
    sf(cam, Names.Pl.f_inventory, gf(pl, Names.Pl.f_inventory));
    sf(cam, Names.Pl.f_foodData, gf(pl, Names.Pl.f_foodData));
    sf(cam, Names.Liv.f_attributes, gf(pl, Names.Liv.f_attributes));
    sf(cam, Names.Liv.f_equipment, gf(pl, Names.Liv.f_equipment));
    g_fcX = df(eye, Names.V3.f_x);
    g_fcY = df(eye, Names.V3.f_y) - callF(cam, Names.Ent.m_getEyeHeight, Names.Ent.md_getEyeHeight);
    g_fcZ = df(eye, Names.V3.f_z);
    g_fcBodyYaw = ff(pl, Names.Ent.f_yRot);
    g_fcBodyPitch = ff(pl, Names.Ent.f_xRot);
    g_fcYaw = cameraReady ? ff(currentCamera, Names.Cam.f_yRot) : g_fcBodyYaw;
    g_fcPitch = cameraReady ? ff(currentCamera, Names.Cam.f_xRot) : g_fcBodyPitch;
    // Entity.turn clamps pitch at 90: a body looking straight down or up would eat the mouse
    g_fcPinPitch = Math.max(-80f, Math.min(80f, g_fcBodyPitch));
    sf(pl, Names.Ent.f_xRot, g_fcPinPitch);
    sf(pl, Names.Ent.f_xRotO, g_fcPinPitch);
    g_fcInput = gf(pl, Names.Lp.f_input);
    sf(pl, Names.Lp.f_input, input);
    // only a camera-controlling player refreshes these: a held W would keep walking the body
    sf(pl, Names.Liv.f_xxa, Float.valueOf(0f));
    sf(pl, Names.Liv.f_zza, Float.valueOf(0f));
    sf(pl, Names.Liv.f_jumping, Boolean.FALSE);
    g_aimUntilNs = 0;
    g_fcPlayer = pl;
    g_fcLevel = lv;
    g_fcPerspective = perspective;
    g_fcTick = fi(pl, Names.Ent.f_tickCount);
    g_fcLastNs = System.nanoTime();
    g_fcCam = cam;
    call(opt, Names.Opt.m_setCameraType, Names.Opt.md_setCameraType, sv(Names.Ct.kClass, Names.Ct.sf_FIRST_PERSON));
    call(m, Names.Mc.m_setCameraEntity, Names.Mc.md_setCameraEntity, cam);
    return true;
  }

  private static void fcLeave(Object m, Object pl) {
    Object cur = gf(m, Names.Mc.f_cameraEntity);
    if (pl != null && (cur == g_fcCam || cur == null)) call(m, Names.Mc.m_setCameraEntity, Names.Mc.md_setCameraEntity, pl);
    if (g_fcPlayer != null) {
      sf(g_fcPlayer, Names.Lp.f_input, g_fcInput);
      sf(g_fcPlayer, Names.Ent.f_yRot, g_fcBodyYaw);
      sf(g_fcPlayer, Names.Ent.f_yRotO, g_fcBodyYaw);
      sf(g_fcPlayer, Names.Ent.f_xRot, g_fcBodyPitch);
      sf(g_fcPlayer, Names.Ent.f_xRotO, g_fcBodyPitch);
    }
    if (g_fcPerspective != null) {
      call(options(), Names.Opt.m_setCameraType, Names.Opt.md_setCameraType, g_fcPerspective);
    }
    sf(m, Names.Mc.f_missTime, Integer.valueOf(0));
    g_fcCam = null;
    g_fcPlayer = g_fcLevel = g_fcInput = g_fcPerspective = null;
  }

  private static boolean fcKey(Object opt, String key) {
    return callB(gf(opt, key), Names.Key.m_isDown, Names.Key.md_isDown);
  }

  private static void fcStep() { // render thread
    g_fcQueued.set(false);
    try {
      Object m = mc(), pl = player(), lv = level();
      if (g_fcCam != null && (!g_fcWant || pl != g_fcPlayer || lv != g_fcLevel
                              || gf(m, Names.Mc.f_cameraEntity) != g_fcCam)) {
        if (g_fcWant) g_fcFailed = true; // require a fresh toggle after changing worlds
        fcLeave(m, pl);
      }
      if (!g_fcWant || pl == null || lv == null) return;
      if (g_fcCam == null && !fcEnter(m, pl, lv)) return;
      Object cam = g_fcCam;

      if (!g_silentSaved) { // a module's aimed action is not mouse movement
        float yaw = g_fcYaw + ff(pl, Names.Ent.f_yRot) - g_fcBodyYaw;
        g_fcYaw = ((yaw % 360f) + 540f) % 360f - 180f;
        g_fcPitch = Math.max(-90f, Math.min(90f, g_fcPitch + ff(pl, Names.Ent.f_xRot) - g_fcPinPitch));
        sf(pl, Names.Ent.f_yRot, g_fcBodyYaw);
        sf(pl, Names.Ent.f_yRotO, g_fcBodyYaw);
        sf(pl, Names.Ent.f_xRot, g_fcPinPitch);
        sf(pl, Names.Ent.f_xRotO, g_fcPinPitch);
      }

      long now = System.nanoTime();
      double dt = Math.min(0.1, (now - g_fcLastNs) / 1e9);
      g_fcLastNs = now;
      Object opt = options();
      if (gf(m, Names.Mc.f_screen) == null && opt != null) {
        float f = (fcKey(opt, Names.Opt.f_keyUp) ? 1 : 0) - (fcKey(opt, Names.Opt.f_keyDown) ? 1 : 0);
        float s = (fcKey(opt, Names.Opt.f_keyLeft) ? 1 : 0) - (fcKey(opt, Names.Opt.f_keyRight) ? 1 : 0);
        float u = (fcKey(opt, Names.Opt.f_keyJump) ? 1 : 0) - (fcKey(opt, Names.Opt.f_keyShift) ? 1 : 0);
        double rad = Math.toRadians(g_fcYaw), sin = Math.sin(rad), cos = Math.cos(rad);
        double step = 10.0 * dt * (fcKey(opt, Names.Opt.f_keySprint) ? 1.8 : 1.0);
        double len = Math.hypot(f, s);
        if (len > 0) {
          g_fcX += (-sin * f + cos * s) * step * g_fcSpeed / len;
          g_fcZ += ( cos * f + sin * s) * step * g_fcSpeed / len;
        }
        g_fcY += u * step * g_fcVertical;
      }
      call(cam, Names.Ent.m_setPos, Names.Ent.md_setPos, newInst(Names.V3C.kClass, Names.V3C.cd_ctor,
          Double.valueOf(g_fcX), Double.valueOf(g_fcY), Double.valueOf(g_fcZ)));
      sf(cam, Names.Ent.f_xo, Double.valueOf(g_fcX));
      sf(cam, Names.Ent.f_yo, Double.valueOf(g_fcY));
      sf(cam, Names.Ent.f_zo, Double.valueOf(g_fcZ));
      sf(cam, Names.Ent.f_xOld, Double.valueOf(g_fcX));
      sf(cam, Names.Ent.f_yOld, Double.valueOf(g_fcY));
      sf(cam, Names.Ent.f_zOld, Double.valueOf(g_fcZ));
      sf(cam, Names.Ent.f_yRot, Float.valueOf(g_fcYaw));
      sf(cam, Names.Ent.f_yRotO, Float.valueOf(g_fcYaw));
      sf(cam, Names.Ent.f_xRot, Float.valueOf(g_fcPitch));
      sf(cam, Names.Ent.f_xRotO, Float.valueOf(g_fcPitch));

      // the HUD's hearts
      float hp = callF(pl, Names.Liv.m_getHealth, Names.Liv.md_getHealth);
      if (hp != callF(cam, Names.Liv.m_getHealth, Names.Liv.md_getHealth))
        call(cam, Names.Liv.m_setHealth, Names.Liv.md_setHealth, Float.valueOf(hp));
      float abs = callF(pl, Names.Liv.m_getAbsorptionAmount, Names.Liv.md_getAbsorptionAmount);
      if (abs != callF(cam, Names.Liv.m_getAbsorptionAmount, Names.Liv.md_getAbsorptionAmount))
        call(cam, Names.Liv.m_setAbsorptionAmount, Names.Liv.md_setAbsorptionAmount, Float.valueOf(abs));

      // the crosshair is picked from the camera, the hits would leave from the body:
      // no target for the next tick's clicks, and no left click at all
      sf(m, Names.Mc.f_hitResult, missHit());
      sf(m, Names.Mc.f_crosshairPickEntity, null);
      sf(m, Names.Mc.f_missTime, Integer.valueOf(10000));

      int tick = fi(pl, Names.Ent.f_tickCount);
      if (tick != g_fcTick) {
        g_fcTick = tick;
        if (!callB(pl, Names.Ent.m_isPassenger, Names.Ent.md_isPassenger)) {
          sf(pl, Names.Ent.f_xRot, Float.valueOf(g_fcBodyPitch));
          sf(m, Names.Mc.f_cameraEntity, pl);
          call(pl, Names.Lp.m_sendPosition, Names.Lp.md_sendPosition);
          sf(m, Names.Mc.f_cameraEntity, cam);
          sf(pl, Names.Ent.f_xRot, Float.valueOf(g_fcPinPitch));
        }
      }
    } catch (Throwable t) { log("freecam: " + t); }
  }

  // ================================================================ IO threads
  private static void ioLoop() {
    while (true) {
      DataOutputStream out = null;
      Socket s = null;
      boolean connected = false;
      try {
        int want = g_port; // snapshot: a re-attach can retarget g_port mid-connect
        s = new Socket();
        s.connect(new InetSocketAddress("127.0.0.1", want), 3000);
        if (g_port != want) throw new java.io.IOException("port retargeted during connect");
        s.setTcpNoDelay(true);
        out = new DataOutputStream(new java.io.BufferedOutputStream(s.getOutputStream(), 1 << 16));
        g_sock = s;
        connected = true;
        log("connected to overlay");
        enqueue(reply("hook " + g_hookState)); // tell the engine whether the tick hook is live

        final Socket sock = s;
        Thread reader = new Thread(() -> readCommands(sock), "GRINCH-Cmd");
        reader.setDaemon(true);
        reader.start();

        while (g_sock == s) {
          byte[] f = g_sendQ.poll(200, TimeUnit.MILLISECONDS);
          if (f == null) continue;
          out.writeInt(MAGIC);
          out.writeInt(f.length);
          out.write(f);
          while ((f = g_sendQ.poll()) != null) { // piggyback everything already queued
            out.writeInt(MAGIC);
            out.writeInt(f.length);
            out.write(f);
          }
          out.flush();
        }
      } catch (Throwable t) {
        log("io: " + t);
      }
      g_sock = null;
      if (s != null) try { s.close(); } catch (Throwable ignored) {}
      if (connected) restoreAfterEngine(); // engine gone: undo what it left behind
      try { Thread.sleep(2000); } catch (InterruptedException ie) { return; }
    }
  }

  // Game state the engine changes that outlives a single command. If the engine
  // goes away without undoing it (closed, killed, crashed, or its last commands
  // never arrived) the world would stay at a changed tick rate -- everything
  // crawling or racing -- or with server reads paused. Put it back ourselves.
  private static volatile boolean g_tickRateTouched = false;
  private static volatile boolean g_fakeLagHeld = false;

  // Vanilla name tags off, teams intact (a player's team is their color and who their
  // teammates are, so nobody may be moved out of one). A real team's tags are turned off on
  // the team, remembering its setting; only players with no team join our own team, and
  // never us: we would then count as everyone's teammate. Repeated while hidden, so new
  // players and server team updates are picked up.
  private static boolean g_tagsHidden = false;
  private static Object g_tagBoard = null;
  private static final IdentityHashMap<Object, Object> g_tagTeams = new IdentityHashMap<>(); // real team -> its own setting

  private static void setNametagsHidden(boolean hide) {
    g_tagsHidden = hide;
    Object lv = level();
    Object sb = lv != null ? call(lv, Names.Lvl.m_getScoreboard, Names.Lvl.md_getScoreboard) : null;
    if (sb == null) return;
    if (sb != g_tagBoard) { g_tagTeams.clear(); g_tagBoard = sb; } // a new world's scoreboard
    Object own = call(sb, Names.Sb.m_getPlayerTeam, Names.Sb.md_getPlayerTeam, "grinch_h");
    if (!hide) {
      for (Map.Entry<Object, Object> t : g_tagTeams.entrySet())
        call(t.getKey(), Names.Pt.m_setNameTagVisibility, Names.Pt.md_setNameTagVisibility, t.getValue());
      g_tagTeams.clear();
      Object members = own != null ? gf(own, Names.Pt.f_players) : null;
      if (members instanceof java.util.Collection)
        for (Object nm : new ArrayList<>((java.util.Collection<?>) members))
          call(sb, Names.Sb.m_removePlayerFromTeam, Names.Sb.md_removePlayerFromTeam, nm);
      return;
    }
    if (own == null) own = call(sb, Names.Sb.m_addPlayerTeam, Names.Sb.md_addPlayerTeam, "grinch_h");
    if (own == null) return;
    Object never = sv(Names.Tmv.kClass, Names.Tmv.sf_NEVER);
    call(own, Names.Pt.m_setNameTagVisibility, Names.Pt.md_setNameTagVisibility, never);
    List<?> players = (List<?>) gf(lv, Names.Cl.f_players);
    int n = players == null ? 0 : Math.min(players.size(), 256);
    Object self = player();
    for (int i = 0; i < n; i++) {
      Object p = players.get(i);
      if (p == self) continue;
      String nm = profileName(p);
      if (nm == null) continue;
      Object team = call(sb, Names.Sb.m_getPlayersTeam, Names.Sb.md_getPlayersTeam, nm);
      if (team == null) {
        call(sb, Names.Sb.m_addPlayerToTeam, Names.Sb.md_addPlayerToTeam, nm, own); // (String, PlayerTeam)
      } else if (team != own) {
        Object vis = call(team, Names.Tm.m_getNameTagVisibility, Names.Tm.md_getNameTagVisibility);
        if (vis != never) {
          g_tagTeams.put(team, vis);
          call(team, Names.Pt.m_setNameTagVisibility, Names.Pt.md_setNameTagVisibility, never);
        }
      }
    }
  }

  private static void restoreAfterEngine() {
    g_fcWant = false; // the freecam pump hands the camera back
    try {
      mcExecute(() -> {
        try {
          g_fcFailed = false;
          if (g_tickRateTouched) handle("timer 1");
          if (g_fakeLagHeld) handle("fakelag 0");
          if (g_tagsHidden) handle("nametag 1");
          handle("releasekeys");
        } catch (Throwable t) { log("restore: " + t); }
      });
    } catch (Throwable ignored) {}
  }

  // Called from the render thread only: never blocks, drops the oldest frame if full.
  private static void enqueue(byte[] body) {
    while (!g_sendQ.offer(body)) g_sendQ.poll();
  }

  private static void readCommands(Socket s) {
    try {
      BufferedReader in = new BufferedReader(new InputStreamReader(s.getInputStream(), "UTF-8"));
      String line;
      while ((line = in.readLine()) != null) {
        final String cmd = line.trim();
        if (cmd.isEmpty()) continue;
        if (cmd.equals("ping")) { // no game state needed
          enqueue(reply("pong"));
          continue;
        }
        mcExecute(() -> {
          try { handle(cmd); } catch (Throwable t) { log("cmd: " + t); }
        });
      }
    } catch (Throwable t) {
      log("reader: " + t);
    }
    g_sock = null; // unblocks the writer loop -> reconnect
  }

  private static byte[] reply(String text) {
    try {
      ByteArrayOutputStream b = new ByteArrayOutputStream(64);
      DataOutputStream o = new DataOutputStream(b);
      o.write((int) 'R');
      o.writeUTF(text);
      return b.toByteArray();
    } catch (Throwable t) {
      return new byte[] {'R'};
    }
  }

  // ================================================================ snapshot (render thread)
  // Snapshot layout version; bump with ExternalGame::kSnapshotProto on any change.
  // 2: per-entity age / UUID version / tab entry (anti-bot). 3: self server ping.
  // 4: explosion inputs (toughness, Resistance, blast EPF) per living + self, difficulty.
  // 5: self attack strength + fall distance, players main/off hand item names.
  // 6: no layout change -- the aimat / silent_* commands need this agent.
  // 9: no layout change -- the smooth aim needs this agent's frame hook and "L" frames.
  private static final int SNAPSHOT_PROTO = 0x47524E09;

  // render-thread cost, logged every 5 s (agent work runs on the game's render
  // thread: anything slow here is a stutter in Minecraft itself)
  private static long g_perfSnapNs, g_perfSnapMax, g_perfVolNs, g_perfVolMax, g_perfAt;
  private static int g_perfSnapN, g_perfVolN;
  private static void perfReport() {
    long now = System.nanoTime();
    if (g_perfAt == 0) { g_perfAt = now; return; }
    if (now - g_perfAt < 5_000_000_000L) return;
    g_perfAt = now;
    log(String.format("perf: snapshot avg %.2f ms max %.2f ms (%d) | volume avg %.1f ms max %.1f ms (%d) | hooked frames %d aim steps %d live %d",
        g_perfSnapN > 0 ? g_perfSnapNs / 1e6 / g_perfSnapN : 0.0, g_perfSnapMax / 1e6, g_perfSnapN,
        g_perfVolN > 0 ? g_perfVolNs / 1e6 / g_perfVolN : 0.0, g_perfVolMax / 1e6, g_perfVolN,
        g_perfFrames, g_perfAim, g_perfLive));
    g_perfSnapNs = g_perfSnapMax = g_perfVolNs = g_perfVolMax = 0; g_perfSnapN = g_perfVolN = 0;
    g_perfFrames = g_perfAim = g_perfLive = 0;
  }

  private static void runSnapshot() {
    long t0 = System.nanoTime();
    try { runSnapshot0(); } finally {
      long d = System.nanoTime() - t0;
      g_perfSnapNs += d; g_perfSnapN++; if (d > g_perfSnapMax) g_perfSnapMax = d;
      perfReport();
    }
  }

  private static void runSnapshot0() {
    try {
      Object m = mc();
      if (m == null) return;
      g_entById.clear();

      ByteArrayOutputStream buf = new ByteArrayOutputStream(128 * 1024);
      DataOutputStream out = new DataOutputStream(buf);
      out.write((int) 'S');
      out.writeInt(SNAPSHOT_PROTO); // engine drops frames from a mismatched build
      out.writeLong(System.currentTimeMillis());
      out.writeInt(callI(m, Names.Mc.m_getFps, Names.Mc.md_getFps));

      Object pl = player();
      Object lv = level();
      boolean inGame = pl != null && lv != null;
      Object scr = gf(m, Names.Mc.f_screen);
      out.writeBoolean(inGame);
      out.writeBoolean(scr != null);
      Object win = gf(m, Names.Mc.f_window);
      out.writeInt(win == null ? 0 : callI(win, Names.Win.m_getScreenWidth, Names.Win.md_getScreenWidth));
      out.writeInt(win == null ? 0 : callI(win, Names.Win.m_getScreenHeight, Names.Win.md_getScreenHeight));
      if (!inGame) {
        enqueue(buf.toByteArray());
        return;
      }

      // ---- camera + partial tick + fov
      Object dt = gf(m, Names.Mc.f_deltaTracker);
      float partial = dt != null
          ? callF(dt, Names.Dt.m_getGameTimeDeltaPartialTick, Names.Dt.md_getGameTimeDeltaPartialTick, Boolean.TRUE)
          : 0f;
      out.writeFloat(partial);
      Object gr = gf(m, Names.Mc.f_gameRenderer);
      Object cam = gf(gr, Names.Gr.f_mainCamera);
      Object camPos = gf(cam, Names.Cam.f_position);
      out.writeFloat((float) df(camPos, Names.V3.f_x));
      out.writeFloat((float) df(camPos, Names.V3.f_y));
      out.writeFloat((float) df(camPos, Names.V3.f_z));
      out.writeFloat(ff(cam, Names.Cam.f_yRot));
      out.writeFloat(ff(cam, Names.Cam.f_xRot));
      out.writeFloat(gr != null && cam != null
          ? callF(gr, Names.Gr.m_getFov, Names.Gr.md_getFov, cam, partial, Boolean.TRUE) : 0f);

      // ---- crosshair target + destroy progress
      Object cross = gf(m, Names.Mc.f_crosshairPickEntity);
      out.writeInt(cross != null && g_fcCam == null ? fi(cross, Names.Ent.f_id) : 0);
      out.writeFloat(ff(gameMode(), Names.Gm.f_destroyProgress));

      // ---- self
      Object pos = gf(pl, Names.Ent.f_position);
      float px = (float) df(pos, Names.V3.f_x), py = (float) df(pos, Names.V3.f_y), pz = (float) df(pos, Names.V3.f_z);
      out.writeFloat(px); out.writeFloat(py); out.writeFloat(pz);
      out.writeFloat((float) df(pl, Names.Ent.f_xo));
      out.writeFloat((float) df(pl, Names.Ent.f_yo));
      out.writeFloat((float) df(pl, Names.Ent.f_zo));
      Object eye = call(pl, Names.Ent.m_getEyePosition, Names.Ent.md_getEyePosition, Float.valueOf(1f));
      if (eye == null) {
        out.writeFloat(px); out.writeFloat(py + 1.62f); out.writeFloat(pz);
      } else {
        out.writeFloat((float) df(eye, Names.V3.f_x));
        out.writeFloat((float) df(eye, Names.V3.f_y));
        out.writeFloat((float) df(eye, Names.V3.f_z));
      }
      Object vel = gf(pl, Names.Ent.f_deltaMovement);
      out.writeFloat((float) df(vel, Names.V3.f_x));
      out.writeFloat((float) df(vel, Names.V3.f_y));
      out.writeFloat((float) df(vel, Names.V3.f_z));
      out.writeFloat(ff(pl, Names.Ent.f_yRot));
      out.writeFloat(ff(pl, Names.Ent.f_xRot));
      out.writeFloat(callF(pl, Names.Liv.m_getHealth, Names.Liv.md_getHealth));
      out.writeFloat(callF(pl, Names.Liv.m_getMaxHealth, Names.Liv.md_getMaxHealth));
      out.writeFloat(callF(pl, Names.Liv.m_getAbsorptionAmount, Names.Liv.md_getAbsorptionAmount)); // a Player's lives in entity data, not the field
      out.writeFloat((float) callI(pl, Names.Liv.m_getArmorValue, Names.Liv.md_getArmorValue));
      Object food = call(pl, Names.Pl.m_getFoodData, Names.Pl.md_getFoodData);
      out.writeInt(food != null ? callI(food, Names.Fd.m_getFoodLevel, Names.Fd.md_getFoodLevel) : 20);
      out.writeInt(fi(pl, Names.Liv.f_hurtTime));
      Object inv = call(pl, Names.Pl.m_getInventory, Names.Pl.md_getInventory);
      out.writeInt(inv != null ? callI(inv, Names.Inv.m_getSelectedSlot, Names.Inv.md_getSelectedSlot) : 0);
      int flags = 0;
      if (fb(pl, Names.Ent.f_onGround)) flags |= 1;
      if (callB(pl, Names.Ent.m_isSprinting, Names.Ent.md_isSprinting)) flags |= 2;
      if (callB(pl, Names.Ent.m_isShiftKeyDown, Names.Ent.md_isShiftKeyDown)) flags |= 4;
      if (callB(pl, Names.Liv.m_isUsingItem, Names.Liv.md_isUsingItem)) flags |= 8;
      if (TRACE) traceBlocking(0, "self", callB(pl, Names.Liv.m_isBlocking, Names.Liv.md_isBlocking));
      if (callB(pl, Names.Ent.m_isInWater, Names.Ent.md_isInWater)) flags |= 16;
      if (callB(pl, Names.Ent.m_isOnFire, Names.Ent.md_isOnFire)) flags |= 32;
      out.writeByte(flags);

      // ---- scoreboard: self team color + per-frame distinct team index
      IdentityHashMap<Object, Integer> teamIdx = new IdentityHashMap<>();
      Object scoreboard = call(lv, Names.Lvl.m_getScoreboard, Names.Lvl.md_getScoreboard);
      String selfName = profileName(pl);
      Object selfTeam = null;
      if (scoreboard != null && selfName != null)
        selfTeam = call(scoreboard, Names.Sb.m_getPlayersTeam, Names.Sb.md_getPlayersTeam, selfName);
      out.writeInt(teamColor(selfTeam));
      out.writeByte(teamIndex(teamIdx, selfTeam));
      { // our server ping: the latency on our own tab-list entry
        int ping = 0;
        Object conn = gf(pl, Names.Lp.f_connection), uuid = gf(pl, Names.Ent.f_uuid);
        Object info = conn != null && uuid != null
            ? call(conn, Names.Cpl.m_getPlayerInfo, Names.Cpl.md_getPlayerInfo, uuid) : null;
        if (info != null) ping = callI(info, Names.Pi.m_getLatency, Names.Pi.md_getLatency);
        out.writeInt(ping);
      }
      writeBlastInputs(out, pl);
      writeGear(out, pl);
      out.writeInt(fi(pl, Names.Ent.f_id));
      { // world difficulty (explosion damage scales with it)
        Object dif = call(lv, Names.Lac.m_getDifficulty, Names.Lac.md_getDifficulty);
        out.writeByte(dif != null ? callI(dif, Names.Dif.m_getId, Names.Dif.md_getId) : 2);
      }
      // attack cooldown (1 = charged) + fall distance: crit / cooldown gates
      out.writeFloat(callF(pl, Names.Pl.m_getAttackStrengthScale, Names.Pl.md_getAttackStrengthScale, Float.valueOf(0f)));
      out.writeFloat((float) df(pl, Names.Ent.f_fallDistance));

      // ---- inventory: 9 hotbar + 27 main + offhand
      List<?> items = inv != null
          ? (List<?>) call(inv, Names.Inv.m_getNonEquipmentItems, Names.Inv.md_getNonEquipmentItems)
          : null;
      if (items != null) {
        int n = Math.min(items.size(), 36);
        for (int i = 0; i < 9; i++) writeStack(out, i < n ? items.get(i) : null);
        for (int i = 9; i < 36; i++) writeStack(out, i < n ? items.get(i) : null);
      } else {
        for (int i = 0; i < 36; i++) writeStack(out, null);
      }
      writeStack(out, call(pl, Names.Liv.m_getOffhandItem, Names.Liv.md_getOffhandItem));

      // ---- entities
      List<Object> ents = new ArrayList<>();
      Object iterable = call(lv, Names.Cl.m_entitiesForRendering, Names.Cl.md_entitiesForRendering);
      if (iterable instanceof Iterable) {
        int guard = 0;
        for (Object ent : (Iterable<?>) iterable) {
          if (ent == null || ent == pl) continue;
          if (guard++ > 4096) break;
          ents.add(ent);
          if (ents.size() >= 1024) break;
        }
      }
      // Each entity is built into its own buffer and appended only if it fully
      // succeeds: a single bad/modded entity (null profile, missing field, ...)
      // is skipped instead of aborting the whole snapshot (which would leave the
      // engine stuck at inGame=false). The count matches what we actually wrote.
      ByteArrayOutputStream entBuf = new ByteArrayOutputStream(ents.size() * 64);
      Object tabConn = gf(pl, Names.Lp.f_connection); // tab-list lookups (ping / game mode)
      int entCount = 0;
      for (Object ent : ents) {
        try {
          ByteArrayOutputStream eb = new ByteArrayOutputStream(64);
          DataOutputStream eo = new DataOutputStream(eb);
          int id = fi(ent, Names.Ent.f_id);
          boolean isPlayer = isInst(ent, Names.Acp.kClass);
          boolean isItem = isInst(ent, Names.Ie.kClass);
          boolean isLiving = isInst(ent, Names.Liv.kClass);
          eo.writeInt(id);
          eo.writeByte(isPlayer ? 0 : isItem ? 1 : isLiving ? 2 : 3);
          Object epos = gf(ent, Names.Ent.f_position);
          eo.writeFloat((float) df(epos, Names.V3.f_x));
          eo.writeFloat((float) df(epos, Names.V3.f_y));
          eo.writeFloat((float) df(epos, Names.V3.f_z));
          eo.writeFloat((float) df(ent, Names.Ent.f_xo));
          eo.writeFloat((float) df(ent, Names.Ent.f_yo));
          eo.writeFloat((float) df(ent, Names.Ent.f_zo));
          eo.writeFloat(ff(ent, Names.Ent.f_yRot));
          eo.writeFloat(ff(ent, Names.Ent.f_xRot));
          // living vitals (0 when not living -- same slot layout for every entity)
          eo.writeFloat(isLiving ? callF(ent, Names.Liv.m_getHealth, Names.Liv.md_getHealth) : 0f);
          eo.writeFloat(isLiving ? callF(ent, Names.Liv.m_getMaxHealth, Names.Liv.md_getMaxHealth) : 0f);
          eo.writeFloat(isLiving ? (float) callI(ent, Names.Liv.m_getArmorValue, Names.Liv.md_getArmorValue) : 0f);
          eo.writeFloat(isLiving ? callF(ent, Names.Liv.m_getAbsorptionAmount, Names.Liv.md_getAbsorptionAmount) : 0f);
          eo.writeInt(isLiving ? fi(ent, Names.Liv.f_hurtTime) : 0);
          int stackCount = 0;
          String name = null;
          if (isItem) {
            Object st = call(ent, Names.Ie.m_getItem, Names.Ie.md_getItem);
            if (st != null) {
              stackCount = callI(st, Names.Is.m_getCount, Names.Is.md_getCount);
              Object hover = call(st, Names.Is.m_getHoverName, Names.Is.md_getHoverName);
              String dn = str(call(hover, Names.Cmp.m_getString, Names.Cmp.md_getString, Integer.valueOf(256)));
              String in = itemStackName(st);
              name = dn != null && !dn.isEmpty() ? dn : (in != null ? in : "");
            }
          }
          eo.writeInt(stackCount);
          int eflags = 0;
          if (callB(ent, Names.Ent.m_isInvisible, Names.Ent.md_isInvisible)) eflags |= 1;
          if (callB(ent, Names.Ent.m_isSprinting, Names.Ent.md_isSprinting)) eflags |= 2;
          if (fb(ent, Names.Ent.f_onGround)) eflags |= 4;
          if (!callB(ent, Names.Ent.m_isAlive, Names.Ent.md_isAlive)) eflags |= 8;
          if (callB(ent, Names.Ent.m_isShiftKeyDown, Names.Ent.md_isShiftKeyDown)) eflags |= 16;
          if (isLiving && callB(ent, Names.Liv.m_isUsingItem, Names.Liv.md_isUsingItem)) eflags |= 32;
          if (isLiving && callB(ent, Names.Liv.m_isBlocking, Names.Liv.md_isBlocking)) eflags |= 64;
          eo.writeByte(eflags);
          if (TRACE && isPlayer) traceBlocking(1, "target", (eflags & 64) != 0);
          Object bb = call(ent, Names.Ent.m_makeBoundingBox, Names.Ent.md_makeBoundingBox, epos);
          float bw = 0.6f, bh = 1.8f;
          if (bb != null) {
            bw = Math.max(0.05f, (float) (df(bb, Names.Ab.f_maxX) - df(bb, Names.Ab.f_minX)));
            bh = Math.max(0.05f, (float) (df(bb, Names.Ab.f_maxY) - df(bb, Names.Ab.f_minY)));
          }
          eo.writeFloat(bw);
          eo.writeFloat(bh);
          if (name == null) {
            if (isPlayer) name = profileName(ent);
            else {
              String tn = entityTypeName(ent);
              int c = tn == null ? -1 : tn.indexOf(':');
              name = tn == null ? "" : tn.substring(c < 0 ? 0 : c + 1);
            }
          }
          if (name == null) name = ""; // fake player bots can have no readable profile name
          eo.writeUTF(name);
          eo.writeUTF(orEmpty(entityTypeName(ent)));
          Object team = null;
          if (isPlayer && scoreboard != null && !name.isEmpty())
            team = call(scoreboard, Names.Sb.m_getPlayersTeam, Names.Sb.md_getPlayersTeam, name);
          eo.writeInt(teamColor(team));
          eo.writeByte(teamIndex(teamIdx, team));
          // anti-bot inputs (same order as ExternalGame::decodeSnapshot):
          // age ticks, UUID version, tab entry present, its ping, its game mode
          eo.writeInt(fi(ent, Names.Ent.f_tickCount));
          int uv = -1, lat = -1, gmode = -1;
          boolean inTab = false;
          if (isPlayer) {
            Object uuid = gf(ent, Names.Ent.f_uuid);
            if (uuid instanceof java.util.UUID) {
              uv = ((java.util.UUID) uuid).version();
              Object info = tabConn != null
                  ? call(tabConn, Names.Cpl.m_getPlayerInfo, Names.Cpl.md_getPlayerInfo, uuid) : null;
              if (info != null) {
                inTab = true;
                lat = callI(info, Names.Pi.m_getLatency, Names.Pi.md_getLatency);
                Object g = call(info, Names.Pi.m_getGameMode, Names.Pi.md_getGameMode);
                gmode = g != null ? callI(g, Names.Gt.m_getId, Names.Gt.md_getId) : -1;
              }
            }
          }
          eo.writeByte(uv);
          eo.writeBoolean(inTab);
          eo.writeInt(lat);
          eo.writeByte(gmode);
          writeBlastInputs(eo, isLiving ? ent : null);
          // held items (players): shield checks, nametags
          eo.writeUTF(isPlayer ? orEmpty(itemStackName(call(ent, Names.Liv.m_getMainHandItem, Names.Liv.md_getMainHandItem))) : "");
          eo.writeUTF(isPlayer ? orEmpty(itemStackName(call(ent, Names.Liv.m_getOffhandItem, Names.Liv.md_getOffhandItem))) : "");
          writeGear(eo, isPlayer ? ent : null);
          writeDamageEvent(eo, isPlayer ? ent : null);
          // fully built -- commit it
          g_entById.put(id, ent);
          entBuf.write(eb.toByteArray());
          if (++entCount >= 1024) break;
        } catch (Throwable t) { /* skip this entity, keep the snapshot */ }
      }
      out.writeShort(entCount);
      out.write(entBuf.toByteArray());

      // ---- level player names (anti-bot)
      List<?> players = (List<?>) gf(lv, Names.Cl.f_players);
      int pn = players == null ? 0 : Math.min(players.size(), 64);
      out.writeShort(pn);
      if (players != null) for (int i = 0; i < pn; i++) out.writeUTF(orEmpty(profileName(players.get(i))));

      // ---- chat (last 64)
      Object gui = gf(m, Names.Mc.f_gui);
      Object chat = gui != null ? call(gui, Names.Gui.m_getChat, Names.Gui.md_getChat) : null;
      List<?> all = chat != null ? (List<?>) gf(chat, Names.Cc.f_allMessages) : null;
      int cn = all == null ? 0 : all.size();
      int cstart = Math.max(0, cn - 64);
      out.writeShort(cn - cstart);
      if (all != null) for (int i = cstart; i < cn; i++) {
        Object gm2 = all.get(i);
        out.writeLong(((long) fi(gm2, Names.Gm2.f_addedTime)) & 0xFFFFFFFFL);
        Object content = gf(gm2, Names.Gm2.f_content);
        out.writeUTF(orEmpty(str(call(content, Names.Cmp.m_getString, Names.Cmp.md_getString, Integer.valueOf(256)))));
      }

      // ---- open container
      if (scr != null && isInst(scr, Names.Acs.kClass)) {
        Object menu = gf(scr, Names.Acs.f_menu);
        List<?> slots = menu != null ? (List<?>) gf(menu, Names.Acm.f_slots) : null;
        out.writeInt(menu != null ? fi(menu, Names.Acm.f_containerId) : 0);
        out.writeInt(slots == null ? 0 : slots.size());
        int sn = slots == null ? 0 : Math.min(slots.size(), 128);
        out.writeShort(sn);
        if (slots != null) for (int i = 0; i < sn; i++) {
          Object slot = slots.get(i);
          Object st = slot != null && callB(slot, Names.Slot.m_hasItem, Names.Slot.md_hasItem)
              ? call(slot, Names.Slot.m_getItem, Names.Slot.md_getItem) : null;
          writeStack(out, st);
        }
      } else {
        out.writeInt(0);
        out.writeInt(0);
        out.writeShort(0);
      }

      enqueue(buf.toByteArray());

      // ---- block volume on chunk-cross or every 5 s
      int pcx = (int) Math.floor(px / 16.0), pcz = (int) Math.floor(pz / 16.0);
      long now = System.currentTimeMillis();
      if (pcx != g_lastVolChunkX || pcz != g_lastVolChunkZ || now - g_lastVolMs > 5000) {
        g_lastVolChunkX = pcx;
        g_lastVolChunkZ = pcz;
        g_lastVolMs = now;
        long v0 = System.nanoTime();
        sendBlockVolume(lv, pcx, pcz, py);
        long vd = System.nanoTime() - v0;
        g_perfVolNs += vd; g_perfVolN++; if (vd > g_perfVolMax) g_perfVolMax = vd;
        g_perfSnapNs -= vd; // reported separately
      }
    } catch (Throwable t) {
      StackTraceElement[] st = t.getStackTrace();
      StringBuilder sb = new StringBuilder("snapshot: " + t);
      for (int i = 0; i < Math.min(4, st.length); i++) sb.append("\n    at ").append(st[i]);
      log(sb.toString());
    }
  }

  private static boolean isInst(Object o, String cls) {
    Class<?> c = C(cls);
    return c != null && c.isInstance(o);
  }

  private static String str(Object javaString) {
    return javaString instanceof String ? (String) javaString : null;
  }
  private static String orEmpty(String s) { return s == null ? "" : s; }

  private static String profileName(Object playerEntity) {
    Object prof = call(playerEntity, Names.Pl.m_getGameProfile, Names.Pl.md_getGameProfile);
    if (prof == null) return null;
    try { // authlib is not remapped
      Method m = M(prof.getClass(), "getName", "()Ljava/lang/String;");
      Object r = m != null ? m.invoke(prof) : null;
      return r instanceof String ? (String) r : null;
    } catch (Throwable t) {
      return null;
    }
  }

  private static String itemStackName(Object stack) {
    if (stack == null) return null;
    Object item = call(stack, Names.Is.m_getItem, Names.Is.md_getItem);
    Object reg = sv(Names.Reg.kClass, Names.Reg.sf_ITEM);
    Object id = item != null && reg != null ? call(reg, Names.Rgy.m_getKey, Names.Rgy.md_getKey, item) : null;
    return str(call(id, Names.Rl.m_toShortString, Names.Rl.md_toShortString));
  }

  private static String entityTypeName(Object entity) {
    if (entity == null) return null;
    Object type = gf(entity, Names.Ent.f_type);
    Object reg = sv(Names.Reg.kClass, Names.Reg.sf_ENTITY_TYPE);
    Object id = type != null && reg != null ? call(reg, Names.Rgy.m_getKey, Names.Rgy.md_getKey, type) : null;
    return str(call(id, Names.Rl.m_toShortString, Names.Rl.md_toShortString));
  }

  private static int teamColor(Object team) {
    if (team == null) return -1; // 0xFFFFFFFF
    Object chatFmt = call(team, Names.Tm.m_getColor, Names.Tm.md_getColor);
    if (chatFmt == null) return -1;
    Object boxed = call(chatFmt, Names.Cf.m_getColor, Names.Cf.md_getColor);
    if (!(boxed instanceof Integer)) return -1;
    int rgb = (Integer) boxed;
    return 0xFF000000 | (rgb == 0xFFFFFF ? 0xFEFEFE : rgb); // pure white is the "no team" value
  }

  private static int teamIndex(IdentityHashMap<Object, Integer> map, Object team) {
    if (team == null) return 0;
    Integer idx = map.get(team);
    if (idx == null) {
      if (map.size() >= 250) return 0;
      idx = map.size() + 1;
      map.put(team, idx);
    }
    return idx;
  }

  private static void writeStack(DataOutputStream out, Object stack) throws Exception {
    if (stack == null || callB(stack, Names.Is.m_isEmpty, Names.Is.md_isEmpty)) {
      out.writeByte(1);
      return;
    }
    out.writeByte(0);
    out.writeUTF(orEmpty(itemStackName(stack)));
    Object hover = call(stack, Names.Is.m_getHoverName, Names.Is.md_getHoverName);
    out.writeUTF(orEmpty(str(call(hover, Names.Cmp.m_getString, Names.Cmp.md_getString, Integer.valueOf(256)))));
    out.writeInt(callI(stack, Names.Is.m_getCount, Names.Is.md_getCount));
    out.writeFloat((float) callI(stack, Names.Is.m_getDamageValue, Names.Is.md_getDamageValue));
    out.writeBoolean(callB(stack, Names.Is.m_isEnchanted, Names.Is.md_isEnchanted));
  }

  // ================================================================ block volume (render thread)
  private static final int VOL_SX = 48, VOL_SY = 64, VOL_SZ = 48;

  private static void sendBlockVolume(Object lv, int pcx, int pcz, float py) {
    try {
      final int originX = (pcx - 1) * 16;
      final int originZ = (pcz - 1) * 16;
      final int originY = (int) Math.floor(py) - VOL_SY / 2;
      int minY = callI(lv, Names.Lha.m_getMinY, Names.Lha.md_getMinY);

      // 3x3 chunk grid around the player, fetched once per volume
      Object[][] chunks = new Object[3][3];
      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          chunks[i][j] = call(lv, Names.Lvl.m_getChunk, Names.Lvl.md_getChunk, pcx - 1 + i, pcz - 1 + j);
      Class<?> sbsClass = C(Names.Sbs.kClass);

      Map<String, Integer> palette = new HashMap<>();
      List<String> paletteNames = new ArrayList<>();
      palette.put("", 0);
      paletteNames.add("");
      byte[] cells = new byte[VOL_SX * VOL_SY * VOL_SZ];

      // decode each 16^3 chunk section ONCE (reflection per section, not per block:
      // the per-block path froze the render thread ~55 ms every 5 s -- a stutter)
      int siLo = (originY - minY) >> 4, siHi = (originY + VOL_SY - 1 - minY) >> 4;
      String[][][][] secs = new String[3][3][siHi - siLo + 1][];
      boolean[][][] done = new boolean[3][3][siHi - siLo + 1];
      for (int y = 0; y < VOL_SY; y++) {
        int wy = originY + y;
        int si = (wy - minY) >> 4;
        for (int z = 0; z < VOL_SZ; z++) {
          int wz = originZ + z;
          int cz = (wz >> 4) - (pcz - 1);
          for (int x = 0; x < VOL_SX; x++) {
            int wx = originX + x;
            int cx = (wx >> 4) - (pcx - 1);
            String name = null;
            if (si >= siLo && si <= siHi && cx >= 0 && cx < 3 && cz >= 0 && cz < 3) {
              int k = si - siLo;
              if (!done[cx][cz][k]) { done[cx][cz][k] = true; secs[cx][cz][k] = decodeSection(chunks[cx][cz], si, sbsClass); }
              String[] sec = secs[cx][cz][k];
              if (sec != null) name = sec[((wy & 15) * 16 + (wz & 15)) * 16 + (wx & 15)];
            }
            if (name == null) name = "";
            Integer p = palette.get(name);
            if (p == null) {
              if (paletteNames.size() < 255) {
                p = paletteNames.size();
                palette.put(name, p);
                paletteNames.add(name);
              } else {
                p = 255;
              }
            }
            cells[(y * VOL_SZ + z) * VOL_SX + x] = p.byteValue();
          }
        }
      }

      ByteArrayOutputStream buf = new ByteArrayOutputStream(VOL_SX * VOL_SY * VOL_SZ + 4096);
      DataOutputStream out = new DataOutputStream(buf);
      out.write((int) 'B');
      out.writeInt(originX);
      out.writeInt(originY);
      out.writeInt(originZ);
      out.writeInt(VOL_SX);
      out.writeInt(VOL_SY);
      out.writeInt(VOL_SZ);
      out.writeShort(paletteNames.size());
      for (String s : paletteNames) out.writeUTF(s);
      out.write(cells);
      enqueue(buf.toByteArray());
    } catch (Throwable t) {
      log("volume: " + t);
    }
  }

  // One cell: locate the section, decode the palette value, resolve its registry name.
  private static String volumeCell(Object[][] chunks, int pcx, int pcz, int minY,
                                   int wy, int wx, int wz, Class<?> sbsClass) {
    int cx = (wx >> 4) - (pcx - 1);
    int cz = (wz >> 4) - (pcz - 1);
    if (cx < 0 || cx > 2 || cz < 0 || cz > 2) return null;
    Object chunk = chunks[cx][cz];
    if (chunk == null) return null;
    int si = (wy - minY) >> 4;
    if (si < 0) return null;
    Object sections = gf(chunk, Names.Cka.f_sections);
    if (!(sections instanceof Object[])) return null;
    if (si >= ((Object[]) sections).length) return null;
    Object sec = ((Object[]) sections)[si];
    if (sec == null) return null;
    Object nb = gf(sec, Names.Lcs.f_nonEmptyBlockCount);
    if (!(nb instanceof Number) || ((Number) nb).shortValue() == 0) return null;
    Object states = gf(sec, Names.Lcs.f_states);
    Object data = states != null ? gf(states, Names.Pc.f_data) : null;
    if (data == null) return null;
    Object storage = gf(data, Names.Pcd.f_storage);
    Object palette = gf(data, Names.Pcd.f_palette);
    if (storage == null || palette == null) return null;

    int linear = ((wy & 15) * 16 + (wz & 15)) * 16 + (wx & 15);
    int val = 0;
    if (sbsClass != null && sbsClass.isInstance(storage)) {
      Object dataArr = gf(storage, Names.Sbs.f_data);
      int bits = fi(storage, Names.Sbs.f_bits);
      long mask = (long) df(storage, Names.Sbs.f_mask);
      int vpl = fi(storage, Names.Sbs.f_valuesPerLong);
      if (dataArr instanceof long[] && bits > 0 && vpl > 0) {
        long[] longs = (long[]) dataArr;
        int li = linear / vpl;
        int off = (linear % vpl) * bits;
        if (li < longs.length) val = (int) ((longs[li] >>> off) & mask);
      }
    }
    Object state = call(palette, Names.Pal.m_valueFor, Names.Pal.md_valueFor, Integer.valueOf(val));
    return state != null ? stateName(state) : null;
  }

  // All 4096 block names of one chunk section (index (y*16+z)*16+x), or null when the
  // section is missing / empty. One palette lookup per distinct palette id.
  private static String[] decodeSection(Object chunk, int si, Class<?> sbsClass) {
    if (chunk == null || si < 0) return null;
    Object sections = gf(chunk, Names.Cka.f_sections);
    if (!(sections instanceof Object[]) || si >= ((Object[]) sections).length) return null;
    Object sec = ((Object[]) sections)[si];
    if (sec == null) return null;
    Object nb = gf(sec, Names.Lcs.f_nonEmptyBlockCount);
    if (!(nb instanceof Number) || ((Number) nb).shortValue() == 0) return null;
    Object states = gf(sec, Names.Lcs.f_states);
    Object data = states != null ? gf(states, Names.Pc.f_data) : null;
    if (data == null) return null;
    Object storage = gf(data, Names.Pcd.f_storage);
    Object palette = gf(data, Names.Pcd.f_palette);
    if (storage == null || palette == null) return null;
    long[] longs = null;
    int bits = 0, vpl = 0;
    long mask = 0;
    if (sbsClass != null && sbsClass.isInstance(storage)) {
      Object arr = gf(storage, Names.Sbs.f_data);
      bits = fi(storage, Names.Sbs.f_bits);
      mask = (long) df(storage, Names.Sbs.f_mask);
      vpl = fi(storage, Names.Sbs.f_valuesPerLong);
      if (arr instanceof long[] && bits > 0 && vpl > 0) longs = (long[]) arr;
    }
    String[] out = new String[4096];
    Map<Integer, String> names = new HashMap<>();
    for (int i = 0; i < 4096; i++) {
      int val = 0; // ZeroBitStorage / single-value palette: everything is id 0
      if (longs != null) {
        int li = i / vpl;
        if (li < longs.length) val = (int) ((longs[li] >>> ((i % vpl) * bits)) & mask);
      }
      String n = names.get(val);
      if (n == null) {
        Object st = call(palette, Names.Pal.m_valueFor, Names.Pal.md_valueFor, Integer.valueOf(val));
        n = st != null ? stateName(st) : "";
        names.put(val, n);
      }
      out[i] = n;
    }
    return out;
  }

  private static String stateName(Object state) {
    String n = g_stateNames.get(state);
    if (n != null) return n;
    Object block = call(state, Names.Bsb.m_getBlock, Names.Bsb.md_getBlock);
    Object reg = sv(Names.Reg.kClass, Names.Reg.sf_BLOCK);
    Object id = block != null && reg != null ? call(reg, Names.Rgy.m_getKey, Names.Rgy.md_getKey, block) : null;
    n = str(call(id, Names.Rl.m_toShortString, Names.Rl.md_toShortString));
    if (n == null) n = "";
    g_stateNames.put(state, n);
    return n;
  }

  // ================================================================ commands (render thread)
  private static void handle(String cmd) {
    String[] t = cmd.split(" ", 2);
    String op = t[0];
    String rest = t.length > 1 ? t[1] : "";
    Object pl = player();
    Object m = mc();

    switch (op) {
      case "swapatk": { // attribute swap: one task, so slot + attack (+ slot back) leave together
        String[] a = rest.split(" ");
        Object ent = g_entById.get(parseInt(a[0]));
        Object gm = gameMode();
        String et = ent != null ? orEmpty(entityTypeName(ent)) : "";
        boolean bad = ent == null || ent == pl || isInst(ent, Names.Ie.kClass)
            || et.contains("experience_orb") || et.contains("arrow") || et.contains("trident");
        if (bad || gm == null || !canClick(m, pl)) break;
        Object inv = call(pl, Names.Pl.m_getInventory, Names.Pl.md_getInventory);
        if (inv == null) break;
        Object prev = call(inv, Names.Inv.m_getSelectedSlot, Names.Inv.md_getSelectedSlot);
        call(inv, Names.Inv.m_setSelectedSlot, Names.Inv.md_setSelectedSlot, Integer.valueOf(parseInt(a[1])));
        clickEntity(m, pl, ent); // syncs the slot, then sends the attack
        if (a[2].equals("1")) {
          call(inv, Names.Inv.m_setSelectedSlot, Names.Inv.md_setSelectedSlot, prev);
          call(gm, Names.Gm.m_ensureHasSentCarriedItem, Names.Gm.md_ensureHasSentCarriedItem);
        }
        if (TRACE) log("trace: " + System.currentTimeMillis() + " swapatk " + et + " slot " + prev + " -> " + a[1] + (a[2].equals("1") ? " -> " + prev : " (hold)"));
        break;
      }
      case "attack": {
        String[] a = rest.split(" ");
        Object ent = g_entById.get(parseInt(a[0]));
        // the server kicks a client that attacks an item, XP orb, arrow or itself
        String et = ent != null ? orEmpty(entityTypeName(ent)) : "";
        boolean bad = ent == null || ent == pl || isInst(ent, Names.Ie.kClass)
            || et.contains("experience_orb") || et.contains("arrow") || et.contains("trident");
        if (!bad) clickEntity(m, pl, ent);
        if (TRACE) log("trace: " + System.currentTimeMillis() + " attack " + et);
        break;
      }
      case "stab": { // spear jab: a left click with a PiercingWeapon in hand
        Object st = pl != null ? call(pl, Names.Liv.m_getMainHandItem, Names.Liv.md_getMainHandItem) : null;
        Object comp = st != null ? call(st, Names.Dcg.m_get, Names.Dcg.md_get, sv(Names.Dcs.kClass, Names.Dcs.sf_PIERCING_WEAPON)) : null;
        if (comp != null) gameClick(m, pl, true, null);
        break;
      }
      case "leftclick": { // only "attack" hits an entity: who gets hit is for the modules to decide
        if (TRACE) log("trace: " + System.currentTimeMillis() + " leftclick");
        if (m == null || g_fcCam != null) break;
        Object hr = gf(m, Names.Mc.f_hitResult);
        if (hr == null || !isInst(hr, Names.Ehr.kClass)) gameClick(m, pl, true, null);
        else if (missHit() != null) gameClick(m, pl, true, missHit());
        break;
      }
      case "use":
        if (TRACE) log("trace: " + System.currentTimeMillis() + " use");
        gameClick(m, pl, false, null);
        break;
      case "useon": {
        String[] a = rest.split(" ");
        if (a.length < 7 || pl == null) break;
        String[] dirFields = {Names.Dir.sf_DOWN, Names.Dir.sf_UP, Names.Dir.sf_NORTH,
                             Names.Dir.sf_SOUTH, Names.Dir.sf_WEST, Names.Dir.sf_EAST};
        int di = parseInt(a[6]);
        if (di < 0 || di > 5) break;
        Object vec = newInst(Names.V3C.kClass, Names.V3C.cd_ctor,
            Double.valueOf(a[0]), Double.valueOf(a[1]), Double.valueOf(a[2]));
        Object bp = newInst(Names.BpC.kClass, Names.BpC.cd_ctor,
            Integer.valueOf(a[3]), Integer.valueOf(a[4]), Integer.valueOf(a[5]));
        Object direction = sv(Names.Dir.kClass, dirFields[di]);
        if (vec == null || bp == null || direction == null) break;
        if (TRACE) { // test harness only (GRINCH_DEBUG): what was clicked, holding what
          Object lv0 = level();
          Object st0 = lv0 != null ? call(lv0, Names.Bg.m_getBlockState, Names.Bg.md_getBlockState, bp) : null;
          String bn = st0 != null ? orEmpty(stateName(st0)) : "?";
          String ch = "";
          if (bn.contains("respawn_anchor")) {
            Object v = call(st0, Names.Bsb.m_getProp, Names.Bsb.md_getProp, sv(Names.Props.kClass, Names.Props.sf_CHARGES));
            if (v instanceof Number) ch = " charges=" + ((Number) v).intValue();
          }
          log("trace: " + System.currentTimeMillis() + " useon " + a[3] + " " + a[4] + " " + a[5] + " on " + bn + ch + " holding "
              + orEmpty(itemStackName(call(pl, Names.Liv.m_getMainHandItem, Names.Liv.md_getMainHandItem))));
        }
        Object bhr = newInst(Names.BhrC.kClass, Names.BhrC.cd_ctor, vec, direction, bp, Boolean.FALSE);
        if (bhr != null) gameClick(m, pl, false, bhr);
        break;
      }
      case "rot": {
        if (pl == null) break;
        String[] a = rest.split(" ");
        float yaw = Float.parseFloat(a[0]), pitch = Float.parseFloat(a[1]);
        sf(pl, Names.Ent.f_yRot, yaw);
        sf(pl, Names.Ent.f_xRot, pitch);
        if (a.length > 2 && a[2].equals("1")) {
          sf(pl, Names.Ent.f_yRotO, yaw);
          sf(pl, Names.Ent.f_xRotO, pitch);
        }
        break;
      }
      case "silent_begin": { // save the LIVE rotation once, then aim the action
        if (pl == null) break;
        String[] a = rest.split(" ");
        if (a.length < 2) break;
        if (!g_silentSaved) {
          g_sYaw = ff(pl, Names.Ent.f_yRot);
          g_sPitch = ff(pl, Names.Ent.f_xRot);
          g_sYawO = ff(pl, Names.Ent.f_yRotO);
          g_sPitchO = ff(pl, Names.Ent.f_xRotO);
          g_silentSaved = true;
        }
        float yaw = Float.parseFloat(a[0]), pitch = Float.parseFloat(a[1]);
        sf(pl, Names.Ent.f_yRot, yaw);
        sf(pl, Names.Ent.f_xRot, pitch);
        sf(pl, Names.Ent.f_yRotO, yaw);
        sf(pl, Names.Ent.f_xRotO, pitch);
        break;
      }
      case "silent_end": { // put the saved live rotation back
        if (!g_silentSaved) break;
        g_silentSaved = false;
        if (pl == null) break;
        sf(pl, Names.Ent.f_yRot, g_sYaw);
        sf(pl, Names.Ent.f_xRot, g_sPitch);
        sf(pl, Names.Ent.f_yRotO, g_sYawO);
        sf(pl, Names.Ent.f_xRotO, g_sPitchO);
        break;
      }
      case "silent_hold": { // yaw pitch packets: the server sees this rotation (tick hook)
        String[] a = rest.split(" ");
        if (a.length < 3) break;
        g_holdYaw = Float.parseFloat(a[0]);
        g_holdPitch = Float.parseFloat(a[1]);
        g_holdPackets = parseInt(a[2]);
        break;
      }
      case "silent_commit": // the aim was an intended camera move: keep it
        g_silentSaved = false;
        break;
      case "aimat": { // entityId ox oy oz yawJitter rateYaw ratePitch: aim from LIVE positions
        String[] a = rest.split(" ");
        if (a.length < 7) break;
        g_aimEnt = parseInt(a[0]);
        g_aimOx = Float.parseFloat(a[1]); g_aimOy = Float.parseFloat(a[2]); g_aimOz = Float.parseFloat(a[3]);
        g_aimJitter = Float.parseFloat(a[4]);
        g_aimRateY = Float.parseFloat(a[5]);
        g_aimRateP = Float.parseFloat(a[6]);
        g_aimUntilNs = System.nanoTime() + AIM_HOLD_NS;
        break;
      }
      case "aimto": { // yaw pitch rateYaw ratePitch (ratePitch < 0 = leave pitch alone)
        g_aimEnt = -1;
        String[] a = rest.split(" ");
        if (a.length < 4) break;
        g_aimYaw = Float.parseFloat(a[0]);
        g_aimPitch = Float.parseFloat(a[1]);
        g_aimRateY = Float.parseFloat(a[2]);
        g_aimRateP = Float.parseFloat(a[3]);
        g_aimUntilNs = System.nanoTime() + AIM_HOLD_NS;
        break;
      }
      case "key": {
        String[] a = rest.split(" ");
        setKeybindDown(parseInt(a[0]), a.length > 1 && a[1].equals("1"));
        break;
      }
      case "jump":
        setKeybindDown(32, true);
        break;
      case "sprint":
        if (pl != null)
          call(pl, Names.Ent.m_setSprinting, Names.Ent.md_setSprinting,
               rest.equals("1") ? Boolean.TRUE : Boolean.FALSE);
        break;
      case "drop": {
        if (pl == null) break;
        Object inv = call(pl, Names.Pl.m_getInventory, Names.Pl.md_getInventory);
        Object held = inv != null ? call(inv, Names.Inv.m_getSelectedItem, Names.Inv.md_getSelectedItem) : null;
        if (held != null)
          call(pl, Names.Pl.m_drop, Names.Pl.md_drop, held, rest.equals("1") ? Boolean.TRUE : Boolean.FALSE);
        break;
      }
      case "slot": {
        if (pl == null) break;
        Object inv = call(pl, Names.Pl.m_getInventory, Names.Pl.md_getInventory);
        if (inv != null)
          call(inv, Names.Inv.m_setSelectedSlot, Names.Inv.md_setSelectedSlot, Integer.valueOf(parseInt(rest)));
        if (TRACE) log("trace: " + System.currentTimeMillis() + " slot " + rest);
        break;
      }
      case "click": {
        String[] a = rest.split(" ");
        if (a.length < 3 || pl == null || m == null) break;
        Object gm = gameMode();
        if (gm == null) break;
        Object menu = null;
        int containerId = 0;
        Object scr = gf(m, Names.Mc.f_screen);
        if (scr != null && isInst(scr, Names.Acs.kClass)) {
          menu = gf(scr, Names.Acs.f_menu);
          if (menu != null) containerId = fi(menu, Names.Acm.f_containerId);
        } else {
          menu = gf(pl, Names.Pl.f_inventoryMenu);
        }
        if (menu == null) break;
        Object type;
        switch (a[2]) {
          case "QUICK_MOVE": type = sv(Names.Ck.kClass, Names.Ck.sf_QUICK_MOVE); break;
          case "SWAP":       type = sv(Names.Ck.kClass, Names.Ck.sf_SWAP); break;
          case "THROW":      type = sv(Names.Ck.kClass, Names.Ck.sf_THROW); break;
          default:           type = sv(Names.Ck.kClass, Names.Ck.sf_PICKUP); break;
        }
        if (type == null) break;
        call(gm, Names.Gm.m_handleInventoryMouseClick, Names.Gm.md_handleInventoryMouseClick,
            Integer.valueOf(containerId), Integer.valueOf(parseInt(a[0])),
            Integer.valueOf(parseInt(a[1])), type, pl);
        break;
      }
      case "close":
        if (m != null) call(m, Names.Mc.m_setScreen, Names.Mc.md_setScreen, (Object) null);
        break;
      case "timer": {
        Object srv = server();
        Object trm = srv != null ? gf(srv, Names.Ms.f_tickRateManager) : null;
        // rest is a multiplier (1.0 = normal); setTickRate wants ticks/second (20 = normal)
        float rate = Float.parseFloat(rest);
        if (trm != null) {
          call(trm, Names.Trm.m_setTickRate, Names.Trm.md_setTickRate, Float.valueOf(rate * 20f));
          g_tickRateTouched = rate != 1f;
        }
        break;
      }
      case "chat": {
        if (pl == null || rest.isEmpty()) break;
        Object conn = gf(pl, Names.Lp.f_connection);
        // a leading / is a command (what the chat screen does): sendChat would
        // just say "/kit 1" in chat instead of running it
        if (conn != null && rest.startsWith("/"))
          call(conn, Names.Cpl.m_sendCommand, Names.Cpl.md_sendCommand, rest.substring(1));
        else if (conn != null) call(conn, Names.Cpl.m_sendChat, Names.Cpl.md_sendChat, rest);
        break;
      }
      case "fakelag": {
        Object srv = server();
        Object scl = srv != null ? gf(srv, Names.Ms.f_connection) : null;
        Object conns = scl != null ? call(scl, Names.Scl.m_getConnections, Names.Scl.md_getConnections) : null;
        if (conns instanceof List && !((List<?>) conns).isEmpty()) {
          Object conn = ((List<?>) conns).get(0);
          Object channel = conn != null ? gf(conn, Names.Conn.f_channel) : null;
          if (channel != null) {
            try { // netty is not remapped
              Method sa = M(channel.getClass(), "setAutoRead", "(Z)Lio/netty/channel/Channel;");
              if (sa != null) {
                sa.invoke(channel, rest.equals("1") ? Boolean.FALSE : Boolean.TRUE);
                g_fakeLagHeld = rest.equals("1");
              }
            } catch (Throwable ignored) {}
          }
        }
        break;
      }
      case "freecam": { // 0|1 horizontal/vertical speeds in tens of blocks per second
        String[] a = rest.split(" ");
        if (a.length > 2) {
          g_fcSpeed = Float.parseFloat(a[1]);
          g_fcVertical = Float.parseFloat(a[2]);
        } else if (a.length > 1) {
          // Older overlays send one speed in blocks per tick.
          g_fcSpeed = g_fcVertical = 2f * Float.parseFloat(a[1]);
        }
        g_fcWant = a[0].equals("1");
        if (!g_fcWant) g_fcFailed = false;
        break;
      }
      case "velocity": {
        if (pl == null) break;
        String[] a = rest.split(" ");
        if (a.length < 3) break;
        Object v = gf(pl, Names.Ent.f_deltaMovement);
        call(pl, Names.Ent.m_setDeltaMovement, Names.Ent.md_setDeltaMovement,
            Double.valueOf(df(v, Names.V3.f_x) * Float.parseFloat(a[0])),
            Double.valueOf(df(v, Names.V3.f_y) * Float.parseFloat(a[1])),
            Double.valueOf(df(v, Names.V3.f_z) * Float.parseFloat(a[2])));
        break;
      }
      case "reach": {
        if (pl == null) break;
        double blocks = Double.parseDouble(rest);
        Object range = sv(Names.Atr.kClass, Names.Atr.sf_ENTITY_INTERACTION_RANGE);
        applyAttribute(pl, range, blocks);
        Object srv = server();
        Object plist = srv != null ? call(srv, Names.Ms.m_getPlayerList, Names.Ms.md_getPlayerList) : null;
        if (plist != null) {
          Object uuid = gf(pl, Names.Ent.f_uuid);
          Object sp = uuid != null ? call(plist, Names.Plst.m_getPlayer, Names.Plst.md_getPlayer, uuid) : null;
          applyAttribute(sp, range, blocks); // server player too: it validates reach
        }
        break;
      }
      case "atkspeed": {
        if (pl == null) break;
        applyAttribute(pl, sv(Names.Atr.kClass, Names.Atr.sf_ATTACK_SPEED), Double.parseDouble(rest));
        break;
      }
      case "nametag":
        setNametagsHidden(!rest.equals("1"));
        break;
      case "chatvis": {
        Object opt = options();
        Object oi = opt != null ? gf(opt, Names.Opt.f_chatVisibility) : null;
        if (oi != null)
          call(oi, Names.Oi.m_set, Names.Oi.md_set,
               rest.equals("1") ? sv(Names.Cv.kClass, Names.Cv.sf_FULL) : sv(Names.Cv.kClass, Names.Cv.sf_HIDDEN));
        break;
      }
      case "rcdelay":
        if (m != null) sf(m, Names.Mc.f_rightClickDelay, Integer.valueOf(parseInt(rest)));
        break;
      case "nojumpdelay":
        if (pl != null) sf(pl, Names.Liv.f_noJumpDelay, Integer.valueOf(parseInt(rest)));
        break;
      case "gamma": {
        Object opt = options();
        Object oi = opt != null ? gf(opt, Names.Opt.f_gamma) : null;
        // the raw field: set() rejects gamma outside 0..1 ("Illegal option value")
        if (oi != null) sf(oi, Names.Oi.f_value, Double.valueOf(Double.parseDouble(rest)));
        break;
      }
      case "graphics": {
        Object opt = options();
        Object oi = opt != null ? gf(opt, Names.Opt.f_graphicsPreset) : null;
        if (oi != null)
          call(oi, Names.Oi.m_set, Names.Oi.md_set,
               rest.equals("1") ? sv(Names.Gpr.kClass, Names.Gpr.sf_FAST) : sv(Names.Gpr.kClass, Names.Gpr.sf_FANCY));
        break;
      }
      case "hidegui": {
        Object opt = options();
        if (opt != null) sf(opt, Names.Opt.f_hideGui, rest.equals("1") ? Boolean.TRUE : Boolean.FALSE);
        break;
      }
      case "destroy": {
        Object gm = gameMode();
        if (gm == null || !fb(gm, Names.Gm.f_isDestroying)) break;
        Object pos = gf(gm, Names.Gm.f_destroyBlockPos);
        if (pos != null) call(gm, Names.Gm.m_destroyBlock, Names.Gm.md_destroyBlock, pos);
        break;
      }
      case "block": {
        String[] a = rest.split(" ");
        Object lv = level();
        Object bp = newInst(Names.BpC.kClass, Names.BpC.cd_ctor,
            Integer.valueOf(parseInt(a[0])), Integer.valueOf(parseInt(a[1])), Integer.valueOf(parseInt(a[2])));
        Object state = lv != null && bp != null
            ? call(lv, Names.Bg.m_getBlockState, Names.Bg.md_getBlockState, bp) : null;
        String name = "";
        if (state != null && !callB(state, Names.Bsb.m_isAir, Names.Bsb.md_isAir)) {
          String n = stateName(state);
          if (n != null && !n.isEmpty()) name = n;
        }
        // respawn anchors also report their charges (the volume only carries names)
        String extra = "";
        if (name.contains("respawn_anchor")) {
          Object prop = sv(Names.Props.kClass, Names.Props.sf_CHARGES);
          Object v = prop != null ? call(state, Names.Bsb.m_getProp, Names.Bsb.md_getProp, prop) : null;
          if (v instanceof Number) extra = " " + ((Number) v).intValue();
        }
        enqueue(reply("block " + a[0] + " " + a[1] + " " + a[2] + " " + name + extra));
        break;
      }
      case "weather": { // render optimizer: rain/thunder strength 0-1 (0 0 = clear)
        String[] a = rest.split(" ");
        Object lv = level();
        if (lv == null || a.length < 2) break;
        sf(lv, Names.Cl.f_rainLevel, Float.valueOf(Float.parseFloat(a[0])));
        sf(lv, Names.Cl.f_thunderLevel, Float.valueOf(Float.parseFloat(a[1])));
        break;
      }
      case "releasekeys": { // clear keys when the active world changes
        for (int key : new int[]{340, 32, 87, 65, 83, 68, 69, 84, 341, 8, 9})
          setKeybindDown(key, false);
        break;
      }
      default:
        break;
    }
  }

  private static void applyAttribute(Object living, Object attribute, double value) {
    if (living == null || attribute == null) return;
    Object attrs = call(living, Names.Liv.m_getAttributes, Names.Liv.md_getAttributes);
    Object inst = attrs != null ? call(attrs, Names.Amap.m_getInstance, Names.Amap.md_getInstance, attribute) : null;
    if (inst != null) call(inst, Names.Ainst.m_setBaseValue, Names.Ainst.md_setBaseValue, Double.valueOf(value));
  }

  // Explosion-damage inputs (reference DamageUtil), written in the order
  // ExternalGame decodes them: toughness f32, Resistance level u8, blast EPF u8.
  private static final String[] ARMOR_SLOTS = {
      Names.Eqs.sf_HEAD, Names.Eqs.sf_CHEST, Names.Eqs.sf_LEGS, Names.Eqs.sf_FEET };

  private static void writeBlastInputs(DataOutputStream o, Object living) throws java.io.IOException {
    float tough = 0f;
    int res = 0, epf = 0;
    if (living != null && isInst(living, Names.Liv.kClass)) {
      try {
        Object attrs = call(living, Names.Liv.m_getAttributes, Names.Liv.md_getAttributes);
        Object attr = sv(Names.Atr.kClass, Names.Atr.sf_ARMOR_TOUGHNESS);
        Object inst = attrs != null && attr != null
            ? call(attrs, Names.Amap.m_getInstance, Names.Amap.md_getInstance, attr) : null;
        Object v = inst != null ? call(inst, Names.Ainst.m_getValue, Names.Ainst.md_getValue) : null;
        if (v instanceof Double) tough = ((Double) v).floatValue();
        Object eff = call(living, Names.Liv.m_getEffect, Names.Liv.md_getEffect,
                          sv(Names.Mfx.kClass, Names.Mfx.sf_RESISTANCE));
        if (eff != null) res = callI(eff, Names.Mei.m_getAmplifier, Names.Mei.md_getAmplifier) + 1;
        epf = blastEpf(living);
        if (TRACE && living == player()) traceEpf(epf);
      } catch (Throwable ex) { if (TRACE) log("trace: blast inputs failed " + ex); }
    }
    o.writeFloat(tough);
    o.writeByte(Math.min(255, res));
    o.writeByte(Math.min(255, epf));
  }

  // Protection + 2 x Blast Protection summed over the four armor pieces.
  private static int blastEpf(Object living) throws Exception {
    int epf = 0;
    for (String slot : ARMOR_SLOTS) {
      Object st = call(living, Names.Liv.m_getItemBySlot, Names.Liv.md_getItemBySlot, sv(Names.Eqs.kClass, slot));
      Object ench = st != null ? call(st, Names.Is.m_getEnchantments, Names.Is.md_getEnchantments) : null;
      // keys + getLevel, not entrySet: its entries are a fastutil type, and Knot's copy
      // of fastutil is not the one this class loader sees
      Object set = ench != null ? call(ench, Names.Ien.m_keySet, Names.Ien.md_keySet) : null;
      if (!(set instanceof Iterable)) continue;
      for (Object holder : (Iterable<?>) set) {
        int lvl = callI(ench, Names.Ien.m_getLevel, Names.Ien.md_getLevel, holder);
        String n = str(call(holder, Names.Hol.m_getRegisteredName, Names.Hol.md_getRegisteredName));
        if ("minecraft:protection".equals(n)) epf += lvl;
        else if ("minecraft:blast_protection".equals(n)) epf += 2 * lvl;
      }
    }
    return epf;
  }

  // Heart Indicators Math inputs, in the order ExternalGame::readGear decodes them.
  private static int effectLevel(Object living, String field) {
    Object eff = call(living, Names.Liv.m_getEffect, Names.Liv.md_getEffect, sv(Names.Mfx.kClass, field));
    return eff != null ? callI(eff, Names.Mei.m_getAmplifier, Names.Mei.md_getAmplifier) + 1 : 0;
  }

  private static void writeGear(DataOutputStream o, Object living) throws java.io.IOException {
    String[] armor = { "", "", "", "" };
    int[] v = new int[11]; // protection fire feather projectile blast | sharpness power density breach | strength weakness
    if (living != null) {
      try {
        for (int i = 0; i < 4; i++) {
          Object st = call(living, Names.Liv.m_getItemBySlot, Names.Liv.md_getItemBySlot, sv(Names.Eqs.kClass, ARMOR_SLOTS[i]));
          armor[i] = orEmpty(itemStackName(st));
          readEnchants(st, v);
        }
        readEnchants(call(living, Names.Liv.m_getMainHandItem, Names.Liv.md_getMainHandItem), v);
        v[9] = effectLevel(living, Names.Mfx.sf_STRENGTH);
        v[10] = effectLevel(living, Names.Mfx.sf_WEAKNESS);
      } catch (Throwable ex) { if (TRACE) log("trace: gear failed " + ex); }
    }
    for (String a : armor) o.writeUTF(a);
    for (int x : v) o.writeByte(Math.min(255, x));
  }

  private static void readEnchants(Object stack, int[] v) throws Exception {
    Object ench = stack != null ? call(stack, Names.Is.m_getEnchantments, Names.Is.md_getEnchantments) : null;
    Object set = ench != null ? call(ench, Names.Ien.m_keySet, Names.Ien.md_keySet) : null; // see blastEpf
    if (!(set instanceof Iterable)) return;
    for (Object holder : (Iterable<?>) set) {
      int lvl = callI(ench, Names.Ien.m_getLevel, Names.Ien.md_getLevel, holder);
      String n = str(call(holder, Names.Hol.m_getRegisteredName, Names.Hol.md_getRegisteredName));
      switch (n == null ? "" : n) {
        case "minecraft:protection": v[0] += lvl; break;
        case "minecraft:fire_protection": v[1] += lvl; break;
        case "minecraft:feather_falling": v[2] += lvl; break;
        case "minecraft:projectile_protection": v[3] += lvl; break;
        case "minecraft:blast_protection": v[4] += lvl; break;
        case "minecraft:sharpness": v[5] += lvl; break;
        case "minecraft:power": v[6] += lvl; break;
        case "minecraft:density": v[7] += lvl; break;
        case "minecraft:breach": v[8] += lvl; break;
        default: break;
      }
    }
  }

  private static void writeDamageEvent(DataOutputStream o, Object living) throws java.io.IOException {
    long stamp = 0;
    String type = "";
    int attacker = 0, direct = 0;
    Object pos = null;
    if (living != null) {
      try {
        Object st = gf(living, Names.Liv.f_lastDamageStamp);
        if (st instanceof Number) stamp = ((Number) st).longValue();
        Object src = call(living, Names.Liv.m_getLastDamageSource, Names.Liv.md_getLastDamageSource);
        if (src != null) {
          type = orEmpty(str(call(call(src, Names.Ds.m_typeHolder, Names.Ds.md_typeHolder), Names.Hol.m_getRegisteredName, Names.Hol.md_getRegisteredName)));
          Object a = call(src, Names.Ds.m_getEntity, Names.Ds.md_getEntity), d = call(src, Names.Ds.m_getDirectEntity, Names.Ds.md_getDirectEntity);
          attacker = a != null ? fi(a, Names.Ent.f_id) : 0;
          direct = d != null ? fi(d, Names.Ent.f_id) : 0;
          pos = call(src, Names.Ds.m_getSourcePosition, Names.Ds.md_getSourcePosition);
        }
      } catch (Throwable ex) { if (TRACE) log("trace: damage event failed " + ex); }
    }
    o.writeLong(stamp);
    o.writeUTF(type);
    o.writeInt(attacker);
    o.writeInt(direct);
    o.writeBoolean(pos != null);
    if (pos != null) {
      o.writeFloat((float) df(pos, Names.V3.f_x));
      o.writeFloat((float) df(pos, Names.V3.f_y));
      o.writeFloat((float) df(pos, Names.V3.f_z));
    }
  }

  // GLFW key -> KeyMapping table (same entries as the internal setKeybindDown).
  private static void setKeybindDown(int key, boolean down) {
    Object opt = options();
    if (opt == null) return;
    String[][] maps = {
        {"340", Names.Opt.f_keyShift}, {"32", Names.Opt.f_keyJump},
        {"87", Names.Opt.f_keyUp}, {"65", Names.Opt.f_keyLeft}, {"83", Names.Opt.f_keyDown}, {"68", Names.Opt.f_keyRight},
        {"69", Names.Opt.f_keyInventory}, {"84", Names.Opt.f_keyChat}, {"341", Names.Opt.f_keySprint},
        {"8", Names.Opt.f_keyAttack}, {"9", Names.Opt.f_keyUse},
    };
    for (String[] mp : maps) {
      if (parseInt(mp[0]) == key) {
        Object km = gf(opt, mp[1]);
        if (km != null) call(km, Names.Key.m_setDown, Names.Key.md_setDown, down ? Boolean.TRUE : Boolean.FALSE);
        return;
      }
    }
  }

  private static int parseInt(String s) {
    try { return Integer.parseInt(s.trim()); } catch (Throwable t) { return 0; }
  }

  // test harness switch (launch_game.ps1 sets GRINCH_DEBUG): extra action traces in the game log
  private static final boolean TRACE = System.getenv("GRINCH_DEBUG") != null;
  private static int g_traceEpf = -1;
  private static void traceEpf(int epf) { // test harness only
    if (g_traceEpf == epf) return;
    g_traceEpf = epf;
    log("trace: " + System.currentTimeMillis() + " self blast epf " + epf);
  }
  private static final boolean[] g_traceBlocking = new boolean[2];
  private static void traceBlocking(int which, String who, boolean now) { // test harness only
    if (g_traceBlocking[which] == now) return;
    g_traceBlocking[which] = now;
    log("trace: " + System.currentTimeMillis() + " blocking " + who + " " + now);
  }

  private static void log(String msg) {
    System.out.println("[GRINCH] " + msg);
  }
}
