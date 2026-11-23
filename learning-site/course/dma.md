# 跟着一块 NV12 缓冲，从 ISP 到预览与编码

板上原厂采集记录里，一块 3840×2160 的紧排 NV12 图像占 12,441,600 字节。想让预览和编码共用它，需要先回答三个问题：ISP 用什么地址写？应用在哪个时刻可以读？哪一方确认所有消费者都用完了？下面从本版 SDK 的缓冲操作表出发，用离线实验检查地址边界和池容量。

## 3.13 同一帧为什么需要两种地址？ {#ownership}

用户进程 mmap 后看到的是**该进程地址空间中的虚拟地址**。CPU 访问时由 CPU 页表完成翻译。ISP 发起总线事务时使用设备可访问的 DMA 地址，由 DMA API 针对具体设备建立；设备的 DMA mask、可访问范围、映射方向等共同限制结果。有 IOMMU 时设备地址可以是 IOVA。把用户指针或物理地址强转成 dma_addr_t，都会跳过这次检查与翻译。

~~~text
应用虚拟地址 → CPU 页表 → RAM 中的页 ← DMA 地址翻译 ← ISP 写入
                          同一存储
建立映射 → 交设备访问 → 完成后交 CPU → 再交设备 → 全部访问结束后撤销映射
~~~

从 WSL 项目根目录跟一次分配。先沿 hw.c 找到 hw_dev->mem_ops，再到操作表分别查 .alloc、.prepare、.finish、.put。函数名里用了 cma 和 sg，究竟怎样取得页，由分配参数决定。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
f="$k/drivers/media/common/videobuf2/videobuf2-cma-sg.c"
rg -n 'hw_dev->mem_ops' "$k/drivers/media/platform/rockchip/isp/hw.c"
rg -n 'DMA_ATTR_FORCE_CONTIGUOUS|dma_map_sgtable|dma_sync_sgtable_for_(device|cpu)|dma_unmap_sgtable' "$f"
~~~

<Sdk id="isp-buffer-allocator" />
<Sdk id="camera-dma-alloc" />
<Sdk id="camera-dma-prepare" />

先找 buf->dma_dir 的来源，它来自 VB2 队列。方向以设备为参照，捕获像素通常是 DMA_FROM_DEVICE，送给设备读取的输入通常是 DMA_TO_DEVICE。alloc 按 FORCE_CONTIGUOUS 选页，再从页集合构造 sg_table，用设备、方向和属性建立映射。普通流式 DMA 映射要求在访问方切换时按 API 维护可见性。这段代码在 map 时传 SKIP_CPU_SYNC，常规交接路径在 prepare 中 for_device、finish 中 for_cpu；两者各有跳过分支。要判定一次真实采集是否执行缓存维护，还要核对这些标志和平台一致性。对于 coherent 分配，CPU 与设备的缓存可见性由平台/API 保证，仍需协议和必要的内存屏障保证先写数据、后发布状态。

| 捕获槽位阶段 | 谁可使用有效图像 | 应用的动作与失败边界 |
| --- | --- | --- |
| 建立 MMAP，尚未开流 | 有合法 CPU 地址，槽内还没有本次采集结果 | 记录每个 plane 的 offset、长度和索引 |
| QBUF 成功，正在采集 | 采集队列控制该槽，设备可覆盖它 | 保留映射，暂停 CPU 读写 |
| 设备完成，VB2 入完成队列 | 已完成的槽等待交付 | 通过 DQBUF 取得实际 index、sequence、bytesused 和 flags，检查错误标志 |
| DQBUF 成功，消费者工作 | 应用按协议持有该帧，可分派给下游 | 最后一位消费者结束后才能重新 QBUF |

**提前归还会怎样？** 假设编码器异步读取第 7 帧，应用刚提交编码就把采集槽归还。即使两边缓存完全一致、指针也有效，ISP 仍可能在编码器读完前开始写第 10 帧。此时同步缓存解决不了画面局部被覆盖的问题。要记录“任务提交”和“读取完成”两个不同事件，把 QBUF 接到后者。

## 3.14 两个离散物理页怎样拼成连续设备地址？ {#iova}

把设备的翻译也画成一张表。下例假定某个 IOMMU domain 中已建立两个 4 KiB 映射，设备有写权限。表键为 IOVA 页基址，值为 RAM 物理页基址。给定一次跨页访问，先预测第一处翻译失败落在哪里。数值为练习输入。

~~~bash
python3 - <<'PY'
page = 4096
table = {0x10000: 0xa000, 0x11000: 0x37000}
start, length = 0x10ff0, 0x1011
for address in (start, 0x11000, start + length - 2, start + length - 1):
    base = address // page * page
    physical = table.get(base)
    target = "无映射" if physical is None else hex(physical + address - base)
    print(hex(address), target)
PY
~~~

首地址 0x10ff0 对应 0xaff0，下一页 0x11000 对应 0x37000，最后一个有效字节为 0x11fff。长度多算一个字节，首次越界正好在 0x12000。CPU 的虚拟地址可以完全不同。换到另一个设备或另一个 domain，即使数值相同，也要重新确认映射和权限。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
tree="$k/arch/arm64/boot/dts/rockchip"
rg -n 'iommus = <&(rkisp|rkcif)_mmu>|(rkisp|rkcif)_mmu: iommu' "$tree/rv1126b.dtsi"
rg -n -A2 '^&(rkisp|rkcif)_mmu ' "$tree/rv1126b-alientek.dtsi"
rg -n 'orig_nents|unsigned int nents' "$k/include/linux/scatterlist.h" | head
~~~

<Sdk id="camera-mmu-dt" />
<Sdk id="iommu-map-range" />

SoC DTS 把 ISP 和 CIF 分别连到对应的 MMU 提供者。iommu_map 的参数包含 domain、IOVA、物理起点、长度和保护属性。页粒度、权限与是否成功 attach 都决定设备能否访问。设备树里的 status 只能帮助找出候选硬件；运行时还要核对实际驱动绑定、domain、缓冲分配属性以及映射成功与否。

scatter-gather 用多个段描述一块缓冲。sg_table 保存原始段数 orig_nents 与当前段数 nents。原始页可能已合并成段，DMA 映射还可能再次合并；驱动为硬件设置地址与长度时要使用**映射后的 DMA 段**，并满足硬件支持的段数、最大段长和边界。只有一个基址寄存器的硬件需设备可见范围连续；若映射结果仍有多个不连续段，就要选择兼容的分配或传输方案。

| fault 假设 | 可以区分的证据 |
| --- | --- |
| 长度或 stride 算大了 | 从硬件访问地址减该次映射基址，与每 plane 的长度及最后一行末端比较 |
| 撤销过早 | 同一个槽位、代次、设备的 map、提交、完成、unmap 时间线；检查完成前是否撤销 |
| 给错设备地址或权限 | 故障源对应哪个硬件、domain 与读写方向；对照为该设备返回的 DMA 地址，查是否误用了另一设备的地址 |

## 3.15 两个消费者共享一帧，谁负责归还？ {#dmabuf}

沿一条候选路径，从捕获端导出 MMAP 槽的一个 plane。VIDIOC_EXPBUF 进入 vb2_core_expbuf，先检查队列内存类型、操作表、type、index 与 plane，再通过 get_dmabuf 取得对象并用 dma_buf_fd 交给应用。这个 fd 引用内核 dma_buf 对象，跨进程传递时两边可以得到不同整数。导出失败先检查哪个条件返回 EINVAL，别在编码器上反复调参数。

<Sdk id="vb2-export-plane" />
<Sdk id="camera-sg-ops" />

编码器作为 importer 取得对象引用后，dma_buf_attach 将**这个设备**与共享对象关联。map_attachment 返回针对 importer 的 sg_table 与 DMA 地址。完成硬件访问后，按对应 API 的约定解除映射、detach、put。fd、attachment 和在途设备操作的寿命分别记录：关闭用户 fd 不代表 importer 引用已消失；还持有 fd 也不能证明硬件已经读完。

<Sdk id="dmabuf-device-attach" />
<Sdk id="dmabuf-device-map" />

**防止覆盖还需要完成协议。** fence 表达异步工作的完成。可由兼容驱动通过 dma_resv 使用隐式同步，也可由接口显式传递同步对象，或由应用等待消费者的完成回调。应检查当前组件实际支持哪一种、谁等待它。若 CPU 经 DMA-BUF mmap 访问，按 UAPI 用 DMA_BUF_IOCTL_SYNC 的 START/END 与相应读写方向包住访问区间；这处理 CPU 缓存一致性，设备间的排他与执行顺序仍由流水线协议保证。

<Sdk id="dmabuf-sync-uapi" />

### 三个槽位能容忍多久的慢分支？

给每帧分配一个槽位，预览在到达后 5 ms 释放，编码在到达后 110 ms 释放；下一帧每 33 ms 到达。假定两个分支都直接读同一块图像。实验使用丢弃新帧策略，时间为合成输入，换成阻塞策略则会表现为上游等待。

~~~bash
python3 - <<'PY'
free_at = [0, 0, 0]
for sequence, now in enumerate(range(0, 166, 33)):
    slot = next((i for i, end in enumerate(free_at) if end <= now), None)
    if slot is None:
        print(sequence, now, "无空槽", free_at)
        continue
    preview_done, encoder_done = now + 5, now + 110
    free_at[slot] = max(preview_done, encoder_done)
    print(sequence, now, "槽", slot, "可归还", free_at[slot])
PY
~~~

前三帧分别占用槽 0、1、2。第 3 号帧到达时是 99 ms，预览早已完成，三个槽仍由编码分支持有；最早能安全归还的时刻为 110 ms。到 132 ms 又能使用槽 0。多路系统可由分派者追踪每个消费者的完成状态，最后一个完成时通知采集端归还。若为预览另开缩放输出池，原始槽与预览槽要分开计算，不能把一种池的可用性套到另一种池上。

**怎样给共享或拷贝留证？** 选一帧记录 sequence、plane、捕获槽位、导出对象标识、消费者导入和完成事件，再看缩放与编码是否另行分配输出表面。fd 数字在进程内可复用，索引在池里也循环，二者单独都不够配对。把“ISP 输出到编码输入共用同一对象”与“编码器内部有没有转换”分别取证；后者若无组件内部证据就留为未知。紧排 4K NV12 三块约 35.6 MiB，实际预算按各 plane 分配长度、引用最长时间及每个独立池计算。多进程把同一映射计入 RSS 时，直接求和可能重复计算共享页，设备私有池还可能完全不出现在用户映射中。

**卷三复盘。** 慢出队先保留同一帧序号和同域时间戳，再问五个问题：设备是否已产生完成状态，驱动是否已入完成队列，消费者被唤醒后多久切入，是否仍有分支持槽，写盘队列何时开始增长。分别沿[中断](interrupts.md#deferred)、[调度](process.md#wakeup)、本节的归还时间线和[写回](storage.md#block)核对。当前已有短时出图证据，多消费者的真实 DMA-BUF 导入、同步及队列容量仍待板端验证。下一卷从[设备树与设备模型](devicetree.md)追溯这些设备如何出现在系统里。
