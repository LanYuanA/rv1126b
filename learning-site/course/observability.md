# 内核调试、裁剪与工具开发分册

以“录像偶尔卡一下”为案例，先从现有日志复算帧间隔，然后观察中断、CPU 切入、缓冲归还、编码和写盘各自的时间。下面的实作逐步从使用 Linux 工具走到设计自己的观测能力。

1. [诊断实作](diagnostics.md)。读 CIF 的 vblank 告警条件，运行 Python 解析已有出队日志，对照合成缺帧数据判断结果能证明什么。
2. [内核裁剪实作](trimming.md)。在隔离输出中关闭一个选项，用 olddefconfig 和 diffconfig 核实，再设计可恢复的 A/B/A 测试。
3. [FrameScope 的设计与验证](framescope.md)。跟读 BCC 和 Perfetto 的开源实现，定义自己的跨层关联、误报、事件缺失和采集开销测试。
4. [案例答辩](defense.md)。用一次真实成功、一次失败和一个尚待验证的假设组织面试回答。

要深入理解采样点，回读 [中断与锁](interrupts.md)、[调度](process.md)、[内存](memory.md) 和 [写回](storage.md)。
