package io.netty.channel;
public final class ChannelHandlerContext {
    public Object last;
    public int reads, forwarded;
    public RuntimeException fail;
    public ChannelHandlerContext fireChannelRead(Object value) {
        if (fail != null) throw fail;
        last = value; ++reads; return this;
    }
    public ChannelHandlerContext fireExceptionCaught(Throwable value) { last = value; ++forwarded; return this; }
    public ChannelHandlerContext fireUserEventTriggered(Object value) { last = value; ++forwarded; return this; }
    public ChannelHandlerContext fireChannelRegistered() { ++forwarded; return this; }
    public ChannelHandlerContext fireChannelUnregistered() { ++forwarded; return this; }
    public ChannelHandlerContext fireChannelActive() { ++forwarded; return this; }
    public ChannelHandlerContext fireChannelInactive() { ++forwarded; return this; }
    public ChannelHandlerContext fireChannelReadComplete() { ++forwarded; return this; }
    public ChannelHandlerContext fireChannelWritabilityChanged() { ++forwarded; return this; }
}
