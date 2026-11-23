# 从 I2C 的一条中断线，到应用拿走一帧

传感器寄存器读完、ISP 缓冲填完、应用得到 CPU 是不同的事件。这一篇先用 I2C3 看清从硬件编号到驱动回调的路线，再换到 ISP 的帧完成路径，追踪是谁更新条件、谁被唤醒。最后用一次已有的 IMX415 出队日志，检查时间戳能回答什么。

## 3.3 GIC 怎么找到这个 I2C 控制器？ {#irq}

上篇的 SVC 来自用户程序主动执行的指令。IRQ 可以在 CPU 执行其他线程时到达。第一路 IMX415 挂在 I2C3，总线控制器完成一段传输时可以发出中断。先在 WSL 从项目根目录执行。注意在 SoC 的**控制器**节点找 interrupts。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -A7 'i2c3: i2c@' "$k/arch/arm64/boot/dts/rockchip/rv1126b.dtsi"
rg -n 'arm,gic-400' "$k/arch/arm64/boot/dts/rockchip/rv1126b.dtsi"
rg -n 'platform_get_irq|devm_request_irq' "$k/drivers/i2c/busses/i2c-rk3x.c"
~~~

本版为 `<GIC_SPI 51 IRQ_TYPE_LEVEL_HIGH>`。第一个单元说明类型是共享外设中断 SPI，第二个给出该类型内的编号，第三个描述高电平触发。GIC-400 的翻译函数对 SPI 加 32，所以控制器视角的 hwirq 是 83。irqdomain 维护从硬件编号到 Linux IRQ 描述符的映射。platform_get_irq(pdev, 0) 取设备的第一项 IRQ 资源；返回非负的 Linux IRQ 后，devm_request_irq 用它登记 rk3x_i2c_irq 和本控制器的 i2c 实例。

<Sdk id="gic-translate" />
<Sdk id="rk-i2c-irq-register" />

~~~text
控制器 REG_IPD 置位 → 中断线有效 → GIC 将请求送到目标 CPU
 → ARM64 IRQ 入口 → gic_handle_irq 取得中断 ID
 → generic_handle_domain_irq → 通用 IRQ 流程 → 已注册的 rk3x_i2c_irq
 → 驱动读取 IPD 并按传输状态处理 → 源解除，GIC 完成相应的结束处理
~~~

读源码时把最后一行拆开。GIC 应答、优先级下降及 deactivate 的具体次序取决于该 irqchip 的工作模式。外设自己的 pending 位则由驱动按寄存器语义处理。只结束 GIC 侧的处理，外设若仍把电平拉高，就可能再次进中断。查看 rk3x 的停止状态分支，找到对 REG_IPD 写入 REG_INT_STOP 和结束传输、通知等待者的动作。[I2C 控制器中断分支](i2c-irq.md)

<Sdk id="irq" />
<Sdk id="rk-i2c-irq" />

SPI 名称中的 shared 指这种外设中断可路由到 CPU。Linux 多设备共享同一 IRQ 则需要注册者协商 IRQF_SHARED、提供可区分的 dev_id，并通过设备状态判断事件是否属于自己。本例注册参数 flags 为 0。若驱动采用 request_threaded_irq，主处理函数可快速确认来源并返回 IRQ_WAKE_THREAD，把可睡眠的工作交给线程函数。

### 怎样算 IRQ 增量？

板端从同一次启动、同一负载窗口取两份快照。下列为已选好目标设备时的 WSL 只读命令，输出留在本地；当前小节只验证离线算法。

~~~bash
out=output/textbook-check/irq
mkdir -p "$out"
adb shell cat /proc/interrupts > "$out/before.txt" &&
sleep 1 && adb shell cat /proc/interrupts > "$out/after.txt"
~~~

从相同 Linux IRQ 且控制器名称、动作名称相同的两行取 CPU 列。以下给出两个 CPU 的练习数据，把数字替换成实际计数可重算。跨重启、CPU 集合发生变化或中断发生重新注册时，先重新建立基线。

~~~bash
python3 - <<'PY'
before, after = [18, 100], [21, 107]
assert len(before) == len(after)
delta = [b-a for a, b in zip(before, after)]
assert min(delta) >= 0
print("各 CPU", delta, "窗口总次数", sum(delta))
PY
~~~

本例总增量 10。一个 I2C 事务可能有多个控制器状态中断，一条 ISP IRQ 也可能带多个状态位。要判断有无漏帧还需帧序号、完成队列记录和对应时间。若全部 CPU 计数都不变，先核对是否选对设备以及窗口内是否发生了该类操作。

## 3.4 通知与条件，分别由谁保存？ {#deferred}

镜头转向 ISP。正常缓冲完成的一条源码路径如下。点开 capture.c，找到生产者怎样在锁内入链，然后找到消费者怎样在锁内取走整批链表。

~~~text
rkisp_stream_buf_done → buf_done_list → tasklet_schedule
 → rkisp_buf_done_task → 局部链表 → vb2_buffer_done
 → VB2 更新状态并入 done_list → wake_up(done_wq)
 → 出队者再查条件 → 拿走已完成的缓冲
~~~

<Sdk id="isp-done-task" />
<Sdk id="done" />
<Sdk id="vb2-wait-done" />

hardirq 处理时间紧且不能睡眠；softirq 和本例 tasklet 也不能调用可能阻塞的同步 I2C 操作。tasklet 把工作移出最先处理设备事件的路径，仍有原子上下文的约束。需要等待 I2C 的慢工作可交给普通可睡眠的 worker，但需确定停流或解绑时如何取消、等待并释放对象。用户地址复制通常放在持有正确用户上下文的系统调用路径。短链表更新可以在 IRQ 使用的自旋锁下完成。

| 同步对象 | 状态在哪里 | 先完成后等待会怎样 |
| --- | --- | --- |
| wait queue | 驱动或框架保存可检查条件，如 done_list 非空；队列组织等待者 | 读者先查条件，若已满足可直接继续。单独一次 wake_up 没有替未来读者保存数据 |
| completion | completion 对象维护完成计数和等待者 | complete 可以先发生，随后 wait_for_completion 可消耗一次完成；超时路径仍须保证对象在生产者访问时有效 |

<Sdk id="completion-signal" />

**纸上排错。** 时刻 A 队列空，消费者睡眠。B 生产者先唤醒，C 消费者被调度、查到仍为空并再次睡眠。D 生产者终于把帧挂到队列，却没有再次通知。系统可能表现为“有数据，应用还在等”。调整生产者顺序，在同步保护下先发布条件，再通知。醒来的读者每次仍须重查条件，因为其他线程可能已经取走缓冲，或停流改变了返回原因。用[卷二的 poll 竞争实验](char-driver.md#abi)可以在 WSL 看到后一个读者得到 EAGAIN。

## 3.5 一把锁能保护到什么时候？ {#locks}

在 rkisp_buf_done_task 里逐行读以下三句。第一个实参来自 stream 对象；第二个保存当前 CPU 的 IRQ 状态，解锁时恢复原状态。

~~~c
spin_lock_irqsave(&stream->vbq_lock, lock_flags);
list_replace_init(&stream->buf_done_list, &local_list);
spin_unlock_irqrestore(&stream->vbq_lock, lock_flags);
~~~

加锁前任何完成者都可能往共享链表添节点。持锁时把整条待办链移交给 local_list，原表复为空，解锁后新到的缓冲能进入下一批。消费者在锁外遍历本地链并调用 VB2；缩短临界区使下一次入队无需等整批处理。irqsave 防止本 CPU 在持锁期间又进入需要同一锁的硬中断，自旋锁本身负责与其他 CPU 互斥。进程上下文里可能长期等待的操作适合 mutex；持自旋锁期间不能再做可睡眠的等待。

**把停流安排在最坏的时刻。** 以下是检查驱动设计的交错，具体停流路径还要逐分支核对。帧完成者刚取到 buf 指针；另一个 CPU 发起停流，准备交还或释放这块缓冲。只给“已完成数量”做 atomic_inc，无法同时保证链表链接正确和指向的内存依然有效。

| 时点 | 完成路径 | 停流路径应保证什么 |
| --- | --- | --- |
| T0 | 持有一个仍归驱动管理的缓冲 | 阻止启动新的 DMA 或再次入队，记录停流状态 |
| T1 | IRQ 可能仍在执行，tasklet 可能已取出一批指针 | 确认硬件停止访问，等待或同步仍可能运行的回调。等待期间不能占着回调必须取得的锁 |
| T2 | 已处理或按错误交还缓冲 | 对仍由驱动持有的缓冲逐个归还一次。消费者引用结束后才能真正释放对象 |

锁保证的是遵守同一锁协议的临界区。离开临界区仍要使用指针，则需明确所有权移交、受保护的长期引用，或 RCU 的读取与宽限期协议。引用计数能延长对象寿命，但不会自动串行化两个写者。若 A 持队列锁等设备锁，B 持设备锁等队列锁，就形成 ABBA；排查挂死时把每个路径的加锁顺序写出来，比先换锁类型更有信息。

## 3.6 三个时间戳能否放在一根轴上？ {#clocks}

本地保留了一次原厂采集的 v4l2-ctl 日志。从 WSL 项目根目录复算。第一条取首条原始记录，既看数值，也看标志；第二条只分析同一采集会话。若没有本地历史文件，可用下方三条样本练习。

~~~bash
rg -m1 'cap dqbuf:' output/camera-check/capture.log
python3 learning-site/examples/frame_intervals.py output/camera-check/capture.log
~~~

实测首帧 ts 为 3121.485684 秒，标志 ts-monotonic、ts-src-eof。共 31 帧、序号缺口 0、观测速率 30.000 fps、间隔 P95 为 33.377 ms。相邻间隔只有 30 个，速率用 30 除以首尾时间差；P95 在这些间隔排序后按向上取整的秩取值。日志描述缓冲时间戳，同一行出现 DQBUF 并不会让这个 ts 变为应用从 ioctl 返回的时刻。V35 实现中可分别找到序号和缓冲时间戳赋值，继续往下才是驱动自己的调试计时。

<Sdk id="v35-buffer-time" />

~~~bash
python3 - <<'PY'
import sys
sys.path.insert(0, "learning-site/examples")
from frame_intervals import summarize
print(summarize(["cap dqbuf: seq: 10 ts: 12.000",
                 "cap dqbuf: seq: 11 ts: 12.040",
                 "cap dqbuf: seq: 12 ts: 12.080"]))
app_mono = [12.010, 12.050, 12.090]
app_wall = [1000.010, 999.050, 999.090]
print("应用间隔(ms)", round((app_mono[1]-app_mono[0])*1000),
      "模拟校时后的墙钟间隔(ms)", round((app_wall[1]-app_wall[0])*1000))
PY
~~~

样本给出 25 fps 和 40 ms；模拟墙钟回拨后同一对事件的墙钟差成了 −960 ms。REALTIME 可受校时影响，MONOTONIC 适合在本机同一时钟口径下算间隔，BOOTTIME 还包含挂起时间。媒体 PTS 是播放时间轴上的位置，需核对 timebase 和起点。两路都是 30 fps，只能说明节奏相近；即使一条链路始终落后十帧，间隔也完全可能相同。

内核的 jiffies 用 tick 计数，换算依赖配置 HZ，可用 msecs_to_jiffies 等接口；比较到期时间要考虑回绕。普通内核定时器适合粗粒度超时，高分辨率定时器可用 ktime 表达到期时刻及允许的松弛范围。到期后用户线程仍可能等调度。点击 hrtimer_start_range_ns 对照 time 和 delta_ns 两个参数，避免把纳秒单位误读为保证纳秒内执行。

<Sdk id="hrtimer-range" />

**复盘。** 如果要测“按下开始到首帧可用”，可以在应用内同一 MONOTONIC 时钟记录发出启动请求前和首次 DQBUF 成功返回后，两者相减；先约定是否包含打开、3A 预热和预先排队。当前历史日志缺少启动请求的应用时间，无法从上面的 31 帧反推出这个首帧指标。接下来观察缓冲如何进入进程地址空间。[页表与内存](memory.md)
