# Linux 底软分册

从应用拿到的一个 fd 开始。先在 WSL 做不会占用板卡的练习，再把代码对应到 RV1126B 的设备资源、IRQ 和 DMA。以下正文可以按顺序学习，也能在相机出错时按症状回查。

| 顺序 | 实作 | 读完要能解释 |
| --- | --- | --- |
| [01 新板接手](board.md) → [02 内核构建](build.md) | 识别运行环境、DTB 与交叉编译产物 | 镜像在磁盘上与内核正在板上运行分别如何证明 |
| [03 fd、系统调用与 VFS](first-lesson.md) → [04 写字符驱动](char-driver.md) | 从已有 /dev/null 到带私有状态的 AArch64 模块 | inode、file、fops、设备号、作用域和资源释放 |
| [05 IRQ 与锁](interrupts.md) → [调度实验](process.md) | 从 GIC-400 读到 VB2，观察 pipe 的 poll 与唤醒 | 硬中断不能睡眠、并发上下文和运行延迟 |
| [06 内存与 DMA](memory.md) | 匿名映射逐页写、计算 4K 缓冲容量 | 页表、COW、伙伴、SLUB、CMA、IOVA 与所有权 |
| [07 VFS 与存储](storage.md) | 打开后 unlink，沿 write 到 fsync | inode 生命周期、页缓存、写回、录像掉电边界 |
| [18 裁剪](trimming.md) | 实际修改独立配置并重新求解 | 编译选项、启动依赖、收益口径与回归 |
