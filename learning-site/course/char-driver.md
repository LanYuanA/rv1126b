# 把一次 open 接到自己的字符驱动

这次用同一套内核构建树处理两个例子。IMX415 已由内核构建系统管理；便笺驱动只有一个 C 文件和一行 Kbuild。先判断编译产物在哪里，再追设备号，最后看驱动怎样为每个打开者保存消息。

## 2.4 有源码却找不到同名模块 {#kbuild}

从 WSL 项目根目录执行。先问“这次构建选了哪一项”，再去找文件。tristate 配置取 y 时对象进入内建链接，取 m 时由模块链接产生 .ko，未选择时相应对象不会由这条规则加入。

~~~bash
sdk=atk_dlrv1126b_linux6.1_sdk
base="$sdk/output/kernel-baseline/normal"
rg 'CONFIG_VIDEO_IMX415=' "$base/.config"
rg 'CONFIG_VIDEO_IMX415' "$sdk/kernel-6.1/drivers/media/i2c/Makefile"
rg '/imx415\.ko$' "$base/modules.builtin"
rg -w 'imx415_probe' "$base/System.map"
cat learning-site/examples/char/Kbuild
~~~

本地基线选择 y。Makefile 的 obj-$(CONFIG_VIDEO_IMX415) 在本次展开为 obj-y。内建索引里的 .ko 后缀是模块名称的索引形式，看到这一行就知道为什么文件系统里可以找不到独立 imx415.ko。System.map 再提供最终链接有 probe 符号的证据。反过来，lsmod 只列已加载模块，无法枚举内建驱动。

<Sdk id="imx415-kconfig" />
<Sdk id="imx415-kbuild" />

### 用同一份配置编译独立模块


先完成基线内核构建，确认 `normal/Module.symvers` 存在。在仓库根目录执行。`M=` 告诉 Kbuild 外部模块所在目录，`Kbuild` 中唯一一行是 `obj-m := rvnote.o`。

~~~bash
(
set -eu
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
lab="$PWD/output/textbook-check/char"
cross="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"
mkdir -p "$lab"
cp learning-site/examples/char/{rvnote.c,Kbuild} "$lab/"
test -f "$sdk/output/kernel-baseline/normal/Module.symvers"
make -C "$sdk/kernel-6.1" O="$sdk/output/kernel-baseline/normal" M="$lab" ARCH=arm64 CROSS_COMPILE="$cross" modules
file "$lab/rvnote.ko"
)
~~~


在 WSL 仓库根目录执行。交叉工具链中的 `readelf` 可以直接读取上一节生成的 `.ko`，包括模块元数据和需要内核提供的符号。

~~~bash
(
set -euo pipefail
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
base="$sdk/output/kernel-baseline/normal"
tool="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-readelf"
mod=output/textbook-check/char/rvnote.ko
cat "$base/include/config/kernel.release"
"$tool" -p .modinfo "$mod" | rg 'vermagic=|name='
"$tool" -Ws "$mod" | rg 'UND.*misc_(register|deregister)'
rg '[[:space:]]misc_(register|deregister)[[:space:]]' "$base/Module.symvers"
)
~~~

`kernel.release` 给出构建树的发布字符串。`scripts/mod/modpost.c` 生成的模块元数据引用 `VERMAGIC_STRING`，其中包含发布字符串和若干构建特征。`misc_register`、`misc_deregister` 在模块的符号表中是 `UND`，表示由内核解析。`Module.symvers` 中可查到相应导出记录。当启用 `CONFIG_MODVERSIONS` 时，还要核对符号版本。即使实际板端的 `uname -r` 与构建树相同，也只完成了发布字符串这一项核对。

<Sdk id="module-vermagic" />
<Sdk id="modpost-vermagic" />

本次交叉构建得到 `vermagic=6.1.141 SMP mod_unload aarch64`，两条 `misc_*` 符号都能在 `Module.symvers` 中找到。目标板能否加载仍待在匹配的实验内核上验证。

**复盘。** 一个 .ko 成功生成、能解析到符号、能在当前机器加载，是三个阶段。用文件类型判断 CPU 架构，用 vermagic、导出符号及配置检查 ABI，再由目标内核验证实际加载策略。在卷一看到的 HOSTCC 错误则发生在构建主机阶段。

## 2.5 VFS 如何把设备号换成操作表 {#fops}

把设备号写成 major:minor。例如 WSL 的 /dev/null 是 1:3。查一下不同进程怎样描述同一节点，再看 /sys 的设备视图。下面只做查询。

~~~bash
stat -Lc '名字=%n major:minor(十六进制)=%t:%T' /dev/null /dev/zero
cat /sys/class/mem/null/dev /sys/class/mem/zero/dev
~~~

本机这两个 minor 分别为 3 和 5，共用 major 1。进程 open 后得到的整数可能也是 3，两个 3 的范围完全不同：minor 用于辨别设备，fd 只索引当前进程的打开文件表。在 SDK 的 chrdev_open 中，inode 已缓存 i_cdev 时可直接使用，否则用 i_rdev 查 cdev_map；成功才进入下列操作。

~~~c
fops = fops_get(p->ops);
~~~

<Sdk id="char-open" />

沿下一行的错误检查读到 replace_fops，再找 filp->f_op->open。注册时提供的表在这里连接到本次打开的 file。以后 read(fd, buf, 8) 找到这份 file，将用户地址和请求长度交给对应读取路径。读回调返回实际交付长度。对于需要把内核数据写进用户缓冲的实现，__user 标注指针所属地址空间；普通进程上下文可用 copy_to_user 处理用户地址与缺页，必须按接口处理未复制的字节。/dev/null 的 read 直接返回零，不需要触碰用户缓冲。

**画图核对。** 开两次 /dev/null，画两个 fd 和两份 file，共用一张只读表。再把一个打开复制一次，新增的箭头该指向哪个 file？答案可用[偏移实验](first-lesson.md#vfs)核对。

## 2.6 传统 register_chrdev 到底代办了什么？ {#legacy}

同为主设备号 1，为什么读 null 立即结束，而读 zero 能读到指定数量的零？先用相同的长度试一次，再追驱动内部的第二次分派。

~~~bash
python3 - <<'PYTEST'
for name in ("/dev/null", "/dev/zero"):
    with open(name, "rb", buffering=0) as stream:
        print(name, repr(stream.read(3)))
PYTEST
~~~

<Sdk id="mem-chr-init" />
<Sdk id="mem-minor" />
<Sdk id="register-chr-wrapper" />

本版 register_chrdev 包装 __register_chrdev(major, 0, 256, name, fops)，占用一段连续 minor 并登记内部 cdev。major 传 0 请求动态分配，成功返回主设备号；传固定 major，成功返回 0。比较 mem.c 的三步：

1. chr_dev_init 用固定 MEM_MAJOR 登记 memory_fops。此时已经建立设备号与回调的关系。
2. class_create 建立 mem 类，循环调用 device_create 发布命名实例和 dev_t。在挂有 devtmpfs 的系统，设备模型可据此生成节点。节点是否在进程的 /dev 下可见还取决于挂载与权限。
3. 打开时 memory_open 从 inode 提取 minor，检查 devlist 项是否存在，再将对应 fops 装入 file。下标 3 的 null 返回空；下标 5 的 zero 在本次读返回三个零字节。越界或该项没有 fops 可在这一层返回 ENXIO。

| 新写一个可卸载驱动时的失败位置 | 已拥有资源 | 应对 |
| --- | --- | --- |
| register_chrdev 返回负数 | 没有成功登记 | 直接返回错误，保留冲突的主设备号和日志 |
| 已登记，class_create 失败 | 设备号和 cdev | unregister_chrdev，动态 major 要使用实际分配值 |
| 第 N 次 device_create 失败 | 前 N−1 个实例、class、登记 | 依次撤下已发布实例，销毁 class，注销登记，并按引用释放对象 |

表中给出新驱动的回退设计。SDK 的内建 mem 初始化对个别错误仅打印或继续，阅读时要把每行实际分支与自己需要的寿命管理分开。手工创建一个相同设备号的节点只能提供名字；没有有效注册仍可能在 open 时得到 ENXIO。

## 2.7 显式 cdev 给两个实例分别编号 {#explicit}

换一个需求：系统可以插入两只采样设备，拔掉 B 后 A 应继续工作。如果所有状态都藏在主设备号的同一张静态表里，谁保存独立实例和它的寿命？本版 IIO 提供了可跟读的写法。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'alloc_chrdev_region|cdev_init\(|cdev_device_(add|del)|unregister_chrdev_region' "$k/drivers/iio/industrialio-core.c"
rg -n -A22 '^int cdev_device_add\(' "$k/fs/char_dev.c"
~~~

<Sdk id="iio-cdev" />
<Sdk id="cdev-publish" />

先分配设备号范围；为 A 和 B 各准备一个 device、一个 cdev 和一个 dev_t（同 major，不同 minor）。IIO 根据实例支持的缓冲或事件选择 fops，初始化私有状态后才发布。cdev_device_add 先 cdev_add，后 device_add；若第二步失败，helper 内部会 cdev_del。调用者不应再为这次失败重复删除 cdev。独立管理 class 的驱动还须在所有实例退出后统一销毁类。

**纸上故障实验。** 假设 A 已成功，B 的 device_add 失败。B 的 cdev 映射会撤销，但发布窗口中可能已经有人取得引用；要把 B 标为不可服务并按引用释放。策略若允许 A 单独存在，可保留 A 和公用编号范围。若整体初始化要求两个都成功，则再走 A 的正常撤销路径，最后释放公共资源。两种策略的差别来自产品约定，撤销表必须对应实际成功过的步骤。

## 2.8 miscdevice 与每次打开的便笺 {#misc}

只需要一个入口时，misc 核心管理共享主设备号及动态 minor。点击 misc_open，找它如何按 minor 找到 miscdevice，设置 private_data 并切换到设备的 fops。随后阅读便笺的 note_open：它重新给 private_data 赋值，此后该字段指向这一次打开的 note_file。

<Sdk id="misc-open" />

<<< ../examples/char/rvnote.c

note_write 先用栈上临时区接收用户数据；超长或复制失败时直接返回，之前保存的消息仍然完整。成功才持锁更新 text、len 和 cursor。note_read 在同一把 mutex 下调用 simple_read_from_buffer 并推进 cursor。最后一个 file 引用释放时，note_release 归还这次分配的内存。另一次独立 open 可以使用同一张操作表并分配另一份数据。

下面是匹配且已加载模块的隔离系统用例。先在 WSL 完成 2.4 的编译；板端加载需满足运行版本、导出符号和加载策略。此处给出预期断言，板端执行待验。

~~~python
import errno
import os

with open("/dev/rvnote", "r+b", buffering=0) as a:
    with open("/dev/rvnote", "r+b", buffering=0) as b:
        with os.fdopen(os.dup(a.fileno()), "rb", buffering=0) as c:
            assert a.write(b"frame") == 5
            assert a.read(2) == b"fr"
            try:
                a.write(b"x" * 129)
            except OSError as exc:
                assert exc.errno == errno.EMSGSIZE
            else:
                raise AssertionError("超长写入应失败")
            assert c.read(8) == b"ame"
            assert a.read(1) == b.read(1) == b""
~~~

C 的第一次读取从偏移 2 开始。若超长写入改变了旧内容或重置游标，这条断言就会失败。B 自己的便笺仍为空。如果改用两个 shell 命令分别 echo 和 cat，每个命令各自 open 一次，看到空内容恰好符合这份驱动的约定。

## 2.9 给每种操作写清用户可见的约定 {#abi}

便笺的 ABI 可以说成三条：正长度写最多 128 字节，一次成功写替换整条消息并归零游标；零长度写成功返回 0 并保留内容；读最多返回请求长度，达到消息尾返回 0。若未来决定让“没有新消息”阻塞，需要另外规定等待条件、通知方式和非阻塞错误，现有 EOF 语义会受影响。

| 需求 | 合适的接口 | 应用须检查的结果 |
| --- | --- | --- |
| 小块消息 | read/write | 实际字节数、EOF、errno |
| 格式、能力、队列操作 | ioctl 传命令及约定结构体；新 ABI 要固定字段宽度、布局和方向 | 查询操作支持情况，记录失败的命令名。V4L2 的 QUERYCAP 就是这样取得结构化能力 |
| 等待一帧准备好 | poll 让驱动登记等待队列，并报告当前的就绪位 | 就绪到实际消费间其他线程可能先取走数据；非阻塞 DQBUF 仍要处理 EAGAIN |
| 大帧缓冲 | mmap 将允许的缓冲范围映射到用户虚拟地址空间 | 检查偏移、长度、映射寿命和队列所有权；映射成功并不代表帧已填完 |

便笺例子只实现表中第一类。要在 WSL 观察后两类错误与等待，先跑[能力查询程序对 /dev/null 的 ENOTTY](build.md#elf)，再做下面的就绪实验。两个消费者用同一个非阻塞读端，按顺序模拟竞争。

~~~bash
python3 - <<'PYTEST'
import errno
import os
import select
r, w = os.pipe2(os.O_NONBLOCK)
try:
    poller = select.poll()
    poller.register(r, select.POLLIN)
    print("空", poller.poll(0))
    os.write(w, b"x")
    print("可读", bool(poller.poll(0)))
    print("另一读者先取", os.read(r, 1))
    try:
        os.read(r, 1)
    except BlockingIOError as exc:
        print("原读者", errno.errorcode[exc.errno])
finally:
    os.close(r)
    os.close(w)
PYTEST
~~~

本机依次看到空列表、True、单字节 x 和 EAGAIN。poll 的快照没有替任何读者预留数据。相机的 MMAP 还有一个额外边界：应用取得地址后，缓冲仍在驱动队列时不能随意改其中的像素。[视频队列与映射](capture.md)

## 2.10 出错时收回哪些资源？ {#lifetime}

拿一张纸分两列：左边列设备（可被多个打开者找到），右边列会话（属于单次打开）。在便笺里，note_dev 和 note_ops 在左边，text、cursor、lock 在右边。kzalloc 失败会从 note_open 返回 −ENOMEM，还没有会话可释放；成功后由 release 接管。驱动 .owner 指定 THIS_MODULE，使打开文件持有操作表时能维持模块代码寿命。

在真实的可解绑设备中，模块代码还在也可能硬件已拔除。退出时先标记设备不可用并阻止新请求，撤销已发布接口，唤醒正在等待的读者，让其按 ABI 返回。停止并同步 IRQ、工作队列等使用者之后，才能释放这些路径引用的资源。最后一个 file 关闭前，被回调引用的对象需要有效的寿命管理。删除节点、注销 cdev、终止硬件访问、释放最后一个对象各有自己的条件。[显式 cdev 的发布和撤销](#explicit)

**验收顺序。** 在已授权且匹配的隔离内核中，先记录 uname -r、模块元数据和模块加载结果；加载后用 `cat /sys/class/misc/rvnote/dev` 与 `ls -l /dev/rvnote` 核对编号。在有节点权限的账户运行 2.8 的断言两次，确认互相独立。所有 fd 关闭后卸载，复查 sysfs 入口与设备节点都退出。当前保存的证据到交叉构建与离线检查；硬件解绑和并发卸载属于后续验证。

复盘时解释：如果把 note_file 直接改成全局变量，即使代码能编译，哪条用户断言会最先改变？先从“全局消息但各自游标”和“消息与游标全局共享”两种设计分别预测。下一卷从[中断](interrupts.md)开始，解释设备事件怎样通知等待数据的线程。
