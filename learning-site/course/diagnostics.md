# 17　有症状时怎样选调试工具

## 17.1 从 vblank 警告开始，保留推理过程

本项目已经遇到一个很好的面试案例：默认固件能取到图，日志同时出现 `vblank need >= 1000us ... cur 859 us`。先在 WSL 找决定打印日志的表达式，再问哪些上游值参与计算。

~~~bash
rg -n -B9 -A3 'vblank need >=' atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/cif/capture.c
rg -n 'vblank need|cap dqbuf:' output/camera-check/{dmesg-after,capture}.log | head -12
python3 learning-site/examples/frame_intervals.py output/camera-check/capture.log
~~~

<Sdk id="vblank" />

源码先求一行时长 tline，乘传感器垂直消隐行数，再除以 1000 转成微秒，计算值低于 1000 才告警。它描述 online ISP 路径所关注的消隐时间预算。第一次短采集有 31 次出队、保存一帧，因此可以排除“警告必然导致当次完全不出图”。仍待证实的是行时长来源、实际工作路径、是否在更长时间及不同负载下出现帧错。不要把增加 vblank 当作无副作用的修复：它可能改变帧周期或曝光上限，还会影响 3A。下一次测量计划先只读记录 mode、帧周期和两项计算输入，再提出单一可回退变量。

## 17.2 先离线分析一份已有日志

<<< ../examples/frame_intervals.py

`cap dqbuf` 对应完成的采集缓冲。代码按相邻 EOF 时间算间隔，每一段的两端来自**同一采集、同一时钟**。n 个样本只有 n−1 个间隔，P95 取排序后的 nearest-rank。sequence 跳号写成“缺口”，成因仍可能是上游掉帧、驱动策略或日志缺行。日志的 buf 时间没有给出应用实际执行 ioctl 返回的准确时刻，不能由此算调度延迟。

没有私有采集日志时可从零复现算法。以下数据专为讲解人工构造。

~~~bash
d=$(mktemp -d)
cat > "$d/example.log" <<'LOG'
cap dqbuf: 0 seq: 10 bytesused: 10 ts: 1.000000
cap dqbuf: 1 seq: 11 bytesused: 10 ts: 1.033000
cap dqbuf: 2 seq: 13 bytesused: 10 ts: 1.100000
LOG
python3 learning-site/examples/frame_intervals.py "$d/example.log"
~~~

预期三帧、一个序号缺口、观测速率 20 fps、间隔 P95 为 67 ms。样本太少，只有验证算法意义。扩大窗口时同时保留首尾、间隔分布、重复次数、温度、负载与采集开销。

用原厂短采集日志实际重算，结果为 `观测帧=31 序号缺口=0 观测速率=30.000 fps 间隔P95=33.377 ms`。用两条相邻记录只能检查一段间隔，用这个约一秒的窗口也无法描述长时间运行的尾延迟。

## 17.3 工具各自回答什么问题

| 问题 | 首选证据 | 容易漏掉什么 |
| --- | --- | --- |
| 程序在哪个系统调用失败 | errno、strace 只跟 openat/ioctl/poll，结合驱动日志 | strace 有扰动，且看不到硬件内部传输 |
| 谁占 CPU，等待在哪里 | `/proc/stat` 差分、线程状态、perf stat/record（可用时） | 采样热点解释 CPU 时间，阻塞线程可能很少被采到 |
| IRQ 与采集线程切入相隔多久 | irq、sched tracepoints，VB2 或驱动完成时间戳 | 先辨时钟、丢事件和 PID 迁移。irq 入口到退出不是完整帧耗时 |
| 哪条调用路径分配内存 | kmem tracepoints、大小、调用点、alloc/free 地址配对 | 同地址可复用、事件可能漏、Slab 有缓存，增长不等于泄漏 |
| 崩溃 PC 在哪一行 | 同构建的 `vmlinux` / .ko 和 `scripts/faddr2line` | 地址随机化、模块基址、符号偏移及编译优化会影响解释 |

板端只读探测示例。tracefs 可能挂在另一位置或没有访问权限，必须记录实际情况。

~~~bash
adb shell 'for t in /sys/kernel/tracing /sys/kernel/debug/tracing; do if test -r "$t/available_events"; then echo "$t"; grep -E "^(irq:|sched:|kmem:)" "$t/available_events" | head -24; cat "$t/trace_clock"; fi; done'
adb shell 'command -v perf; command -v trace-cmd; cat /proc/pressure/memory 2>/dev/null'
~~~

后续独立采集窗口才考虑开启事件，记录原状态并在实验后恢复。ftrace 做事件记录，perf 可做计数/采样，dynamic debug 按调用点切换日志，lockdep、KASAN、kmemleak 对应锁依赖、内存错误和疑似孤立对象。这些调试能力有配置和运行代价，适合在可恢复实验内核按问题选择。[Linux 6.1 ftrace](https://docs.kernel.org/6.1/trace/ftrace.html)

**验收**　给出一条会推翻自己怀疑的观察。例如应用变慢时 EOF 仍准时而用户线程长时间 runnable，应先查调度和下游消费。评估内核裁剪时，可以在隔离配置中复用这些观测。[内核裁剪](trimming.md)
