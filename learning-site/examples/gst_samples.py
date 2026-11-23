"""在有 PyGObject 和 GStreamer 的主机使用合成源演示三个样本。"""
import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst

Gst.init(None)
pipe = Gst.parse_launch(
    "videotestsrc num-buffers=3 ! "
    "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
    "appsink name=sink max-buffers=2 sync=false"
)
sink = pipe.get_by_name("sink")
bus = pipe.get_bus()
try:
    if pipe.set_state(Gst.State.PLAYING) == Gst.StateChangeReturn.FAILURE:
        raise RuntimeError("管线无法进入 PLAYING")
    for i in range(3):
        sample = sink.emit("try-pull-sample", 3 * Gst.SECOND)
        if sample is None:
            message = bus.pop_filtered(Gst.MessageType.ERROR)
            raise RuntimeError(message.parse_error() if message else "超时或流已结束")
        buf = sample.get_buffer()
        print(i, "PTS(ns)", buf.pts, "bytes", buf.get_size())
        # 下次循环前释放本次样本引用，缓冲池可以复用这块内存。
        del buf, sample
    message = bus.timed_pop_filtered(3 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
    if message is None:
        raise RuntimeError("等待 EOS 超时")
    if message.type == Gst.MessageType.ERROR:
        raise RuntimeError(message.parse_error())
finally:
    pipe.set_state(Gst.State.NULL)
