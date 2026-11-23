# 05 实作　从 poll 和 pipe 学习进程、睡眠与调度延迟

## 同一个文件接口，怎样等待异步生产者

在 WSL 运行。父进程只等可读事件，子进程延后写一个字节。`fork` 复制 fd 表，共享底层 pipe 对象；关闭两边不用的端点，才能在最后一个 writer 退出时识别 EOF。

~~~python
import os, select, time
r, w = os.pipe()
pid = os.fork()
if pid == 0:
    os.close(r)
    time.sleep(0.05)
    os.write(w, b"F")
    os.close(w)
    os._exit(0)
os.close(w)
try:
    p = select.poll()
    p.register(r, select.POLLIN)
    start = time.monotonic_ns()
    events = p.poll(2000)
    assert events
    print(os.read(r, 1), "等待毫秒", (time.monotonic_ns()-start)/1e6)
    print("全部写端关闭后的读取", os.read(r, 1))
finally:
    os.close(r)
    os.waitpid(pid, 0)
~~~

子进程的 `sleep` 让出 CPU，唤醒后进入可运行状态。父进程在等待期间可以被切走，时间差包括定时唤醒、调度、写 pipe、唤醒读者、父进程切入。单次输出无法量出调度器独有的成本。若父进程保留自己的写端，第二次 read 可能一直等不到 EOF。这是 fd 泄漏改变控制流的一个小例子。

## 沿源码找到“检查—登记—再检查”

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'pipe_poll|poll_wait|wake_up_interruptible_sync_poll' fs/pipe.c
rg -n 'do_sys_poll|do_poll|poll_schedule_timeout' fs/select.c
rg -n 'try_to_wake_up|__schedule\(' kernel/sched/core.c | head -20
~~~

poll 把多个 fd 的等待队列与一次系统调用联系起来。驱动 poll 回调向框架登记等待者，并返回此刻可读/可写的 mask。内核在必要时睡眠，醒来重新检查；可能同时出现 POLLIN 和 POLLHUP，所以要先取完剩余数据。相机的完成队列也允许等待事件，producer、可读条件和 EOF 规则则与 pipe 不同。

## 任务状态、调度类和优先级反转

<Sdk id="scheduler-wakeup" />

task_struct 描述调度实体等状态，进程中的多个线程各自可调度，通常共享地址空间和文件表。睡眠线程未占用执行槽；变为 runnable 后仍需在合适 CPU 的 runqueue 上等待。在这版 6.1 源码看 `kernel/sched/fair.c` 的 `update_curr`、`pick_next_task_fair`，理解普通调度实体的虚拟运行时间和权重。实时类还有不同策略，盲目提高采集线程优先级可能饿死写盘或其他服务。

一个高优先级取帧线程等低优先级线程持有的锁，而中优先级线程持续抢占锁持有者，是优先级反转。先缩短临界区、把耗时 I/O 移出锁；需要优先级继承时核对所用锁是否提供它。判断一次延迟可对齐 `sched_wakeup` 和真正切入的 `sched_switch`，同时记录 CPU 迁移与当时竞争者。超时、调度延迟、设备未完成分别可由不同实验证据支持。

**追问**　spin 忙等能缩短帧延迟吗？要看预计等待时长、上下文、CPU 数和竞争。为等一帧忙转约 33 ms 会占用应该留给处理线程的 CPU。能用事件通知时先测事件链，再决定优化。接下来解释线程各自看到的虚拟地址。[页表与 DMA](memory.md)

## 把超时、就绪和结束放进同一个对照

在 WSL 运行。保持同一对 pipe fd，先空等一次，再写入两个字节并关闭写端。第一次等待没有生产事件。第二次同时存在可读数据和结束标志，因此需要先读完数据。

~~~bash
python3 - <<'PY'
import os
import select
import time

r, w = os.pipe()
try:
    p = select.poll()
    p.register(r, select.POLLIN)
    start = time.monotonic_ns()
    assert p.poll(20) == []
    print("超时，毫秒", round((time.monotonic_ns() - start) / 1e6, 2))

    assert os.write(w, b"OK") == 2
    os.close(w)
    w = None
    events = dict(p.poll(0))
    mask = events[r]
    assert mask & select.POLLIN and mask & select.POLLHUP
    print("可读与挂断同时出现", os.read(r, 8))

    mask = dict(p.poll(0))[r]
    assert mask & select.POLLHUP and not mask & select.POLLIN
    assert os.read(r, 8) == b""
    print("读尽后保留挂断，读取到 EOF")
finally:
    if w is not None:
        os.close(w)
    os.close(r)
PY
~~~

超时行通常在 20 ms 左右，调度或系统负载可使返回变晚。后两行应分别打印 `b'OK'` 和 EOF。`poll(0)` 是立即查询，空的事件列表表示没有就绪 fd。`POLLIN` 与 `POLLHUP` 是可组合的位，使用相等比较会漏掉同时成立的情况。

<Sdk id="pipe-poll" />
<Sdk id="poll-loop" />

阅读 `pipe_poll` 时，先找 `poll_wait` 对读写队列的登记，再找数据与 writer 数量怎样形成 mask。到 `do_poll` 看扫描结果为空时何时等待，以及唤醒后怎样重新扫描。应用观测到的区间包含从睡眠到再次获得 CPU 的时间。要测调度等待，需要把目标线程的唤醒事件与真正切入的事件配对。

换到相机，VB2 的可完成条件包括完成列表有缓冲，也关注停止流与队列错误。读 `__vb2_wait_for_done_vb` 时圈出三步。先在阻塞前检查状态，空且非阻塞时返回 `-EAGAIN`。阻塞路径经 `wait_prepare` 做等待前准备，再等 `done_wq` 的条件。醒来后经 `wait_finish` 恢复并重新检查。若驱动使用这些回调释放和重新获取队列锁，可继续跟读驱动所填的函数。pipe 结束标志和相机停止流各有自己的判断规则。

<Sdk id="vb2-wait-done" />

**排错。** 应用报告等了 60 ms 时，先记下是 `poll` 超时、`DQBUF` 报错，还是已成功取帧但间隔拉长。若同时有缓冲完成和线程切入的时间戳，就能分别计算硬件到缓冲完成、唤醒到切入的区间。需要保证时间戳口径一致，再与帧序号对照。[中断和缓冲完成](interrupts.md)
