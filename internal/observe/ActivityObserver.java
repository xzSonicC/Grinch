package grinch.observe;

import java.lang.reflect.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicLong;

/** Read-only inbound observer for the production Fabric 1.21.11 namespace.
 * Every inbound event is forwarded unchanged, including when observation fails.
 * Only copied, bounded observations cross the native boundary. */
public final class ActivityObserver implements InvocationHandler {
    public static final int ABI = 1;
    private static final String TAG = "grinch_activity_observer_v1";
    private static final ConcurrentMap<String, Method> METHODS = new ConcurrentHashMap<>();
    private static final ConcurrentMap<String, Field> FIELDS = new ConcurrentHashMap<>();
    private static final ConcurrentMap<Object, Object[]> STATES = new ConcurrentHashMap<>();
    private static final AtomicLong REVISION = new AtomicLong(1);
    private static final ThreadLocal<Long> CALLBACK_REVISION = new ThreadLocal<>();
    private static final byte[] ZERO = new byte[2048];
    private static volatile Object selected;
    private static volatile boolean enabled;
    private static volatile int state;
    private static volatile long errors;
    private final Object channel;
    private final ClassLoader loader;

    private static native void publish(long revision, int kind, int cx, int cz, int section, int auxiliary,
                                       double x, double y, double z, byte[] light, int[] changes, String detail);
    private ActivityObserver(Object channel) { this.channel = channel; this.loader = ActivityObserver.class.getClassLoader(); }
    public static int status() { return state; }
    public static long errors() { return errors; }

    public static synchronized void install(Object channel, Object connection) {
        if (channel == null) { disable(); return; }
        if (selected == channel && (state == 1 || state == 2)) { enabled = true; return; }
        disable(); selected = channel; enabled = true; state = 1;
        publish(REVISION.incrementAndGet(), 7, 0, 0, 0, 0, 0, 0, 0, null, null, "Observer connection changed");
        try {
            Object loop = call(channel, "eventLoop");
            ((Executor)loop).execute(() -> {
                if (!enabled || selected != channel) return;
                try {
                    Object pipeline = call(channel, "pipeline");
                    Class<?> pipelineType = type("io.netty.channel.ChannelPipeline");
                    Map<?, ?> map = (Map<?, ?>)pipelineType.getMethod("toMap").invoke(pipeline);
                    String before = null;
                    for (Map.Entry<?, ?> entry : map.entrySet()) if (entry.getValue() == connection) before = String.valueOf(entry.getKey());
                    if (before == null) throw new IllegalStateException("Minecraft packet handler missing");
                    Object existing = pipelineType.getMethod("get", String.class).invoke(pipeline, TAG);
                    if (existing != null) {
                        if (!owned(existing)) throw new IllegalStateException("Observer tag belongs to another handler");
                        pipelineType.getMethod("remove", String.class).invoke(pipeline, TAG);
                    }
                    Object proxy = Proxy.newProxyInstance(ActivityObserver.class.getClassLoader(),
                        new Class<?>[]{type("io.netty.channel.ChannelInboundHandler")}, new ActivityObserver(channel));
                    pipelineType.getMethod("addBefore", String.class, String.class, type("io.netty.channel.ChannelHandler"))
                        .invoke(pipeline, before, TAG, proxy);
                    state = selected == channel && enabled ? 2 : 0;
                } catch (Throwable failure) { if (selected == channel) { state = -1; enabled = false; } }
            });
        } catch (Throwable failure) { state = -1; enabled = false; }
    }
    public static synchronized void disable() {
        enabled = false; Object old = selected; selected = null; state = 0;
        if (old == null) return;
        try {
            ((Executor)call(old, "eventLoop")).execute(() -> {
                try {
                    Object pipeline = call(old, "pipeline"); Class<?> p = type("io.netty.channel.ChannelPipeline");
                    Object handler = p.getMethod("get", String.class).invoke(pipeline, TAG);
                    if (handler != null && owned(handler)) p.getMethod("remove", String.class).invoke(pipeline, TAG);
                } catch (Throwable ignored) { }
            });
        } catch (Throwable ignored) { }
    }
    private static boolean owned(Object handler) {
        return Proxy.isProxyClass(handler.getClass()) && Proxy.getInvocationHandler(handler) instanceof ActivityObserver;
    }
    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        String name = method.getName();
        if (name.equals("toString")) return TAG;
        if (name.equals("hashCode")) return System.identityHashCode(proxy);
        if (name.equals("equals")) return proxy == args[0];
        if (name.equals("handlerAdded") || name.equals("handlerRemoved")) return null;
        Object ctx = args[0];
        if (name.equals("channelRead")) {
            if (enabled && selected == channel) {
                CALLBACK_REVISION.set(REVISION.get());
                try { observe(args[1], 0); } catch (Throwable ignored) { ++errors; }
                finally { CALLBACK_REVISION.remove(); }
            }
            return context(ctx, "fireChannelRead", Object.class, args[1]);
        }
        if (name.equals("exceptionCaught")) return context(ctx, "fireExceptionCaught", Throwable.class, args[1]);
        if (name.equals("userEventTriggered")) return context(ctx, "fireUserEventTriggered", Object.class, args[1]);
        String forward = switch (name) {
            case "channelRegistered" -> "fireChannelRegistered";
            case "channelUnregistered" -> "fireChannelUnregistered";
            case "channelActive" -> "fireChannelActive";
            case "channelInactive" -> "fireChannelInactive";
            case "channelReadComplete" -> "fireChannelReadComplete";
            case "channelWritabilityChanged" -> "fireChannelWritabilityChanged";
            default -> null;
        };
        return forward == null ? null : context(ctx, forward, null, null);
    }
    private static Object context(Object ctx, String name, Class<?> parameter, Object value) throws Throwable {
        try {
            Class<?> c = type("io.netty.channel.ChannelHandlerContext");
            return parameter == null ? c.getMethod(name).invoke(ctx) : c.getMethod(name, parameter).invoke(ctx, value);
        } catch (InvocationTargetException e) { throw e.getCause(); }
    }
    private static Class<?> type(String name) throws ClassNotFoundException { return Class.forName(name, false, ActivityObserver.class.getClassLoader()); }
    private static Object call(Object object, String name) throws ReflectiveOperationException {
        String key = object.getClass().getName() + "#" + name;
        Method method = METHODS.get(key);
        if (method == null) { method = object.getClass().getMethod(name); method.setAccessible(true); METHODS.put(key, method); }
        return method.invoke(object);
    }
    private static Object field(Object object, String name) throws ReflectiveOperationException {
        String key = object.getClass().getName() + "#" + name;
        Field f = FIELDS.get(key);
        if (f == null) {
            Class<?> at = object.getClass();
            while (at != null) {
                try { f = at.getDeclaredField(name); break; } catch (NoSuchFieldException ignored) { at = at.getSuperclass(); }
            }
            if (f == null) throw new NoSuchFieldException(name);
            f.setAccessible(true); FIELDS.put(key, f);
        }
        return f.get(object);
    }
    private static int integer(Object object, String name) throws ReflectiveOperationException { return ((Number)call(object, name)).intValue(); }
    private static double decimal(Object object, String name) throws ReflectiveOperationException { return ((Number)call(object, name)).doubleValue(); }
    private static String registryName(String registryField, Object value) throws ReflectiveOperationException {
        Object registry = type("net.minecraft.class_7923").getField(registryField).get(null);
        Object id = type("net.minecraft.class_2378").getMethod("method_10221", Object.class).invoke(registry, value);
        return id == null ? "" : id.toString();
    }
    private static Object[] stateInfo(Object state) throws ReflectiveOperationException {
        Object[] cached = STATES.get(state); if (cached != null) return cached;
        int id = ((Number)type("net.minecraft.class_2248").getMethod("method_9507", type("net.minecraft.class_2680")).invoke(null, state)).intValue();
        String block = registryName("field_41175", call(state, "method_26204"));
        cached = new Object[]{id, block}; if (STATES.size() >= 8192) STATES.clear(); STATES.put(state, cached); return cached;
    }
    private static boolean redstone(String block) {
        String n = block.startsWith("minecraft:") ? block.substring(10) : block;
        return switch (n) {
            case "redstone_wire", "repeater", "comparator", "redstone_torch", "redstone_wall_torch", "redstone_lamp", "observer",
                 "piston", "sticky_piston", "piston_head", "moving_piston", "dispenser", "dropper", "hopper", "note_block",
                 "daylight_detector", "lever", "tripwire_hook", "target", "crafter", "redstone_block" -> true;
            default -> n.endsWith("_button") || n.endsWith("_pressure_plate");
        };
    }
    private static void emit(int kind, int cx, int cz, int section, int aux, double x, double y, double z,
                             byte[] light, int[] changes, String detail) {
        if (!enabled) return;
        Long revision = CALLBACK_REVISION.get();
        publish(revision == null ? REVISION.get() : revision, kind, cx, cz, section, aux, x, y, z, light, changes, detail == null ? "" : detail);
    }
    private static void light(Object data, int cx, int cz, boolean baseline) throws ReflectiveOperationException {
        BitSet mask = (BitSet)call(data, "method_38608"), empty = (BitSet)call(data, "method_38609");
        List<?> updates = (List<?>)call(data, "method_38610");
        if (updates.size() > 128 || mask.length() > 128 || empty.length() > 128) return;
        if (baseline) emit(6, cx, cz, 0, 0, 0, 0, 0, null, null, "");
        int index = 0;
        for (int bit = mask.nextSetBit(0); bit >= 0 && index < updates.size(); bit = mask.nextSetBit(bit + 1)) {
            Object update = updates.get(index++);
            if (update instanceof byte[] bytes && bytes.length == 2048) emit(baseline ? 2 : 1, cx, cz, bit, 0, 0, 0, 0, bytes, null, "");
        }
        for (int bit = empty.nextSetBit(0); bit >= 0; bit = empty.nextSetBit(bit + 1)) emit(baseline ? 2 : 1, cx, cz, bit, 0, 0, 0, 0, ZERO, null, "");
    }
    private static int[] block(Object position, Object state) throws ReflectiveOperationException {
        Object[] info = stateInfo(state);
        return new int[]{integer(position, "method_10263"), integer(position, "method_10264"), integer(position, "method_10260"),
            ((Number)info[0]).intValue(), redstone((String)info[1]) ? 1 : 0};
    }
    private static String sound(Object sound) throws ReflectiveOperationException { return call(call(sound, "comp_349"), "comp_3319").toString(); }
    private static String usefulSound(String id) {
        if (id.contains("chest.open") || id.contains("chest.close") || id.contains("barrel.open") || id.contains("barrel.close") || id.contains("shulker_box.open") || id.contains("shulker_box.close")) return "Storage sound; actor unconfirmed";
        if (id.contains("anvil.use") || id.contains("grindstone.use") || id.contains("smithing_table.use") || id.contains("cartography_table.use") || id.contains("stonecutter.use") || id.contains("loom.use") || id.contains("enchantment_table.use")) return "Workstation sound; actor unconfirmed";
        if (id.contains("entity.player.") && (id.contains("swim") || id.contains("splash") || id.contains("fall") || id.contains("attack") || id.contains("burp") || id.contains("levelup"))) return "Player sound; actor unconfirmed";
        return null;
    }
    private void observe(Object packet, int depth) throws ReflectiveOperationException {
        if (packet == null || depth > 4) return;
        String name = packet.getClass().getName();
        if (name.equals("net.minecraft.class_8042")) {
            int count = 0;
            for (Object child : (Iterable<?>)call(packet, "method_48324")) { if (++count > 4096) break; observe(child, depth + 1); }
            return;
        }
        switch (name) {
            case "net.minecraft.class_2678", "net.minecraft.class_2724" -> { if (enabled && selected == channel) { CALLBACK_REVISION.set(REVISION.incrementAndGet()); emit(7, 0, 0, 0, 0, 0, 0, 0, null, null, "World reset"); } }
            case "net.minecraft.class_2779" -> { if ((Boolean)call(packet, "method_11924") && enabled && selected == channel) { CALLBACK_REVISION.set(REVISION.incrementAndGet()); emit(7, 0, 0, 0, 0, 0, 0, 0, null, null, "Advancement reset"); } }
            case "net.minecraft.class_2676" -> light(call(packet, "method_38600"), integer(packet, "method_11558"), integer(packet, "method_11554"), false);
            case "net.minecraft.class_2672" -> light(call(packet, "method_38599"), integer(packet, "method_11523"), integer(packet, "method_11524"), true);
            case "net.minecraft.class_2626" -> emit(3, 0, 0, 0, 0, 0, 0, 0, null, block(call(packet, "method_11309"), call(packet, "method_11308")), "");
            case "net.minecraft.class_2637" -> {
                Object section = field(packet, "field_26345"); short[] positions = (short[])field(packet, "field_26346"); Object[] states = (Object[])field(packet, "field_26347");
                int count = Math.min(positions.length, states.length); if (count > 4096) return;
                int cx = integer(section, "method_10263"), cy = integer(section, "method_10264"), cz = integer(section, "method_10260");
                int[] changes = new int[count * 5];
                for (int i = 0; i < count; ++i) {
                    int packed = positions[i] & 0xffff; Object[] info = stateInfo(states[i]); int at = i * 5;
                    changes[at] = cx * 16 + ((packed >>> 8) & 15); changes[at + 1] = cy * 16 + (packed & 15); changes[at + 2] = cz * 16 + ((packed >>> 4) & 15);
                    changes[at + 3] = ((Number)info[0]).intValue(); changes[at + 4] = redstone((String)info[1]) ? 1 : 0;
                }
                emit(3, 0, 0, 0, 0, 0, 0, 0, null, changes, "");
            }
            case "net.minecraft.class_2767" -> {
                String detail = usefulSound(sound(call(packet, "method_11894")));
                if (detail != null) emit(4, 0, 0, 0, 0, decimal(packet, "method_11890"), decimal(packet, "method_11889"), decimal(packet, "method_11893"), null, null, detail);
            }
            case "net.minecraft.class_2765" -> {
                String detail = usefulSound(sound(call(packet, "method_11882")));
                if (detail != null) emit(5, 0, 0, 0, integer(packet, "method_11883"), 0, 0, 0, null, null, detail);
            }
            case "net.minecraft.class_2623" -> {
                String block = registryName("field_41175", call(packet, "method_11295"));
                if (integer(packet, "method_11294") == 1 && integer(packet, "method_11296") > 0 && (block.contains("chest") || block.contains("shulker_box") || block.contains("barrel"))) {
                    Object at = call(packet, "method_11298");
                    emit(4, 0, 0, 0, 0, integer(at, "method_10263") + .5, integer(at, "method_10264"), integer(at, "method_10260") + .5, null, null, "Storage viewers; actor unconfirmed");
                }
            }
            case "net.minecraft.class_2604" -> {
                String type = registryName("field_41177", call(packet, "method_11169"));
                if (type.contains("arrow") || type.contains("trident") || type.contains("pearl") || type.contains("potion") || type.contains("snowball") || type.endsWith(":egg") || type.contains("wind_charge") || type.contains("fishing_bobber"))
                    emit(4, 0, 0, 0, integer(packet, "method_11166"), decimal(packet, "method_11175"), decimal(packet, "method_11174"), decimal(packet, "method_11176"), null, null, "Projectile point; owner unconfirmed");
            }
            case "net.minecraft.class_2663" -> {
                int status = integer(packet, "method_11470");
                String detail = status == 35 ? "Player totem use" : status == 3 ? "Player death" : status == 9 ? "Player finished using item" : status >= 47 && status <= 52 ? "Player equipment break" : null;
                if (detail != null) emit(5, 0, 0, 0, ((Number)field(packet, "field_12175")).intValue(), 0, 0, 0, null, null, detail);
            }
            case "net.minecraft.class_8043" -> emit(5, 0, 0, 0, integer(packet, "comp_1202"), 0, 0, 0, null, null, "Player hurt");
            default -> { }
        }
    }
}
