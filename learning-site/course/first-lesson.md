# 03　fd、系统调用与字符设备

应用拿到的 fd 对应哪个对象？内核又怎样识别一个字符设备？

第一次接触函数指针，可以先用两支温度计跑通 C 里的间接调用，再回来跟系统调用入口。[从函数指针到 file_operations](function-pointers.md)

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

## 从 AArch64 的 SVC 读到函数指针

先认识 C 的四种写法。`struct file` 是一类对象的结构定义，`struct file *filp` 是指向某个实例的指针，`filp->f_op` 取出其中的操作表指针，`filp->f_op->open(inode, filp)` 执行表里登记的函数。沿数据从左向右读。这种“框架保留统一签名，由驱动填实现”的结构还会出现在 I2C adapter 的 `master_xfer`、sensor 的 `s_stream`、VB2 的 `start_streaming`。

~~~text
用户程序（EL0） → libc 按 ABI 放置系统调用号与参数 → svc #0
 → 异常向量保存寄存器 → el0t_64_sync_handler 检查 ESR → el0_svc
 → do_el0_svc 按系统调用号分派 → openat → do_sys_openat2
 → 路径解析 / 打开 file → chrdev_open 切换 fops → 驱动 open
 → 成功后 fd_install 把 file 放进 fd 表 → 返回 EL0 得到整数 fd
~~~

ARM64 常规 syscall ABI 用 x8 传号、x0–x5 传参数、x0 取结果。用户态无法直接跳进一个内核函数并保留相同权限，SVC 是同步异常。内核保存现场后执行请求，最终恢复到原来的用户线程。这里用板子的 AArch64 源码讲解；在 x86 WSL 运行的 Python 实验只验证 fd 语义。

<Sdk id="char-open" />

本 SDK 的 `chrdev_open` 中有这样的顺序（省略锁与错误清理）。

~~~c
fops = fops_get(p->ops);
replace_fops(filp, fops);
if (filp->f_op->open)
        ret = filp->f_op->open(inode, filp);
~~~

`p` 是根据 inode 的设备号找到或已缓存的 `struct cdev`。先获得操作表引用，再替换当前 file 上的表，若驱动实现了 open 才继续调用。不存在设备号映射可能返回 ENXIO；路径不存在则更早就会得到 ENOENT。对视频节点，下一层是 `v4l2_open` 按视频设备再次分派；对本书的 misc 设备，下一层是 `misc_open`。两者共享 VFS 的基本入口。

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'el0t_64_sync_handler|static void noinstr el0_svc' arch/arm64/kernel/entry-common.c
rg -n 'do_sys_openat2|fd_install' fs/open.c
rg -n 'replace_fops|kobj_lookup' fs/char_dev.c
~~~

**动手画一张表。** 两次独立 open 各建一份 file；一次 dup 则多一个 fd 指向原 file。设备号对应驱动注册的设备，fd 的数值只在当前进程表里有意义；`close(3)` 后下次 open 可能复用 3。用一个可编译的字符驱动就能检验每次 open 的私有状态。[写一个字符驱动](char-driver.md)

## 同样在等数据，为什么返回值会不同

在 WSL 运行下面的对照。先让 pipe 保持空且写端仍然打开，再只改变写端的生命周期。然后关闭读端，尝试用同一个数值读取。最后用临时目录构造一个确定不存在的路径。

~~~bash
python3 - <<'PY'
import errno
import os
import tempfile

def show(label, operation):
    try:
        print(label, repr(operation()))
    except OSError as exc:
        print(label, errno.errorcode[exc.errno])

r, w = os.pipe2(os.O_NONBLOCK)
try:
    show("写端仍打开", lambda: os.read(r, 8))
    os.close(w)
    w = None
    show("写端已关闭", lambda: os.read(r, 8))
finally:
    if w is not None:
        os.close(w)
    os.close(r)

show("读端也关闭", lambda: os.read(r, 8))
with tempfile.TemporaryDirectory() as tmp:
    show("路径不存在", lambda: os.open(os.path.join(tmp, "missing"), os.O_RDONLY))
PY
~~~

| 实测输出 | 调用走到了哪里 | 下一项检查 |
| --- | --- | --- |
| `写端仍打开 EAGAIN` | fd 有效，pipe 仍有生产者，当前无数据 | 等待可读，再重试读取 |
| `写端已关闭 b''` | fd 有效，最后一个写端已关闭，缓冲也已读空 | 按 EOF 结束 |
| `读端也关闭 EBADF` | `ksys_read` 无法从当前 fd 表取得可用的打开文件 | 查清哪个路径关闭了它 |
| `路径不存在 ENOENT` | `open` 的路径解析失败 | 核对节点路径及目录，驱动回调尚未发生 |

<Sdk id="read-fd-lookup" />
<Sdk id="open-install-fd" />

沿 `ksys_read` 从 `fdget_pos` 读到 `vfs_read`，可以看出错误在哪里产生。内核函数通常返回负的错误码。C 库将系统调用错误转成 `-1` 并设置 `errno`，Python 则把它转换为 `OSError`。成功返回的零字节要按接口和请求长度解释。这个实验请求 8 字节，第二行的零字节来自 pipe 的结束条件。

打开相机时同样要同时记录**操作名和错误码**。例如 `open` 的 `ENOENT` 应先查视频节点。`VIDIOC_DQBUF` 的 `EAGAIN` 往往表示非阻塞模式下还没有能取走的完成缓冲，仍需核对队列状态。它与 pipe 的暂时无数据现象相似，但条件由 VB2 定义。[从 open 到 VB2 取帧](capture.md)

## 复盘

试着解释同一设备号为什么能对应两个 fd。加问一句，打开视频节点后，应用还需要哪些步骤才有机会取到帧。后面用 V4L2 的 STREAMON 与 DQBUF 验证。
