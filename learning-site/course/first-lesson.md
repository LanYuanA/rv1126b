# 从应用的一次读取追到内核里的打开文件

接下来要写的便笺字符驱动有一个约定：每次打开产生独立的便笺，同一次打开可以分几次读完。先站在应用一侧试用 Linux 已有的接口。读完下面三节，你应当能从一行报错判断它发生在路径查找、打开设备还是读取数据阶段，并能解释两个 fd 为什么有时会争用同一个游标。

## 2.1 只收到两个字节，还要不要继续读？ {#io}

在 WSL 工作区根目录执行。假设调用者要收五个字节，为了让多次读取可见，每次最多请求两个。先猜：输入只有三个字节时，第三次 read 会报错、返回空，还是重复最后一个字节？

~~~bash
python3 - <<'PY'
import errno
import os
import tempfile

def receive(fd, wanted):
    data = bytearray()
    while len(data) < wanted:
        try:
            chunk = os.read(fd, min(2, wanted - len(data)))
        except InterruptedError:
            continue
        except BlockingIOError:
            return bytes(data), "等可读"
        print("本次收到", len(chunk))
        if not chunk:
            return bytes(data), "EOF"
        data.extend(chunk)
    return bytes(data), "已收齐"

with tempfile.TemporaryFile() as sample:
    sample.write(b"abc")
    sample.seek(0)
    print("普通文件", receive(sample.fileno(), 5))
with open("/dev/null", "rb") as empty:
    print("字符设备", receive(empty.fileno(), 5))
r, w = os.pipe2(os.O_NONBLOCK)
try:
    print("空管道", receive(r, 5))
    os.write(w, b"frame")
    print("写入后", receive(r, 5))
finally:
    os.close(w)
    os.close(r)
with tempfile.TemporaryDirectory() as tmp:
    try:
        os.open(tmp + "/missing", os.O_RDONLY)
    except OSError as exc:
        print("open", errno.errorcode[exc.errno])
PY
~~~

| 实测对象 | 读到的内容及终止条件 | 应用应怎样处理 |
| --- | --- | --- |
| 三字节普通文件 | 依次收到 2、1、0，已有数据为 `abc` | 正数只表示本次进展。即使 1 小于请求的 2，也应先保存，再按协议决定是否继续；零表示本次到达文件末尾 |
| /dev/null | 第一次就返回零字节 | 请求长度大于零，该设备的读语义就是立即结束 |
| 写端仍开着的空 pipe | 第一次读取触发 BlockingIOError；写入后依次收到 2、2、1 | 保存已有进度，等待可读事件再发起下一次读；这里写入五字节使条件成立 |
| 不存在的路径 | 在 open 得到 ENOENT | 此时没有 fd 可读。记下操作名、路径和错误码再查路径 |

`O_RDONLY` 指定访问方向，`O_NONBLOCK` 请求支持它的对象在需要等待时返回，`O_CLOEXEC` 控制成功 exec 后是否保留这个 fd。三者回答不同问题。例如读端切为非阻塞不会让它获得写权限。C 的 read 成功返回字节数，失败返回 −1，此时再查看 errno。EINTR 表示这次调用在取得数据前因信号中断；若已经返回正数，从剩余部分继续。Python 通常自动重试未被信号处理器打断的调用，上例并未人为制造 EINTR。

写普通字节流也应检查正的短写，例如请求五字节、只返回二，下一次从第三字节继续。遇到 EAGAIN 等待可写。驱动若约定一次 write 就是一条完整消息，拆成多次写会改变消息边界，必须先看接口约定。后续便笺例子规定一次成功写替换整条消息。

<Sdk id="read-fd-lookup" />

在本地 SDK 打开 `ksys_read`，看它先按 fd 查打开文件，成功才交给 `vfs_read`。无效 fd 在这里就可得到 −EBADF。复盘时试着说清：应用如果只输出“读失败”，你需要它补上哪三项？至少保留调用名、请求参数及实际返回值，失败时马上保存 errno。若在非阻塞视频节点的 DQBUF 遇到 EAGAIN，下一步检查流与队列，判断条件见[视频缓冲](capture.md)。

## 2.2 CPU 怎样从用户态进入 openat？ {#svc}

WSL 跑出了接口行为。要解释 RV1126B 上的进入方式，接下来读 SDK 的 AArch64 原生 ABI。以 `openat(AT_FDCWD, path, O_RDONLY, 0)` 为例。libc 的 open 包装也可能采用 openat。用户空间先准备调用号和参数，在执行 SVC 前，CPU 还没有查询路径。

~~~text
同一线程                               状态或数据
用户态 libc 发起请求            EL0    x8=56，x0=目录 fd，x1=路径地址，x2=标志，x3=mode
执行 svc #0 → 异常向量          EL1    进入内核，入口汇编保存通用寄存器
el0t_64_sync_handler                  读取异常原因，SVC64 分支交给 el0_svc
do_el0_svc → invoke_syscall           由保存的 x8 选择系统调用表项，处理参数
openat → do_sys_openat2               解析并打开路径，成功后安装 fd
返回路径恢复现场 → 用户态       EL0    x0 携带结果，libc 转成调用者看到的返回值
~~~

`AT_FDCWD` 指相对路径从调用者当前工作目录开始解析。路径参数是一个用户地址，进入异常时尚无对应的 inode。x8 选择哪项服务，与中断控制器上哪根外设 IRQ 置位无关；x0–x5 最多传六个参数，返回时复用 x0。内核返回负错误码时，C 库可把它转为 −1 并设置 errno。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n '__NR_openat ' "$k/include/uapi/asm-generic/unistd.h"
rg -n 'el0t_64_sync_handler|ESR_ELx_EC_SVC64' "$k/arch/arm64/kernel/entry-common.c"
rg -n 'regs->regs\[8\]|syscall_set_return_value|__invoke_syscall' "$k/arch/arm64/kernel/syscall.c"
~~~

<Sdk id="arm64-svc" />
<Sdk id="arm64-dispatch" />

对照源码解释两个数字。`svc #0` 的立即数为零，分派器实际从保存的 x8 取 56；把立即数当成调用号会追错表项。这里画的是源码允许的一次正常执行。异常级切换后仍在代表原线程办事；若路径查找需要等待 I/O，线程才可能睡眠并触发调度。进入内核与发生任务切换是两个独立事件。

## 2.3 同一路径打开两次，究竟共享什么？ {#vfs}

若只观察 fd 的整数值，很难知道哪两个读者会抢同一段数据。下面让 A、B 各打开一次普通文件，C 复制 A 的 fd。先在纸上写下 A、C、B 各读一个字节的预测，再运行。程序在临时目录中自行清理。

~~~bash
python3 - <<'PY'
import os
from pathlib import Path
from tempfile import TemporaryDirectory

with TemporaryDirectory() as tmp:
    path = Path(tmp) / "sample"
    path.write_bytes(b"frame")
    with path.open("rb", buffering=0) as a, path.open("rb", buffering=0) as b:
        with os.fdopen(os.dup(a.fileno()), "rb", buffering=0) as c:
            for name, stream in [("A", a), ("C", c), ("B", b)]:
                print(name, stream.read(1), "偏移", a.tell(), c.tell(), b.tell())
            a.close()
            print("关闭 A 后 C", c.read(1))
PY
~~~

| 操作后 | 读出 | A 与 C 的共同偏移 | B 的偏移 |
| --- | --- | --- | --- |
| A.read(1) | f | 1 | 0 |
| C.read(1) | r | 2 | 0 |
| B.read(1) | f | 2 | 1 |
| 关闭 A，再从 C 读 | a | 3，此时由 C 引用 | 1 |

`buffering=0` 避免 Python 提前读取多个字节，使表格能直接观察内核维护的偏移。进程的 fdtable 中 A 和 C 占两个槽位，指向同一份打开文件描述（内核中的 struct file）；B 有自己那份。三者通过路径引用同一个 inode。fork 后，子进程继承的 fd 也可引用父进程已经打开的 file。关闭一个槽位只丢掉相应引用，最后引用释放时才进入最终的文件释放路径。

### 把路径换成 /dev/null

~~~bash
stat -c '类型=%F 设备号(十六进制)=%t:%T inode=%i' /dev/null
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'path_openat\(|link_path_walk\(' "$k/fs/namei.c"
rg -n 'get_unused_fd_flags|do_filp_open|fd_install' "$k/fs/open.c"
~~~

本机显示字符特殊文件，设备号为 1:3。先从进程的挂载视图和起始目录解析路径。dentry 把名字与对应 inode 联系起来；若跨越挂载点还需要切换到对应挂载。最终字符设备 inode 的 i_rdev 保存主次设备号。打开期间 VFS 创建 file，字符设备核心根据设备号找到 cdev，再替换本次 file 的操作表，最后调用设备提供的 open。这里区分三个对象就够用：名字用于找到 inode，设备号用于定位驱动，fd 用于找到**本次打开**。

<Sdk id="vfs-path-open" />
<Sdk id="char-open" />
<Sdk id="open-install-fd" />

在 `do_sys_openat2` 里找到三行：`get_unused_fd_flags` 预留编号，`do_filp_open` 尝试打开，成功才 `fd_install`。失败时看它怎样归还预留的编号。于是 ENOENT 可以发生在查找路径期间，字符设备存在却没有对应 cdev 时还可能在 `chrdev_open` 得到 ENXIO。相同报错文本要结合实际系统调用和内核分支解释。

**复盘。** 同一主次设备号只能说明两次打开访问同一设备入口。驱动可在 open 中分配单次会话数据，也可让多个会话访问共享硬件。普通文件的偏移实验无法推出摄像头允许两个应用并行启动队列。下一节用本地可编译的便笺模块核对设备号、操作表与实例的真实关系。[模块与字符设备注册](char-driver.md)
