# 05　沿一帧的完成通知读中断、锁和调度

## 5.1 谁把哪个 CPU 叫进内核

应用发起系统调用时知道自己在请求服务。另一种入口是设备在处理器运行别的代码时发出中断。假设 ISP 完成向内存写一帧，它可用硬件状态位报告事件，再经过中断控制器送到 CPU。此时 CPU 正在运行的进程可能和摄像头毫无关系。先用本地源码确定该读哪一版 GIC。

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'arm,gic-400' arch/arm64/boot/dts/rockchip/rv1126b.dtsi
rg -n 'gic_handle_irq|handle_domain_irq' drivers/irqchip/irq-gic.c
rg -n 'handle_irq_event_percpu|__handle_irq_event_percpu' kernel/irq/handle.c
rg -n 'rkisp_mi_v35_isr|mi_frame_end' drivers/media/platform/rockchip/isp/capture_v35.c
~~~

板级 SoC 描述为 `arm,gic-400`。irqdomain 把控制器自己的 hwirq 映射到 Linux IRQ 描述符，通用 IRQ 层再按注册的 action 调用驱动。`/proc/interrupts` 左列数字是 Linux IRQ，不能把它直接当 DTS 的 SPI 编号。电平触发的设备通常需按硬件手册处理外设状态，使请求源撤销；GIC 对中断的应答和结束与清外设状态是不同动作。[Linux 6.1 通用 IRQ](https://docs.kernel.org/6.1/core-api/genericirq.html)

~~~text
设备置帧结束状态 → GIC → ARM64 IRQ 入口 → irqdomain → 驱动 ISR
   → 当前缓冲填写 sequence / timestamp → 提交完成 → done_list
   → 唤醒等待者 → 任务变为可运行 → 调度器选择该任务 → DQBUF 返回
~~~

<Sdk id="irq" />

## 5.2 从驱动交给 VB2 的那一刻

本 SDK 的 V35 是可供跟读的一种实现。打开 `isp/capture.c` 的 `rkisp_stream_buf_done`，查看普通完成分支如何排队、调度 tasklet。再读 `rkisp_buf_done_task` 交给 VB2。在 `drivers/media/common/videobuf2/videobuf2-core.c` 的 `vb2_buffer_done` 中按顺序找到这两行（中间有状态处理）。

~~~c
list_add_tail(&vb->done_entry, &q->done_list);
/* 省略状态更新及锁处理 */
wake_up(&q->done_wq);
~~~

先公布条件，再唤醒可能睡在条件上的进程。若只发通知却没把缓冲放入完成队列，等待者重查时仍拿不到帧。`wake_up` 也不能决定目标线程何时获得 CPU。跟读 `kernel/sched/core.c` 的 `try_to_wake_up`，找出 runnable 与真正 `sched_switch` 切入之间的界线。想回答“是谁慢”，至少分别测硬件完成、驱动完成、用户线程切入和出队。[VB2 完成队列实现](https://github.com/torvalds/linux/blob/v6.1/drivers/media/common/videobuf2/videobuf2-core.c)

## 5.3 什么时候可以睡，为什么需要两种锁

| 场景 | 约束与设计 | 相机例子 |
| --- | --- | --- |
| 硬中断 / softirq / tasklet | 不能阻塞睡眠。临界区短，按共享上下文选择自旋锁 | 挂接完成缓冲；同一把锁也由本 CPU 中断取得时，进程侧考虑 irqsave 防自锁 |
| 线程化 IRQ 的线程函数、普通 workqueue | 允许睡眠，执行时刻受调度影响，仍不能持自旋锁睡眠 | 可推迟较长处理。选择前要看硬件是否允许延后确认 |
| 系统调用、probe、进程上下文 | 可以用 mutex。若在原子上下文或已持自旋锁，约束仍然存在 | I2C 传输、copy_to_user、等待缓冲 |
| 多读者且对象可能删除 | 引用计数保护生命周期；锁保护复合状态；RCU 适用于特定读多写少路径 | 最后一个消费者释放共享缓冲之前不能交回硬件覆盖 |

`atomic_inc` 只能原子更新一个计数，不能同时保护“缓冲在链表中并由这个计数代表”的复合条件。持锁顺序相反会造成 ABBA 死锁。设计题可画两列记录 IRQ、进程各自在何处拿锁/放锁，以及持锁时调用的函数是否可能睡眠。

## 5.4 小实验与追问

~~~bash
adb shell 'cat /proc/interrupts | grep -Ei "isp|cif|csi|i2c"'
adb shell 'cat /proc/interrupts | head -12'
~~~

记录同一次启动中各 CPU 列的**差分**。没有名称匹配时查看全表及共享 IRQ。计数增加不能直接换算为帧数，一个 IRQ 可携带多个状态，也可能来自别的共享源。无流时计数不动是合理对照。

**复盘**　应用间隔偶尔 60 ms，就能证明丢了 sensor 帧吗？先看序号是否断、记录的是 EOF 时间还是用户实际运行时间、有没有多个完成缓冲积压。先做[用 pipe 观察等待与调度](process.md)，再分析这些缓冲占用哪一类内存。[页表、分配器与 DMA](memory.md)
