# 把一次 open 接到自己的字符驱动

这次用同一套内核构建树处理两个例子。IMX415 已由内核构建系统管理；便笺驱动只有一个 C 文件和一行 Kbuild。先判断编译产物在哪里，再追设备号，最后看驱动怎样为每个打开者保存消息。

<a id="kbuild"></a>

先验证构建产物和加载边界。[2.4 模块、内建驱动与 Kbuild](kbuild.md)

<a id="fops"></a>

设备号与回调切换见[2.5 字符设备号与 file_operations](char-fops.md)。

<a id="legacy"></a>

传统注册与编号区间见[2.6 传统 register_chrdev 注册法](register-chrdev.md)。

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

只需要一个入口时，misc 核心管理共享主设备号及动态 minor。对照下面的 misc_open，找它如何按 minor 找到 miscdevice，设置 private_data 并切换到设备的 fops。随后阅读便笺的 note_open：它重新给 private_data 赋值，此后该字段指向这一次打开的 note_file。

<Sdk id="misc-open" />

`examples/char/rvnote.c:17`

~~~c
struct note_file *note = kzalloc(sizeof(*note), GFP_KERNEL);

if (!note)
	return -ENOMEM;
mutex_init(&note->lock);
file->private_data = note;
return nonseekable_open(inode, file);
~~~

这一小段只处理一次打开。分配成功再初始化锁，并将会话挂在本次 file 上。后面的 read、write 和 release 就从同一字段找回它。

note_write 先用栈上临时区接收用户数据；超长或复制失败时直接返回，之前保存的消息仍然完整。成功才持锁更新 text、len 和 cursor。note_read 在同一把 mutex 下调用 simple_read_from_buffer 并推进 cursor。最后一个 file 引用释放时，note_release 归还这次分配的内存。另一次独立 open 可以使用同一张操作表并分配另一份数据。

隔离系统的验收表。分别打开 A、B，再由 A 复制出 C。向 A 写 frame 后先读 2 字节，应得到 fr。向 A 写 129 字节应得到 EMSGSIZE。随后用 C 读 8 字节，应得到 ame；再分别读 A 和 B，均应得到 EOF。板端执行待验。

C 的第一次读取从偏移 2 开始。若超长写入改变了旧内容或重置游标，这条断言就会失败。B 自己的便笺仍为空。如果改用两个 shell 命令分别 echo 和 cat，每个命令各自 open 一次，看到空内容恰好符合这份驱动的约定。

## 2.9 给每种操作写清用户可见的约定 {#abi}

便笺的 ABI 可以说成三条：正长度写最多 128 字节，一次成功写替换整条消息并归零游标；零长度写成功返回 0 并保留内容；读最多返回请求长度，达到消息尾返回 0。若未来决定让“没有新消息”阻塞，需要另外规定等待条件、通知方式和非阻塞错误，现有 EOF 语义会受影响。

| 需求 | 合适的接口 | 应用须检查的结果 |
| --- | --- | --- |
| 小块消息 | read/write | 实际字节数、EOF、errno |
| 格式、能力、队列操作 | ioctl 传命令及约定结构体；新 ABI 要固定字段宽度、布局和方向 | 查询操作支持情况，记录失败的命令名。V4L2 的 QUERYCAP 就是这样取得结构化能力 |
| 等待一帧准备好 | poll 让驱动登记等待队列，并报告当前的就绪位 | 就绪到实际消费间其他线程可能先取走数据；非阻塞 DQBUF 仍要处理 EAGAIN |
| 大帧缓冲 | mmap 将允许的缓冲范围映射到用户虚拟地址空间 | 检查偏移、长度、映射寿命和队列所有权；映射成功并不代表帧已填完 |

便笺例子只实现表中第一类。要在 WSL 观察后两类错误与等待，先跑[能力查询程序对 /dev/null 的 ENOTTY](../01-开发环境/build.md#elf)，再推演一次同一个非阻塞读端被两个消费者访问的顺序。管道初始为空，写入后可读，消费者 B 先取走唯一字节，随后 A 尝试读取。

本机依次看到空列表、True、单字节 x 和 EAGAIN。poll 的快照没有替任何读者预留数据。相机的 MMAP 还有一个额外边界：应用取得地址后，缓冲仍在驱动队列时不能随意改其中的像素。[视频队列与映射](../05-相机驱动实践/capture.md)

## 2.10 出错时收回哪些资源？ {#lifetime}

拿一张纸分两列：左边列设备（可被多个打开者找到），右边列会话（属于单次打开）。在便笺里，note_dev 和 note_ops 在左边，text、cursor、lock 在右边。kzalloc 失败会从 note_open 返回 −ENOMEM，还没有会话可释放；成功后由 release 接管。驱动 .owner 指定 THIS_MODULE，使打开文件持有操作表时能维持模块代码寿命。

在真实的可解绑设备中，模块代码还在也可能硬件已拔除。退出时先标记设备不可用并阻止新请求，撤销已发布接口，唤醒正在等待的读者，让其按 ABI 返回。停止并同步 IRQ、工作队列等使用者之后，才能释放这些路径引用的资源。最后一个 file 关闭前，被回调引用的对象需要有效的寿命管理。删除节点、注销 cdev、终止硬件访问、释放最后一个对象各有自己的条件。[显式 cdev 的发布和撤销](#explicit)

**验收顺序。** 在已授权且匹配的隔离内核中，先记录 uname -r、模块元数据和模块加载结果；加载后用 `cat /sys/class/misc/rvnote/dev` 与 `ls -l /dev/rvnote` 核对编号。在有节点权限的账户按 2.8 的验收表重复两次，确认互相独立。所有 fd 关闭后卸载，复查 sysfs 入口与设备节点都退出。当前保存的证据到交叉构建与离线检查；硬件解绑和并发卸载属于后续验证。

复盘时解释：如果把 note_file 直接改成全局变量，即使代码能编译，哪条用户断言会最先改变？先从“全局消息但各自游标”和“消息与游标全局共享”两种设计分别预测。下一卷从[中断](../03-Linux内核/interrupts.md)开始，解释设备事件怎样通知等待数据的线程。
