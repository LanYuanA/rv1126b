# 12　从 open 到看见一帧，逐条拆解 V4L2

## 12.1 先写一个只查询节点能力的 C 程序

在工作区根运行。`/dev/null` 是一个刻意安排的反例。open 能成功，随后 `VIDIOC_QUERYCAP` 返回 ENOTTY，可以精确定位失败发生在哪一步。`capabilities` 可能描述整个设备家族，设置 DEVICE_CAPS 时看 `device_caps` 才能判断当前节点。

~~~bash
mkdir -p output/textbook-check
gcc -std=gnu11 -Wall -Wextra -Werror learning-site/examples/querycap.c -o output/textbook-check/querycap
output/textbook-check/querycap /dev/null
~~~

`examples/querycap.c:24`

~~~c
do {
	rc = ioctl(fd, VIDIOC_QUERYCAP, &cap);
} while (rc < 0 && errno == EINTR);
if (rc < 0) {
	perror("VIDIOC_QUERYCAP");
	close(fd);
	return 1;
}
~~~

EINTR 时重新发同一个查询。其他错误先报告命令名，再关闭已经拿到的 fd。成功才使用 cap。

板端等价的只读查询是 `adb shell 'v4l2-ctl -d /dev/video23 -D --get-fmt-video'`，先用 `--list-devices` 重定位 mainpath。历史节点是 **Video Capture Multiplanar，NV12，一个 V4L2 memory plane**。这里一个 memory plane 可连续存 Y 区和交错 UV 区。MPLANE 的应用仍要给 QUERYBUF/QBUF/DQBUF 填 `v4l2_plane[]`，从协商结果读 plane 数量、`length/bytesused/data_offset`；不能按“Y 和 UV 两种成分”硬填两个独立 fd。

## 12.2 把每次系统调用和内核责任配对

~~~text
应用 open → libc openat → AArch64 SVC → VFS 路径查找 → chrdev_open
 → v4l2_open → rkisp_fh_open → 本次打开的 file/fh
应用 ioctl → video_ioctl2 / V4L2 ioctl 表 → 格式、VB2 队列或 controls
已排队 + STREAMON → 驱动 start_streaming → 管线开启 → sensor s_stream
帧结束 → 驱动 / VB2 完成队列 → 唤醒 → DQBUF → 应用消费 → QBUF
~~~

<Sdk id="video-open" />

打开时建立本次会话。视频缓冲后来由生产者提交给 VB2 完成队列。

<Sdk id="done" />

| 步骤 | 传入 → 取回 | 忽略它会出现什么现象 |
| --- | --- | --- |
| QUERYCAP → G_FMT / TRY_FMT / S_FMT | 节点类型 → 支持的 I/O、实际格式、stride、sizeimage | 误选 metadata 节点、错解像素、用错队列类型 |
| REQBUFS(MMAP) | 类型、数量 → 驱动实际可提供的个数 | 数量可能比请求少。必须检查返回值和缓冲下限 |
| QUERYBUF → mmap | 每个 index 的每个 memory plane → offset/length → 用户映射 | 不可拿内核指针当 offset，不按宽×高猜映射长度 |
| QBUF → STREAMON | 交出空缓冲，再启动相同队列类型 | 驱动手里没有可写的缓冲，无法形成正常采集 |
| poll → DQBUF | 等待可读，取回 index、sequence、timestamp、flags 和 payload | 非阻塞遇 EAGAIN 继续等待；超时、ERROR 帧、信号分别处理 |
| 消费 → QBUF | 按有效范围读取，完成后归还 index | 过晚归还会耗尽池，过早归还时 DMA 可能覆盖正在读的图 |
| STREAMOFF → munmap → 释放队列 → close | 停止并回收资源，清理失败路径也按已完成的阶段逆序进行 | 重启或第二客户端可能看到 EBUSY 或旧资源仍持有 |

**为什么 open 没有自动拍照？** `rkisp_fh_open` 建立打开上下文并取得管线 PM 引用。同一节点可先查询能力，甚至直接关闭。启动采集、选择模式、把缓冲交给硬件分别有独立条件。`imx415_open` 属于 sensor subdev 的另一接口，不能从名字推断 `open("/dev/video23")` 直接调了它。[V4L2 MMAP 的用户态调用顺序](https://docs.kernel.org/6.1/userspace-api/media/v4l/mmap.html)

## 12.3 可重复的一帧实验与已经留下的证据

以下是**到这节再做**的主动实验。先核实输出路径未被业务占用并保留 3A。若占用，记录持有者后停在只读步骤。在板端有 `mktemp`、`timeout`、`v4l2-ctl` 且 mainpath 仍为 video23 的前提下，从 WSL 执行。使用新的临时目录以排除旧文件被误认为新帧。

~~~bash
adb shell 'v4l2-ctl -d /dev/video23 --get-fmt-video'
adb shell 'set -e; d=$(mktemp -d /tmp/frame.XXXXXX); echo "$d"; timeout -s INT -k 3 15 v4l2-ctl -d /dev/video23 --stream-mmap=3 --stream-skip=30 --stream-count=1 --stream-poll --stream-to="$d/one.nv12" --verbose; wc -c "$d/one.nv12"'
~~~

可以先离线看已有图和日志。若 WSL 有 ffplay，`ffplay -f rawvideo -pixel_format nv12 -video_size 3840x2160 output/camera-check/frame.nv12` 可预览；已有 `output/camera-check/preview.png` 也可直接打开。此命令假设紧排 stride 3840；颜色精确验证还需量化范围、矩阵和显示链。

历史实验中 buffer index 轮转 0、1、2，而 sequence 为 0 到 30；前 30 帧跳过，保存第 31 帧的 12,441,600 字节。首末单调 EOF 时间戳相差约一秒，`(31−1)/Δt ≈ 30 fps`。这证明一次短采集和可解释的帧布局。长时间稳定、首帧延迟和多路并发需要各自的实验。

想把表格变成自己的程序，接着读 [实作：编译完整的单帧客户端](capture-client.md)。这个程序直接操作 MPLANE API、映射驱动实际返回的长度，并在每一条失败路径释放已经取得的资源。

**本节复盘**　index 从 2 回到 0 是丢帧吗？index 是复用的槽位号。查 sequence、时间戳类型、ERROR 和驱动统计分析连续性。GStreamer 管线把用户态的格式协商、缓冲和线程连接起来。[GStreamer](../06-相机应用与分流/gstreamer.md)
