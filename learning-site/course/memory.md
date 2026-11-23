# 从应用第一次写内存，到驱动申请一块帧缓冲

在卷二的便笺驱动里，打开一次设备只需申请一个小对象。换成 3840×2160 的 NV12，紧排一帧就要 12,441,600 字节。下面先看进程申请地址后第一次写入发生什么，再问内核怎样找到页，最后回到小对象的分配与释放。三个问题分别对应地址翻译、物理页布局和对象寿命。

## 3.7 建立映射以后，哪一次访问触发缺页？ {#faults}

在 WSL 项目根目录运行。保持映射长度和步长相同，只改变是否已经写过这一页。每次采样取同一个进程的 minor 和 major fault 累计值，最后再打印，减少输出对测量的干扰。

~~~bash
python3 - <<'PYTEST'
import mmap
import resource

def faults():
    usage = resource.getrusage(resource.RUSAGE_SELF)
    return usage.ru_minflt, usage.ru_majflt

size = 8 * 1024 * 1024
step = mmap.PAGESIZE
samples = [faults()]
with mmap.mmap(-1, size, flags=mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS) as buf:
    samples.append(faults())
    for value in (1, 2):
        for offset in range(0, size, step):
            buf[offset] = value
        samples.append(faults())
print("页大小与写入步长", step, "每轮触及页数", len(range(0, size, step)))
for label, before, after in zip(("仅映射", "首写", "重写"), samples, samples[1:]):
    print(label, "minor/major 增量", tuple(b-a for a, b in zip(before, after)))
PYTEST
~~~

本轮 WSL 页大小为 4096 字节，三段 minor 增量依次是 0、2048、0，major 增量均为 0。若页为 4096 字节，8 MiB 跨 2048 个基础页。只建立匿名映射时，进程先获得一段有效的虚拟地址范围。首次写入通常需要建立可写映射；重写已驻留页通常无需重复处理同一缺页。计数覆盖整个 Python 进程，解释器也可能触页。透明大页还可让一次缺页覆盖多个基础页，因此请记录三段**实际增量**，不把 2048 设成断言。

~~~text
CPU 写虚拟地址 → 查询 TLB 或遍历页表 → 翻译缺失或权限不允许
 → 同步异常 → 内核找 VMA 并检查允许的访问类型
 → 合法匿名写：准备页、更新页表 → 返回并重试指令
 → 地址或访问类型非法：向进程报告错误，如 SIGSEGV
~~~

VMA 描述一段地址的用途和权限，页表描述可用的具体翻译，TLB 缓存翻译结果。TLB 未命中时，硬件可以从有效页表项重新取得翻译；只有翻译或权限等条件触发异常才进入缺页处理。点开 ARM64 的入口，沿允许的访问读到 handle_mm_fault，再看匿名页分支。该路径解释为什么没有磁盘读也能有 minor fault。文件映射读取尚未缓存的文件内容时则可能发生需要 I/O 的 major fault。用两类增量辨别，再结合文件与块层迹象检查是哪次访问导致。

<Sdk id="arm64-page-fault" />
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

## 3.8 总空闲量相同，为什么分配结果会不同？ {#buddy}

把物理页按编号排成一行。伙伴分配器在每个 zone 中按 order 组织空闲块。order 0 是一页，order 3 是连续且按八页边界对齐的八页。分配时可以拆开更大的块，把另一半留在空闲链表中；释放时要检查对应的伙伴是否也为空闲且满足合并条件。两个空闲块只是地址相邻，还要能构成上一级对齐块才能合并。

在 WSL 运行这个 16 页练习。点号为空闲，井号为占用。先数空闲总量，再圈出每个布局里最大的对齐块。

~~~bash
python3 - <<'PYTEST'
for layout in ("........########", ".#.#.#.#.#.#.#.#", "####........####"):
    possible = []
    for order in range(5):
        size = 1 << order
        starts = [i for i in range(0, 16, size)
                  if layout[i:i+size] == "." * size]
        if starts:
            possible.append((order, starts))
    print(layout, "空闲", layout.count("."), "最大(order, 起始页)", possible[-1])
PYTEST
~~~

三行各空闲八页。第一行最大 order 3，从页 0 开始；第二行只有 order 0；第三行虽有连续八页，却跨越两个 order 3 的边界，最大 order 2，从页 4 或 8 开始。读 SDK 的 __rmqueue_smallest，找它如何从请求阶数向上找非空块，再调用 expand 拆分。这个模型只画一个 zone 内的布局；实际还有迁移类型、保留水位和每 CPU 页缓存等条件。

<Sdk id="buddy-smallest" />

~~~bash
cat /proc/buddyinfo
rg '^(MemAvailable|CmaTotal|CmaFree):' /proc/meminfo
rg 'CONFIG_(ARM64_4K_PAGES|CMA|SLUB)=' atk_dlrv1126b_linux6.1_sdk/output/kernel-baseline/normal/.config
~~~

前两条读 WSL，第三条读本地 RV1126B 构建配置。buddyinfo 每行是一组 node/zone，从左至右第一列数值为 order 0 的**块数**，第二列为 order 1 的块数，依此类推。第 k 列（从零起算）有 n 块，其容量是 n × 2ᵏ × 页大小。不同 zone 受物理地址范围等约束，不能把全表相加预测单次分配。meminfo 标为 kB 的量按 1024 字节计。WSL 若没有 CmaFree 这一行，记录“未提供”；板端须另取同次启动的快照。

### 一帧是否需要一个高阶伙伴块？

紧排 NV12 一帧约 11.87 MiB。以 4 KiB 为单位，若必须整帧走单一伙伴块，向上取整为 3038 页的需求向上取整到 order 12，即 4096 页。这是用于比较的假设，实际帧池要从每个 plane 的 sizeimage、stride、页对齐以及队列 mem_ops 开始计算。本版 ISP 将 hw_dev->mem_ops 设为 vb2_cma_sg_memops；相邻代码还检查有无 MMU 和预留内存。仅凭函数名不能认定该次申请走了哪个分支。

<Sdk id="isp-buffer-allocator" />
<Sdk id="cma-allocate" />

CMA 跟踪特定区域的可用范围。看 cma_alloc 的 count（页数）与 align（页对齐阶数），先找符合对齐的位图片区间，再看普通路径怎样调用 alloc_contig_range。区域中暂住的可迁移页可能需要搬走；迁移受阻时，即使总空闲字节很多，所选范围也可能取不到。回收可释放合适的页，迁移或规整可改变页的布局，各自解决的问题不同。

若 REQBUFS 报 ENOMEM，先保留请求数量、协商后的 plane 长度、驱动实际返回数量及同一时段日志。再检查实际分配路径、DMA 地址掩码、设备可寻址范围、IOMMU 与预留区。若证据显示走离散页加映射的路径，就应单查页申请和设备映射在哪一步返回错误。CmaFree 的一个数不足以给故障归因。

## 3.9 一个 note_file 释放了，Slab 为什么还在？ {#slub}

翻开便笺实现，用两条线分别记**驱动拥有对象**和**分配器拥有页**的时间。note_open 在进程上下文执行 kzalloc，取得一份清零后的结构体，将地址保存到 file->private_data；最后一次 release 再 kfree。同一打开的 dup 会延长这份对象的寿命。[便笺驱动完整实现](char-driver.md#misc)

~~~bash
rg -n 'kzalloc|private_data|kfree' learning-site/examples/char/rvnote.c
rg '^(Slab|SReclaimable|SUnreclaim):' /proc/meminfo
~~~

小尺寸 kmalloc 请求通常落入合适的大小档。SLUB 把从页分配器取得的页组织为 slab，并在其中安排多个满足对齐要求的槽。举例来说，若某次 100 字节请求进入 128 字节档，单个槽有 28 字节未用于该请求；真实档位和可用空间还要看架构、配置及调试元数据。kzalloc 在申请时另保证所请求范围清零，普通 kmalloc 无此约定。点开 do_slab_free，观察释放如何先尝试更新对象空闲链。只要同一 slab 仍有活对象，这些页就不能整块还给伙伴系统；即使已经空出来，也可能为后续复用而保留。

<Sdk id="slub-object-free" />

| 放在谁的执行路径上 | 分配约束 | 失败时怎么设计 |
| --- | --- | --- |
| note_open 等可睡眠的进程上下文 | GFP_KERNEL 可进入直接回收并睡眠；调用者不能持禁止睡眠的锁 | 检查 NULL，返回 −ENOMEM，避免发布尚未就绪的私有状态 |
| 硬 IRQ 的快速完成路径 | 不能睡眠，GFP_ATOMIC 允许尝试使用部分保留资源，仍可能失败 | 优先在启动流时准备对象池，明确耗尽时是丢事件、复用还是报错 |
| 大块只供 CPU 使用的内核数据 | vmalloc 可提供连续内核虚拟地址，底层物理页可离散 | 若要给设备访问，需再核对 DMA API 与映射能力 |

### 怎么为“泄漏”这个猜测取证？

从稳定空闲状态开始记录，按固定次数 open、dup、关闭全部引用，再在相同静置时间取样，至少重复数轮。记录每轮成功打开数、最后释放数、仍持有的 fd、相关 cache 的活动对象和总槽数。/proc/slabinfo 的访问取决于系统权限，普通 kmalloc 档还混有其他驱动的对象。先看每轮结束后是否回到相近的活动对象数，然后才讨论是否需要按调用点配对分配与释放。

| 观察到什么 | 能解释什么 | 下一项能区分原因的检查 |
| --- | --- | --- |
| 首轮页占用升高，随后稳定复用 | 与缓存预热相容 | 增加轮次，对照对象申请与释放数是否平衡 |
| 每轮活动对象都增加 | 可能有会话未关闭、队列积压或释放遗漏 | 列出仍持有引用的路径，比较等长空闲窗口，按对象地址及时间配对 |
| 只看到全系统 Slab 的一次上升 | 同期所有内核用户都可能贡献 | 采集同负载的空白对照，再细分到具体 cache 和调用点 |

本轮 WSL 只读取系统计数，便笺的打开与卸载实验仍需匹配的隔离内核。面试时可以用这个例子解释监测工具为何要同时记录对象寿命、缓存水位及取证窗口。下一章把同一套引用思路用于打开文件与文件名。[文件系统与写回](storage.md)

## 延伸阅读　画三个地址和两个所有者

~~~text
用户虚拟地址 ──CPU 页表──▶ RAM 页 ◀──DMA 映射 / 可选 IOMMU── 设备 DMA 地址
应用访问权：DQBUF 后读取 → QBUF 后交还 → 设备写入 → 完成 → DQBUF
共享额外阶段：exporter 分配 → dma-buf fd → importer attach / map → 完成并解除引用
~~~

DMA 地址通过 DMA API 获取。缓存一致性由平台、映射类型和同步 API 共同处理，不能把用户指针交给设备。共享同一个 DMA-BUF 要兼顾生产者/消费者同步、引用寿命和 cache 可见性。`mmap` 能省去一次用户复制，但色彩转换、缩放、编码可能各有新表面。把“零拷贝”写进简历前，先展示哪两段确实共享同一对象以及追踪办法。[DMA-BUF 框架](https://docs.kernel.org/6.1/driver-api/dma-buf.html)

### 把一个 4K 内存数字解释完整

线性紧排 NV12 的 Y 平面每像素一字节，UV 以 2×2 共享，总计 `3840 × 2160 × 1.5 = 12,441,600` 字节。三块约 35.6 MiB，只是输出池的理论像素容量。实际用 `sizeimage`、每 plane 的长度、stride 和对齐；还应计入 ISP、编码参考帧、队列和其他进程。`/proc/meminfo` 的 `Slab`、`CmaFree`、`MemAvailable` 是不同口径，不能相加得出“应用用了多少”。

~~~bash
adb shell 'grep -E "^(MemAvailable|Slab|SReclaimable|SUnreclaim|CmaTotal|CmaFree|Dirty|Writeback):" /proc/meminfo'
adb shell 'cat /proc/buddyinfo'
~~~

**验收与追问**　停流后 CMA 没回到起点是否泄漏？做空闲→启动→稳定→停止→等待的多轮对照，检查谁还持 fd 和映射，明确哪些池会保留复用。缓冲离开相机后，还要经过文件系统和写回路径。[VFS、文件系统和写回](storage.md)
