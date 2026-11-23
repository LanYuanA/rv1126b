# 内核与驱动基础

建议按下列次序学习。每章从能观察到的现象出发，再读同版本 SDK 里的实现。

## 1. 系统调用、VFS 与字符驱动

用户态的 open、ioctl、poll、mmap 通过文件接口进入内核。路径解析用到 dentry、inode 与挂载关系。一次打开形成 file 对象，驱动可在其中维护本次打开的上下文。完成第一课后，计划使用隔离环境写一个内存型字符设备，逐步实现读写、阻塞唤醒、ioctl 与退出清理。首先跟读回调和设备号注册，再考虑加载模块。

**验收** 能解释 sysfs 对象、字符设备节点和普通文件各自的角色，指出双开、读空和关闭时资源如何处理。 [Linux 6.1 VFS 文档](https://github.com/torvalds/linux/blob/v6.1/Documentation/filesystems/vfs.rst)

## 2. 设备模型与板级子系统

先区分设备和驱动注册，再读总线 match 与 probe。以 I2C3 控制器和 IMX415 为例比较 platform driver 与 I2C client。沿 consumer/provider 关系查 clock、GPIO、pinctrl 和 regulator，最后读 runtime PM 如何在设备闲置时切换电源状态。 [Linux 6.1 驱动绑定](https://github.com/torvalds/linux/blob/v6.1/Documentation/driver-api/driver-model/binding.rst)

**验收** 从设备树和 sysfs 指出 client 对应哪个节点，解释“设备对象存在”“驱动已绑定”和“读到正确芯片 ID”各需要什么证据。

## 3. ARM64 中断、等待队列与调度

先画硬件发 IRQ、GIC 转发、ARM64 异常入口和 Linux IRQ handler。再区分硬中断、线程化 IRQ、软中断、工作队列和进程上下文。沿相机帧完成路径观察 VB2 如何以完成队列和等待队列通知应用，再把“被唤醒到真正拿到 CPU”的延迟单独记下来。 [Linux 6.1 通用 IRQ 文档](https://github.com/torvalds/linux/blob/v6.1/Documentation/core-api/genericirq.rst)

**实验计划** 先做限定时间的只读 IRQ 计数对照。掌握源码后再使用可用的 ftrace 事件比较推流前后。**验收** 能解释硬中断处理为什么不能睡眠，以及 IRQ 数、记录到的帧数与应用出队数为何可能不同。

## 4. 内存、DMA 与缓冲生命周期

分两次读。第一次跟虚拟地址、页表、缺页、mmap 和物理页。第二次跟页分配器、SLUB、CMA、DMA 映射、IOMMU 和 DMA-BUF。用一帧 NV12 追问谁分配、谁写、谁映射、谁持有引用、最后由谁释放。上层看到的虚拟地址、DMA 地址和物理地址分别核对。 [Linux 6.1 DMA API](https://github.com/torvalds/linux/blob/v6.1/Documentation/core-api/dma-api-howto.rst)

**实验计划** 对比推流前、运行中和停流后的 MemAvailable、CMA、DMA-BUF 及进程内存，标注采集权限和共享缓冲。**验收** 能说明 kmalloc 和页分配在什么层工作，解释为何总空闲内存充足时某类大缓冲仍可能申请失败，并用实际证据确认原因。

## 5. 文件系统、写回与录像

普通文件的 write 可能先完成在页缓存中的更新，后续还涉及文件系统及块设备写回。录像章节分别记录应用写入耗时、存储吞吐、队列深度和同步策略。fsync 的效果按文件系统、设备和测试条件验证。 [Linux 6.1 文件系统文档](https://github.com/torvalds/linux/tree/v6.1/Documentation/filesystems)

**实验计划** 在可控位置比较写入延迟与同步延迟，再观察慢写入如何把压力传回录像队列。**验收** 能区分“应用已写入”“数据同步完成”和“容器正常收尾”，解释其中一个实际回归案例。

## 跟着一帧复习内核概念

```text
应用 open  → VFS 找到视频接口          对照 fd、file、inode、字符设备
应用 QBUF  → VB2 把缓冲交给驱动        对照内存所有权、CPU 映射、DMA 地址
设备完成帧 → IRQ 和驱动完成处理         对照 GIC、上下文、锁与延后处理
内核唤醒   → 应用调度后 DQBUF          对照等待队列、唤醒和调度延迟
录像写入   → 文件系统与块设备           对照页缓存、写回、存储延迟
```

读中断时先看本地 `arch/arm64/kernel/entry-common.c`，再追 `drivers/irqchip/irq-gic-v3.c` 与 `kernel/irq/`。看相机时从 `drivers/media/platform/rockchip/isp` 的帧完成处理回到 VB2 的 `vb2_buffer_done`。进入等待队列的进程、发出唤醒动作的上下文和最后被调度的时刻要分别标记。

读内存时先跟 `mm/memory.c` 的缺页处理，再查 `mm/page_alloc.c` 与 `mm/slub.c` 的分配职责。帧缓冲另从 DMA API 和 VB2 内存操作回溯，针对实际分配器核对其连续性要求。 [Linux 6.1 内存管理文档](https://github.com/torvalds/linux/tree/v6.1/Documentation/mm)

### 只读练习

在板子 ADB 在线时，从 WSL 终端执行下列命令。先保存关键词和数值，等进入对应章节再解释差异。

```bash
adb devices -l
adb shell 'head -n 12 /proc/interrupts'
adb shell 'grep -E "^(MemAvailable|Slab|CmaTotal|CmaFree):" /proc/meminfo'
adb shell 'cat /proc/mounts | head -n 12'
```

不同系统的字段取决于内核配置与权限。只读快照可确认有哪些观测入口。要计算变化量，还需要对同一启动、同一来源、固定采样窗口取前后数值。以上板端命令供后续复现，首版建站验证执行的是第一课的 WSL 实验。
