import grinch.observe.ActivityObserver;
import io.netty.channel.*;
import java.lang.reflect.*;
import java.util.concurrent.Executor;
import net.minecraft.*;

public final class ActivityObserverTest {
    private static int checks;
    private static native void begin();
    private static native String take();
    private static void check(boolean ok, String message) { ++checks; if (!ok) throw new AssertionError(message); }
    public static final class Channel {
        final ChannelPipeline pipeline = new ChannelPipeline();
        public Executor eventLoop() { return Runnable::run; }
        public ChannelPipeline pipeline() { return pipeline; }
    }
    public static void main(String[] args) throws Exception {
        System.load(args[0]); begin();
        Channel channel = new Channel(); Object connection = new Object(); channel.pipeline.put("minecraft", connection);
        ActivityObserver.install(channel, connection);
        check(ActivityObserver.status() == 2, "observer installed on the event executor");
        check(take().startsWith("7:"), "connection change publishes a native epoch reset");
        Object handler = channel.pipeline.get("grinch_activity_observer_v1");
        ActivityObserver.install(channel, connection);
        check(handler == channel.pipeline.get("grinch_activity_observer_v1"), "repeat activation does not duplicate handlers");
        ChannelInboundHandler inbound = (ChannelInboundHandler)handler;
        ChannelHandlerContext ctx = new ChannelHandlerContext(); Object unknown = new Object();
        inbound.channelRead(ctx, unknown);
        check(ctx.last == unknown && ctx.reads == 1 && take().isEmpty(), "unknown packet is forwarded unchanged");
        class_2676 light = new class_2676(); light.data.updated.set(5); light.data.bytes.add(new byte[2048]); light.data.bytes.get(0)[0] = (byte)197;
        inbound.channelRead(ctx, light);
        light.data.bytes.get(0)[0] = 0;
        check(ctx.last == light && ctx.reads == 2, "observed light packet is forwarded exactly once");
        check(take().equals("1:-3:7:5:2048:197:0:"), "native event owns a copy independent of the packet buffer");
        class_2672 chunk = new class_2672(); chunk.data.empty.set(3); inbound.channelRead(ctx, chunk);
        check(take().startsWith("6:4:-8:"), "chunk-load observation precedes its light baseline");
        check(take().equals("2:4:-8:3:2048:0:0:"), "empty light section is a zero baseline, not an activity signal");
        class_2676 malformed = new class_2676(); malformed.data.updated.set(1); malformed.data.bytes.add(new byte[2049]);
        inbound.channelRead(ctx, malformed);
        check(ctx.last == malformed && take().isEmpty(), "malformed observation cannot consume the underlying packet");
        long before = ActivityObserver.errors();
        malformed.data.bytes.clear(); malformed.data.bytes.add(null);
        inbound.channelRead(ctx, malformed);
        check(ctx.last == malformed, "incomplete light data still reaches the game handler");
        RuntimeException expected = new RuntimeException("downstream failure"); ctx.fail = expected;
        try { inbound.channelRead(ctx, unknown); throw new AssertionError("missing downstream failure"); }
        catch (RuntimeException failure) { check(failure == expected, "preserve downstream exception identity"); }
        ctx.fail = null;
        inbound.channelRegistered(ctx); inbound.channelUnregistered(ctx); inbound.channelActive(ctx); inbound.channelInactive(ctx);
        inbound.channelReadComplete(ctx); inbound.channelWritabilityChanged(ctx); inbound.userEventTriggered(ctx, unknown); inbound.exceptionCaught(ctx, expected);
        check(ctx.forwarded == 8 && ctx.last == expected, "forward every inbound lifecycle/error callback");
        ActivityObserver.disable();
        check(channel.pipeline.get("grinch_activity_observer_v1") == null, "disable removes only the owned handler");
        inbound.channelRead(ctx, light);
        check(ctx.last == light && take().isEmpty(), "stale handler is inert after disable");
        Object other = new Object(); channel.pipeline.put("grinch_activity_observer_v1", other);
        ActivityObserver.install(channel, connection);
        check(ActivityObserver.status() == -1 && channel.pipeline.get("grinch_activity_observer_v1") == other, "preserve a foreign handler on tag collision");
        take(); ActivityObserver.disable();
        check(channel.pipeline.get("grinch_activity_observer_v1") == other, "cleanup never removes the foreign handler");
        Method publish = ActivityObserver.class.getDeclaredMethod("publish", long.class, int.class, int.class, int.class, int.class, int.class,
            double.class, double.class, double.class, byte[].class, int[].class, String.class);
        publish.setAccessible(true);
        publish.invoke(null, 100L, 1, 0, 0, 0, 0, 0d, 0d, 0d, new byte[2049], null, "bad");
        check(take().isEmpty(), "native boundary rejects oversized light buffers");
        publish.invoke(null, 100L, 3, 0, 0, 0, 0, 0d, 0d, 0d, null, new int[]{1, 2}, "bad");
        check(take().isEmpty(), "native boundary rejects partial block tuples");
        publish.invoke(null, 100L, 4, 0, 0, 0, 0, Double.NaN, 0d, 0d, null, null, "bad");
        check(take().isEmpty(), "native boundary rejects non-finite coordinates");
        publish.invoke(null, 100L, 1, 0, 0, Integer.MAX_VALUE, 0, 0d, 0d, 0d, new byte[2048], null, "bad");
        check(take().isEmpty(), "native boundary rejects invalid section coordinates");
        publish.invoke(null, 100L, 7, 0, 0, 0, 0, 0d, 0d, 0d, null, null, "test reset"); take();
        Throwable[] error = new Throwable[1];
        Thread io = new Thread(() -> {
            try {
                byte[] copied = new byte[2048]; copied[0] = 42;
                publish.invoke(null, 100L, 1, 0, 0, 3, 0, 0d, 0d, 0d, copied, null, "io-thread");
                copied[0] = 0;
            } catch (Throwable failure) { error[0] = failure; }
        });
        io.start(); io.join();
        check(error[0] == null && take().equals("1:0:0:3:2048:42:0:io-thread"), "network-thread callbacks use their own JNIEnv and copy buffers");
        publish.invoke(null, 99L, 4, 0, 0, 0, 0, 0d, 0d, 0d, null, null, "old connection");
        check(take().isEmpty(), "discard stale connection observations");
        System.out.println("Observer/JNI checks passed: " + checks);
    }
}
