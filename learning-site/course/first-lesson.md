# 第一课 · fd 与字符设备

这课要回答两个问题。应用拿到的 fd 对应什么，内核如何认出一个字符设备。

## 在 WSL 做一个可复现的小实验

```bash
python3 - <<'PY'
import os
import stat

node = "/dev/null"
info = os.stat(node)
print("字符设备:", stat.S_ISCHR(info.st_mode))
print("设备号:", os.major(info.st_rdev), os.minor(info.st_rdev))

fd1 = os.open(node, os.O_RDONLY)
try:
    fd2 = os.open(node, os.O_RDONLY)
    try:
        print("两个 fd 不同:", fd1 != fd2)
        print("读到字节数:", len(os.read(fd1, 8)))
    finally:
        os.close(fd2)
finally:
    os.close(fd1)
PY
```

预期 `字符设备` 和 `两个 fd 不同` 都为 True，读取返回 0 字节。设备号在本地输出中查看。这个实验用 `/dev/null` 观察 Linux 字符设备的基本接口，对应板子的查询可在普通 ADB 在线时执行 `adb shell 'ls -l /dev/video23; cat /sys/class/video4linux/video23/name'`。换过固件时先用 `v4l2-ctl --list-devices` 查当前节点编号。

## 跟读内核

fd 是进程打开文件表里的索引。路径解析得到的字符设备 inode 持有设备号，字符设备核心按设备号找到注册的操作表，再调用驱动定义的 open。两个 fd 可以指向同一设备，驱动仍可能共享底层资源。

- 在 RV1126B 本地内核查看 `fs/open.c` 的 `do_sys_openat2`，追到 `fd_install`。在 `fs/char_dev.c` 的 `chrdev_open` 看设备号如何切换文件操作表。 [Linux 6.1 字符设备源码](https://github.com/torvalds/linux/blob/v6.1/fs/char_dev.c)
- 到 `drivers/media/v4l2-core/v4l2-dev.c` 找 `v4l2_open`，再对照本地 `drivers/media/platform/rockchip/isp/capture.c` 的 `rkisp_fh_open`。 [Linux 6.1 V4L2 源码](https://github.com/torvalds/linux/blob/v6.1/drivers/media/v4l2-core/v4l2-dev.c)

## 复盘

试着解释同一设备号为什么能对应两个 fd。加问一句，打开视频节点后，应用还需要哪些步骤才有机会取到帧。后面用 V4L2 的 STREAMON 与 DQBUF 验证。
