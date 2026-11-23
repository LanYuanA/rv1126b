# 06　内存从进程地址走到设备 DMA

## 6.1 做一次“映射了”和“已经写过”的对照

在 WSL 运行。申请匿名私有映射，逐页写一次，记录本进程 minor fault 的增量。采样包括解释器开销；透明大页和页大小会改变数值。

~~~python
import mmap, resource
n = 8 * 1024 * 1024
faults = lambda: resource.getrusage(resource.RUSAGE_SELF).ru_minflt
before = faults()
with mmap.mmap(-1, n, flags=mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS) as buf:
    mapped = faults()
    for offset in range(0, n, mmap.PAGESIZE):
        buf[offset] = 1
    print("页大小", mmap.PAGESIZE, "映射阶段", mapped-before, "写入阶段", faults()-mapped)
~~~

本次 WSL 的页大小为 4096 字节，映射阶段新增 0 次 minor fault，逐页写入新增 2048 次，恰好对应 8 MiB / 4 KiB。这组实测用于检验“第一次触碰”的预测；换页大小或大页策略，计数会变化。

用户虚拟地址首先落在 VMA 描述的范围内，页表决定地址翻译和权限，TLB 缓存翻译结果。匿名页首次写可能触发缺页，内核验证 VMA 后建立页表项，任务可以重试原指令。`fork` 之后两个进程可共享只读映射，私有可写区域发生写异常时按条件复制物理页或复用独占页。minor fault 通常无需从存储读取数据，major fault 涉及相应 I/O。驱动 DMA 映射有自己的映射和同步约定，此实验只演示普通匿名地址空间。

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'do_anonymous_page|do_wp_page|handle_mm_fault' mm/memory.c
rg -n '__alloc_pages|__rmqueue_smallest' mm/page_alloc.c
rg -n 'cma_alloc' mm/cma.c
~~~

<Sdk id="vm" />

### 用两种匿名映射观察 fork 后的数据归属

在 WSL 运行。两块映射都由父进程先写入 A，子进程对两块各写一次 B。父进程用 `waitpid` 等到子进程退出后才读取，避免把调度先后错当成数据可见性的差异。

~~~bash
python3 - <<'PY'
import mmap
import os

def observe(mapping_type):
    with mmap.mmap(-1, mmap.PAGESIZE,
                   flags=mapping_type | mmap.MAP_ANONYMOUS) as buf:
        buf[0:1] = b"A"
        pid = os.fork()
        if pid == 0:
            try:
                buf[0:1] = b"B"
            except Exception:
                os._exit(1)
            os._exit(0)
        _, status = os.waitpid(pid, 0)
        assert os.waitstatus_to_exitcode(status) == 0
        return buf[0:1]

private = observe(mmap.MAP_PRIVATE)
shared = observe(mmap.MAP_SHARED)
assert private == b"A" and shared == b"B"
print("私有映射", private, "共享映射", shared)
PY
~~~

父进程从私有映射仍看到 `A`，从共享映射看到 `B`。私有映射允许内核在 fork 后暂时复用物理页。写受保护的页表项时，`do_wp_page` 会结合页的共享或独占状态决定后续处理。需要复制时进入 `wp_page_copy`，为写入方建立私有映射。可以跟读复制后更新页表项的位置。实验只比较用户态字节的可见性，不依赖在用户空间读取物理页号。

<Sdk id="wp-fault" />
<Sdk id="wp-copy" />

在本例中，子进程已经退出，父进程仍可读取共享映射。如果采用共享映射传递实时状态，仍要设计同步机制。相机中的 `mmap` 也可能让多方看到同一缓冲，什么时候能读则取决于驱动接口与缓冲所有权。后面读 `DQBUF` 和 `QBUF` 时，把“共享映射”和“当前有权访问”分别标在图上。

## 6.2 4 KiB 页、kmalloc 和 CMA 怎么选择

伙伴系统按阶数管理可合并的连续物理页块。SLUB 在页上管理对象，给许多小的内核结构复用对象槽。`kmalloc` 适合可支持大小的物理连续对象，`vmalloc` 可把分散的物理页映射为连续内核虚拟地址。`GFP_KERNEL` 允许在合适上下文睡眠回收，`GFP_ATOMIC` 可在原子上下文尝试分配，仍可能失败。ISR 最可靠的设计往往是提前准备好缓冲。

CMA 为适用设备提供争取连续物理页的途径，区域内可有可迁移页。`MemAvailable` 高也可能找不到满足大小、对齐和地址约束的连续区。IOMMU 可以把若干物理页映射到设备看到的连续 IOVA，但设备和驱动都要支持。选分配器时先读 VB2 的 `mem_ops` 以及该平台设备的 DMA 限制。[Linux 6.1 DMA API](https://docs.kernel.org/6.1/core-api/dma-api-howto.html)

## 6.3 画三个地址和两个所有者

~~~text
用户虚拟地址 ──CPU 页表──▶ RAM 页 ◀──DMA 映射 / 可选 IOMMU── 设备 DMA 地址
应用访问权：DQBUF 后读取 → QBUF 后交还 → 设备写入 → 完成 → DQBUF
共享额外阶段：exporter 分配 → dma-buf fd → importer attach / map → 完成并解除引用
~~~

DMA 地址通过 DMA API 获取。缓存一致性由平台、映射类型和同步 API 共同处理，不能把用户指针交给设备。共享同一个 DMA-BUF 要兼顾生产者/消费者同步、引用寿命和 cache 可见性。`mmap` 能省去一次用户复制，但色彩转换、缩放、编码可能各有新表面。把“零拷贝”写进简历前，先展示哪两段确实共享同一对象以及追踪办法。[DMA-BUF 框架](https://docs.kernel.org/6.1/driver-api/dma-buf.html)

## 6.4 把一个 4K 内存数字解释完整

线性紧排 NV12 的 Y 平面每像素一字节，UV 以 2×2 共享，总计 `3840 × 2160 × 1.5 = 12,441,600` 字节。三块约 35.6 MiB，只是输出池的理论像素容量。实际用 `sizeimage`、每 plane 的长度、stride 和对齐；还应计入 ISP、编码参考帧、队列和其他进程。`/proc/meminfo` 的 `Slab`、`CmaFree`、`MemAvailable` 是不同口径，不能相加得出“应用用了多少”。

~~~bash
adb shell 'grep -E "^(MemAvailable|Slab|SReclaimable|SUnreclaim|CmaTotal|CmaFree|Dirty|Writeback):" /proc/meminfo'
adb shell 'cat /proc/buddyinfo'
~~~

**验收与追问**　停流后 CMA 没回到起点是否泄漏？做空闲→启动→稳定→停止→等待的多轮对照，检查谁还持 fd 和映射，明确哪些池会保留复用。缓冲离开相机后，还要经过文件系统和写回路径。[VFS、文件系统和写回](storage.md)
