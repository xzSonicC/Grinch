package io.netty.channel;
import java.util.*;
public final class ChannelPipeline {
    private final Map<String, Object> handlers = new LinkedHashMap<>();
    public void put(String name, Object handler) { handlers.put(name, handler); }
    public Map<String, Object> toMap() { return new LinkedHashMap<>(handlers); }
    public Object get(String name) { return handlers.get(name); }
    public Object remove(String name) { return handlers.remove(name); }
    public ChannelPipeline addBefore(String before, String name, ChannelHandler handler) {
        if (!handlers.containsKey(before) || handlers.containsKey(name)) throw new IllegalArgumentException();
        handlers.put(name, handler); return this;
    }
}
