# 12 实作　写出自己的单帧采集客户端

## 读代码前先预测三件事

给 `/dev/null` 会在哪个调用失败？如果驱动只分到两块 buffer，程序循环几次？采到的一帧是否能在 QBUF 之后继续安全地读取？可以对照采集队列图逐项判断。这个例子刻意限定为本板参考输出使用的 **MPLANE + NV12 + 一个内存 plane**，程序从已有格式开始，避免修改当前格式。

~~~bash
(
set -eu
lab="$PWD/output/textbook-check"
mkdir -p "$lab"
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
cc="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-gcc"
gcc -std=gnu11 -Wall -Wextra -Werror learning-site/examples/one_frame.c -o "$lab/one-frame-host"
"$cc" -std=gnu11 -Wall -Wextra -Werror -static learning-site/examples/one_frame.c -o "$lab/one-frame-board"
file "$lab/one-frame-board"
)
output/textbook-check/one-frame-host /dev/null
~~~

WSL 反例预期 G_FMT 报 ENOTTY。上板前先确认节点空闲、格式匹配，且测试目录允许执行程序。然后从 WSL 运行 `adb push output/textbook-check/one-frame-board /tmp/one-frame-board`，再执行 `adb shell 'chmod 700 /tmp/one-frame-board && /tmp/one-frame-board /dev/video23'`。程序最多等一次 3 秒的 poll。成功应显示实际尺寸、槽位号、帧序号、有效字节和第一个亮度采样。只看第一个 Y 值不能判断整张图是否正常。上板行为属于待完成实作。

`examples/one_frame.c:115`

~~~c
if (call(fd, VIDIOC_DQBUF, &frame) < 0) {
	perror("DQBUF");
	goto finish;
}
if (frame.index >= mapped || (frame.flags & V4L2_BUF_FLAG_ERROR) ||
    plane.bytesused > maps[frame.index].size || plane.data_offset >= plane.bytesused) {
	fprintf(stderr, "错误帧或有效范围越界\n");
	goto finish;
}
~~~

先让驱动交还一个槽位，再用 index 检查用户侧映射。标志和长度检查都在读像素之前。

## 沿着一块缓冲自查

1. `G_FMT` 验证布局，`REQBUFS` 返回实际数量，程序按这个数分配用户侧映射表，每个索引的位置由 `QUERYBUF` 告知。
2. `descriptor` 把指向 plane 数组的指针放入 `v4l2_buffer`，ioctl 同步返回时内核填回字段。`mmap` 建立 CPU 可见映射，`QBUF` 把该槽交给设备。
3. `poll` 只是就绪提示，`DQBUF` 的返回值仍要单独检查。单次实验遇信号或 EAGAIN 按失败收尾；长期应用应在**总时间上限**内重试并区分取消。不要把每轮重试都算一次丢帧。
4. `bytesused` 包含 data_offset，程序核对下标和上界后才读首个 Y。连续采集此时应把缓冲重新 QBUF。本例取一帧就 STREAMOFF，按已映射数量逆序阶段清理、close 释放队列。
5. 若第三个 mmap 失败，为何前两个映射不会遗留？`mapped` 只统计成功的映射。若拿了缓冲但尚未 STREAMON 就出错，最终 close 同样结束该文件持有的队列。线上程序还要决定丢帧策略和热拔掉设备时怎样重建整个会话。

**验收**　能在源码中圈出用户拥有缓冲与驱动拥有缓冲的边界，并解释 ERROR 帧为何不能按正常图处理。然后用框架复用这套调用。[GStreamer](../06-相机应用与分流/gstreamer.md)
