// Entry points the tick hook injects into Minecraft code (TickHook). They are
// called from the game's own methods, so nothing may ever escape them.
//
// Minecraft is loaded by Fabric's Knot class loader, which cannot see this jar:
// injected code that named grinch/agent/Hooks threw NoClassDefFoundError on the
// first movement packet and crashed the game. So the injected code only uses JDK
// types -- ((Consumer) System.getProperties().get(key)).accept(player) -- and
// these Consumers (a JDK interface every loader can see) are published under
// those keys BEFORE LocalPlayer is retransformed, and never removed.
package grinch.agent;

import java.util.function.Consumer;

public final class Hooks {
  private Hooks() {}

  static final String PRE = "grinch.hook.pre", POST = "grinch.hook.post", FRAME = "grinch.hook.frame";

  static void publish() {
    Consumer<Object> pre = player -> {
      try { Agent.hookPreSend(player); } catch (Throwable ignored) {}
    };
    Consumer<Object> post = player -> {
      try { Agent.hookPostSend(player); } catch (Throwable ignored) {}
    };
    Consumer<Object> frame = ignored -> {
      try { Agent.hookFrame(); } catch (Throwable t) {}
    };
    System.getProperties().put(PRE, pre);
    System.getProperties().put(POST, post);
    System.getProperties().put(FRAME, frame);
  }
}
