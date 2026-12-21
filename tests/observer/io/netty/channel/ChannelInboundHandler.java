package io.netty.channel;
public interface ChannelInboundHandler extends ChannelHandler {
    void channelRead(ChannelHandlerContext ctx, Object packet) throws Exception;
    void channelRegistered(ChannelHandlerContext ctx) throws Exception;
    void channelUnregistered(ChannelHandlerContext ctx) throws Exception;
    void channelActive(ChannelHandlerContext ctx) throws Exception;
    void channelInactive(ChannelHandlerContext ctx) throws Exception;
    void channelReadComplete(ChannelHandlerContext ctx) throws Exception;
    void channelWritabilityChanged(ChannelHandlerContext ctx) throws Exception;
    void userEventTriggered(ChannelHandlerContext ctx, Object event) throws Exception;
}
