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

task_struct 描述调度实体等状态，进程中的多个线程各自可调度，通常共享地址空间和文件表。睡眠线程未占用执行槽；变为 runnable 后仍需在合适 CPU 的 runqueue 上等待。在这版 6.1 源码看 `kernel/sched/fair.c` 的 `update_curr`、`pick_next_task_fair`，理解普通调度实体的虚拟运行时间和权重。实时类还有不同策略，盲目提高采集线程优先级可能饿死写盘或其他服务。

一个高优先级取帧线程等低优先级线程持有的锁，而中优先级线程持续抢占锁持有者，是优先级反转。先缩短临界区、把耗时 I/O 移出锁；需要优先级继承时核对所用锁是否提供它。判断一次延迟可对齐 `sched_wakeup` 和真正切入的 `sched_switch`，同时记录 CPU 迁移与当时竞争者。超时、调度延迟、设备未完成分别可由不同实验证据支持。

**追问**　spin 忙等能缩短帧延迟吗？要看预计等待时长、上下文、CPU 数和竞争。为等一帧忙转约 33 ms 会占用应该留给处理线程的 CPU。能用事件通知时先测事件链，再决定优化。接下来解释线程各自看到的虚拟地址。[页表与 DMA](memory.md)
