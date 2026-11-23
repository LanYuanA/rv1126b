# RV1126B 驱动开发路线

从一块新板开始，最后交付三个可验收的东西：一条能解释到硬件与内核的成像链，一套经过测量的并发相机方案，一份能说明性能变化和误报边界的调试报告。已有默认固件能出图，适合作为“尚未适配的新板”实验的对照组。学习时每次只做一小节，记录观察、推理和疑问，确认后再往下走。

## 八卷开发路线

卷序对应工作区分章计划。下方链接指向已经有正文的主题，其余细目随验证逐步补入。

### 卷1　接手 RV1126B 与开发环境

- [1.1 板卡、模组与原理图](board.md#hardware) · [1.2 WSL、串口与 ADB](board.md#terminals) · [1.3 路径、权限与进程](board.md#files)
- [1.4 从告警定位 SDK 源码](board.md#source-search) · [1.5 从字节到操作表](function-pointers.md)
- [1.6 编译、链接与 ELF](build.md#elf) · [1.7 从上电读到 PID 1](board.md#boot)

### 卷2　从应用接口到第一个字符驱动

- [2.1 I/O 与 errno](first-lesson.md#io) · [2.2 ARM64 系统调用](first-lesson.md#svc) · [2.3 VFS 与一次打开](first-lesson.md#vfs)
- [2.4 Kbuild](char-driver.md#kbuild) · [2.5 设备号与 fops](char-driver.md#fops) · [2.6 传统注册](char-driver.md#legacy) · [2.7 显式 cdev](char-driver.md#explicit)
- [2.8 misc 与会话](char-driver.md#misc) · [2.9 接口约定](char-driver.md#abi) · [2.10 错误回退与卸载](char-driver.md#lifetime)

### 卷3　Linux 内核核心子系统

- [3.1 进程、线程与共享资源](process.md#tasks) · [3.2 唤醒、运行队列与切入](process.md#wakeup)
- [3.3 GIC 与通用 IRQ](interrupts.md#irq) · [3.4 延后处理与等待条件](interrupts.md#deferred) · [3.5 锁与对象寿命](interrupts.md#locks) · [3.6 时间戳与帧间隔](interrupts.md#clocks)
- [3.7 虚拟内存、缺页与 COW](memory.md#faults) · [3.8 伙伴系统与 CMA](memory.md#buddy) · [3.9 SLUB 与分配上下文](memory.md#slub)
- [3.10 文件系统与打开引用](storage.md#unlink) · [3.11 页缓存与写回](storage.md#writeback) · [3.12 块层与尾延迟](storage.md#block)

- [3.13 DMA 与所有权](dma.md#ownership) · [3.14 IOVA 与 SG](dma.md#iova) · [3.15 DMA-BUF 与多消费者](dma.md#dmabuf)

### 卷4　Linux 设备模型与板级资源

- [4.1 device、driver 与 bus](device-model.md#objects) · [4.2 platform 与 MMIO](device-model.md#platform) · [4.3 板文件](device-model.md#board-data)
- [4.4 DTS 到 DTB](devicetree.md#dtb) · [4.5 匹配、探测与回退](devicetree.md#probe)
- [4.6 pinctrl](pins.md#pinmux) · [4.7 GPIO](pins.md#gpio) · [4.8 时钟](pins.md#clock) · [4.9 regulator](pins.md#rails) · [4.10 复位](pins.md#reset) · [4.11 runtime PM](pins.md#pm)
- [4.12 I2C 与第一笔组合读](i2c.md)
  - [I2C 上篇 · 两根线与三种地址](i2c-wire.md)
  - [I2C 中篇 · 从设备树到寄存器读](i2c-probe.md)
  - [I2C 下篇 · 中断、等待与故障定位](i2c-irq.md)

### 卷5　从空白适配到 IMX415 第一帧

- [5.1 移植清单](sensor-bringup.md#checklist) · [5.2 第一次读 ID](sensor-bringup.md#first-id) · [5.3 驱动结构](sensor-bringup.md#structure) · [5.4 线性模式与控制](sensor-bringup.md#mode-card)
- [CSI-2 与媒体图](sensor.md)
- [从 open 到 VB2 取帧](capture.md)
- [编写 V4L2 单帧采集程序](capture-client.md)

### 卷6　相机应用、编码与多路分流

- [GStreamer 与 appsink](gstreamer.md)
- [四路分流与动态照片](multistream.md)

### 卷7　成像、ISP 与高级控制

- [ISP、IQ 与 3A](isp.md)
- [HDR、AI ISP 与变焦](advanced.md)

### 卷8　内核诊断、裁剪、FrameScope 与答辩

- [调试工具与告警排查](diagnostics.md)
- [内核裁剪、依赖与回归](trimming.md)
- [FrameScope 设计与验证](framescope.md)
- [项目答辩与面试追问](defense.md)

## 按现象查找排查入口

| 你手上有什么 | 去哪里找下一个证据 |
| --- | --- |
| 一块板和 SDK，尚不清楚哪份代码在运行 | 卷 1。先拿板型、运行配置、设备树和编译产物 |
| 能读 ID，但还没有彩色像素 | 卷 4–5。找 sensor stream、每段实体/pad、ISP 输出队列 |
| 有图但某一分支慢、内存涨、关流后不回落 | 卷 3、6、8。用缓冲所有权、调度和写回设计单变量对照 |
| 要准备面试并给出具体工作量 | [案例答辩](defense.md)与[原作者资料](references.md)。把答案里的推断换成自己的证据 |

## 怎么动手，什么算真的做过

1. 命令标有 WSL 时，从项目根目录开始。`adb shell '...'` 里的命令由板端执行。独立代码块各自从标明的目录开始；Python 围栏可保存到临时文件用 `python3 文件名` 执行。要查看厂商函数，在本地 `npm run dev` 展开「跟读源码」并点击带行号片段；静态版列出同位置的 VS Code 跳转命令。位置对应内核提交 `a04e4b3c`。
2. [字符驱动](char-driver.md)、[采集客户端](capture-client.md) 和 [GStreamer 应用](gstreamer.md) 在正文展示仓库中的完整代码。先猜输出，再改一个条件。把第一条错误、排除它所需的观察、修改与回归按顺序写进同一主题笔记。
3. 已有**板端**证据是原厂 6.1.141、3-001a 读到 0xe0、单路 4K NV12 短采集。此次**WSL 本地验证**包括 AArch64 模块与应用编译、离线 DTB 修改、Kconfig 差分、合成分流、日志重算。独立编译的内核和便笺模块仍待板端启动/加载。HDR、AI ISP、镜头能力、四路并发和相册兼容要按卷 6、7 的条件另验。
4. 没有板子时可以先做 fd、pipe、匿名内存、文件引用、合成视频和合成日志。涉及真实推流时先核对节点与占用。停止服务、重启和刷机要在明确恢复方案并确认之后开展。

第一节的学习成果是一份可核对的板卡基线。要优先理解驱动形状，可以先从 [03 fd 与字符设备](first-lesson.md) 读到 [04 手写驱动](char-driver.md)，再回卷 1 确认构建环境。
