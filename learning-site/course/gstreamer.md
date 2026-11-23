# 13　从一个 V4L2 fd 到 GStreamer 应用

## 13.1 不占摄像头，先跑通协商和线程

在装有 GStreamer 工具和 base 插件的 WSL 运行。`gst-inspect-1.0` 查本机元素的 pad、属性和支持的 caps。`gst-launch-1.0 -v` 展示实际协商结果。每段 `!` 连接前一元素的 source pad 与后一元素的 sink pad。

**本工作区怎样复现。** 本次验证在 WSL 中将已缓存的 Ubuntu deb 包解压到实验目录。若当前终端没有 gst-launch，在工作区根目录执行下面整段（同一终端继续本章和第 16 章），无需安装系统包。依赖系统已有 GStreamer core、GLib、Python GI 和 coreelements。换主机可用发行版提供的 `gstreamer1.0-tools`、`gstreamer1.0-plugins-base`、`gstreamer1.0-plugins-good`、`python3-gi` 和 `gir1.2-gstreamer-1.0` 提供对应命令与绑定。

~~~bash
gstroot="$PWD/output/textbook-check/gst"
mkdir -p "$gstroot"
for pkg in gstreamer1.0-tools gstreamer1.0-plugins-base gstreamer1.0-plugins-good libgstreamer-plugins-base1.0-0 liborc-0.4-0t64 gir1.2-gstreamer-1.0; do
  for deb in /var/cache/apt/archives/"$pkg"_*.deb; do
    if test -f "$deb"; then dpkg-deb -x "$deb" "$gstroot"; fi
  done
done
export PATH="$gstroot/usr/bin:$PATH"
export LD_LIBRARY_PATH="$gstroot/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export GST_PLUGIN_PATH="$gstroot/usr/lib/x86_64-linux-gnu/gstreamer-1.0"
export GI_TYPELIB_PATH="$gstroot/usr/lib/x86_64-linux-gnu/girepository-1.0"
export GST_REGISTRY="$gstroot/registry.bin"
gst-launch-1.0 --version
gst-inspect-1.0 videotestsrc >/dev/null
~~~

若这里显示命令或插件缺失，在进入实验前先核对上面相应软件包。首次运行可能报告其他无关插件缺少动态库，可以用 `gst-inspect-1.0 元素名` 单独确认实际使用的每个元素。

~~~bash
gst-inspect-1.0 videotestsrc
gst-launch-1.0 -v videotestsrc num-buffers=30 ! \
  'video/x-raw,format=NV12,width=320,height=240,framerate=30/1' ! tee name=t \
  t. ! queue ! fakesink sync=false \
  t. ! queue ! fakesink sync=false
~~~

观察三个事实：两条分支都有 NV12 caps、管线进入 PLAYING、有限输入自然到 EOS。这里使用合成源和空 sink，`sync=false` 可让它尽快跑完，不能据耗时评估相机帧率。把过滤器改为 `video/x-h264` 直接接原始源是一个可控错误：双方 pad 无可相交格式，链接/协商会失败。capsfilter 约束格式，颜色转换要靠 `videoconvert` 等元素。[GStreamer tee 与分支线程](https://gstreamer.freedesktop.org/documentation/coreelements/tee.html)

## 13.2 用应用代码把样本取出来

WSL 安装了 Python GI 和 Gst typelib 的情况下，在工作区根目录执行 `/usr/bin/python3 learning-site/examples/gst_samples.py`。代码复用了上节的 caps，只把最后一站换成可供应用取样的 appsink。

<<< ../examples/gst_samples.py

预期三条数据各 115200 字节，PTS 以纳秒约每 33.33 ms 递增。`GstSample` 持有 `GstBuffer` 及其 caps，`get_size` 可以查数据长度；不需要看像素时无需映射或复制。应用持有样本会延长缓冲寿命，过慢时 appsink 会积压或反压上游。`max-buffers` 给出上限，丢弃还是阻塞要按用途选择。bus 报告错误和 EOS，finally 释放整条管线。[appsink 应用接口](https://gstreamer.freedesktop.org/documentation/app/appsink.html)

## 13.3 换回 RV1126B 时，哪些条件会变

先执行只读查询。若程序或元素缺失，把输出记为根文件系统能力缺口。`gst-inspect-1.0` 在 WSL 的结果不能证明板端镜像也有插件。

~~~bash
adb shell 'command -v gst-launch-1.0; command -v gst-inspect-1.0'
adb shell 'gst-inspect-1.0 v4l2src'
adb shell 'v4l2-ctl -d /dev/video23 --get-fmt-video'
~~~

到上板实验时，确认节点和业务占用后，用 `adb shell 'gst-launch-1.0 -v v4l2src device=/dev/video23 io-mode=mmap num-buffers=30 ! fakesink sync=false'` 建立第一条真实路径。`v4l2src` 封装应用本来要写的 open、ioctl 和缓冲池操作，协商出的实际格式以日志为准；订阅同一输出的两个独立 v4l2src 可能竞争同一队列。先用一个 source；需要分流时再把它接到 tee。[v4l2src 的能力与 I/O 模式](https://gstreamer.freedesktop.org/documentation/video4linux2/v4l2src.html)

## 13.4 黑屏、慢、协商失败怎样分开

`no element` 先解决插件注册；`not-negotiated` 看相邻 pad 的 caps 和 memory features；`Device or resource busy` 先查谁拥有队列；有样本但显示黑屏则先看文件样本、stride、sink 的显示环境。需要追协商时只给当前命令临时设置 `GST_DEBUG=GST_CAPS:5,v4l2*:4`，保留第一处冲突。导出和导入 DMA-BUF 是两侧独立能力，选择 `io-mode=dmabuf` 后还要验证下游能接受相应格式、布局和同步机制。

**验收**　说明一帧的三种标识：V4L2 sequence 标源端顺序、index 标槽位、GstBuffer PTS 是展示时间轴；关联前核对时钟与变换。要解释画面中的颜色、曝光和噪声，还需要看 ISP 与 3A 如何处理像素。[ISP 与 3A](isp.md)
