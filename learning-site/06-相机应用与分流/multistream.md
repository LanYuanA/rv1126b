# 16　一颗 IMX415 怎样服务预览、主录像、备录像和拍照

## 16.1 先画清共享点，再选硬件接口

~~~text
sensor → CSI/CIF → ISP → 原始视频帧
                         ├─ 缩小 / 最新帧 → 预览
                         ├─ 主编码 → 按关键帧分段 → 主录像
                         │          └─ 同码流另存 → 同规格备录像
                         ├─ 另一路缩放 / 独立编码 → 异规格备录像
                         └─ 快门选一帧 → JPEG 编码 → 静态封面
~~~

备录像有两种可验证的需求：同码流副本可以复用编码器，低分辨率/低码率备录则要独立输出或转码。写两份到同一块卡只验证了软件分流，独立存储故障容错还需要不同故障域和单支失败处置。这里的 bridge 指单 sensor 管线的连接与扇出。内核已有同名 `bridge.c`、板上有多个 videoN，均不能直接推导并发能力。

## 16.2 在 WSL 完成一个可检查的分流样机

需要 GStreamer base/good 和 `jpegenc`、`matroskamux` 等元素。用合成帧，预览分支用空 sink 以兼容无显示器 WSL，主备录像共享同一封装结果，低频 JPEG 代表拍照支路。输出到新临时目录。

在本工作区的新终端先执行[第 13 章的 WSL 环境命令](gstreamer.md)，并用 `gst-inspect-1.0 jpegenc` 和 `gst-inspect-1.0 matroskamux` 确认编码与封装插件可用。

~~~bash
(
set -eu
d=$(mktemp -d)
echo "$d"
gst-launch-1.0 -q videotestsrc num-buffers=30 ! 'video/x-raw,format=I420,width=320,height=240,framerate=30/1' ! tee name=v \
  v. ! queue ! fakesink sync=false \
  v. ! queue ! jpegenc ! matroskamux ! tee name=m \
    m. ! queue ! filesink location="$d/main.mkv" \
    m. ! queue ! filesink location="$d/backup.mkv" \
  v. ! queue ! videorate drop-only=true ! 'video/x-raw,framerate=1/1' ! jpegenc ! multifilesink location="$d/still-%02d.jpg"
cmp "$d/main.mkv" "$d/backup.mkv"
gst-launch-1.0 -q filesrc location="$d/main.mkv" ! matroskademux ! jpegdec ! fakesink
file "$d"/*
)
~~~

tee 为多个下游发出 buffer 引用。每个 queue 提供线程边界和有限缓冲，某支长期变慢，队列填满后仍会反压。预览优先最新画面时，可选择小队列丢旧帧。录像若要求连续，应给出缓冲时间与过载策略；不能靠无限排队。用 `gst-inspect-1.0 queue` 对照 max-size-buffers、bytes、time，最先达到的限制起作用。上面的 JPEG 抽样只模拟支路；真实快门需选择与请求时间最接近的样本并记录对应 PTS。

在本工作区的 WSL 已验证上面的原样管线：两份 Matroska 通过 cmp，主文件解码至 EOS，同时生成 320×240 的 JPEG。此轮的源是 videotestsrc，编码是 JPEG，接收预览的是 fakesink。对应板上 H.264/H.265 编码、独立低码率备录和真实显示仍需逐支验证。

## 16.3 如何落到 Rockchip

<Sdk id="bind" />

读 SDK `simple_vi_bind_vpss_bind_venc.c` 里的两次 `RK_MPI_SYS_Bind`：第一次的源/目标分别是 VI 通道和 VPSS，第二次是 VPSS 与 VENC。先抄下 module ID、device ID、channel ID、输出尺寸和缓冲数量。继续追 `UnBind` 及退出清理。再读 `simple_vi_bind_venc_jpeg.c` 的 JPEG 支路。样例的平台条件、内核 ABI、库和实际可用通道要逐项核对。已有 3A 服务参与时要明确谁拥有初始化和控制权。

每加一路就测一遍相同场景：先预览，再主录，再同码流备录或独立备录，最后在录像中触发单拍。每一格填 `sequence 间隙 / fps / 首帧 ms / 尾延迟 / 编码通道数 / 内存峰值 / 每个文件可解码性`。保留失败的组合。主码流和备码流分辨率尚未定，不能提前宣布“四路 4K”。按 GOP 分段时，关键帧间隔决定能多接近目标段长。[GStreamer splitmuxsink](https://gstreamer.freedesktop.org/documentation/multifile/splitmuxsink.html)

## 16.4 “会动的 JPG”要以哪个播放器验收

先选容器格式和目标相册，再定义快门时刻 T。给已编码视频维护有限时长环形缓存；触发后保留 T 前可独立解码的关键帧及随后数据，再收 T 后的视频。使用同一时间基准对齐封面和视频，重写容器时间戳时保留封面在短片内的相对时间。若缓存正好从 P 帧开始，需要向前保留其依赖的关键帧，或对片头重新编码。

- Android Motion Photo 可采用 JPEG 主图、规范要求的 XMP 容器目录和附加视频。核对项目顺序、长度、视频起点及展示时间；静态解码器应能读封面，支持该规范的查看器应能播放动态部分。[Android Motion Photo 规范](https://developer.android.com/media/platform/motion-photo-format)
- Apple Live Photo 的照片与配对视频是不同资源，需用匹配的标识和静帧时序在目标相册验证。扩展名为 JPG 不能独自声明兼容。验收分为静图能看、相册识别为动态、按快门位置正确播放。[Apple PhotoKit Live Photo](https://developer.apple.com/documentation/photos/phlivephoto)

**复盘**　慢备盘拖垮预览时，先确定堵在编码前还是编码后，保护必须连续的支路，给不要求连续的支路定义丢弃策略。排查这类问题时，可以把各分支的时间戳与内核事件对齐。[诊断、裁剪与 FrameScope](../08-诊断裁剪与面试/diagnostics.md)
