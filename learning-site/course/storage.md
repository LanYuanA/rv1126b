# 一段录像从目录里的名字走到存储介质

假设应用每秒收到 30 帧压缩数据，写到一个临时文件，最后改名为正式录像。三个问题可以分别验证：删掉名字后，写入者还能操作文件吗？一次 write 成功后，还可能在哪里遇到错误？平均写得足够快，为什么队列还会积压？下面两个文件实验都在 WSL 项目根目录执行，只使用临时文件。

## 3.10 名字删了，为什么还能继续读？ {#unlink}

先确认实验目录落在哪个挂载上。Linux 从进程所见的挂载树解析路径，挂载点把一处路径连到某个文件系统视图，superblock 描述文件系统实例。同一实例可以从不同路径挂载。inode 标识文件对象，在同一时刻应连同设备标识一起比较；单独拿两个文件的 inode 号跨文件系统比较没有意义。

~~~bash
findmnt -no TARGET,SOURCE,FSTYPE -T "$PWD"
python3 - <<'PY'
from pathlib import Path
from tempfile import TemporaryDirectory
import os

with TemporaryDirectory(dir=".") as tmp:
    first = Path(tmp) / "clip"
    other = Path(tmp) / "second-name"
    with first.open("w+b", buffering=0) as f:
        f.write(b"frame")
        os.link(first, other)
        for name in (first, other):
            st = name.stat()
            print(name.name, "设备/inode", (st.st_dev, st.st_ino), "硬链接", st.st_nlink)
        first.unlink()
        print("删第一个名字", first.exists(), other.exists(), os.fstat(f.fileno()).st_nlink)
        other.unlink()
        print("再删第二个", first.exists(), other.exists(), os.fstat(f.fileno()).st_nlink)
        print("fd 指向", os.readlink(f"/proc/self/fd/{f.fileno()}"))
        f.seek(0)
        print("通过旧 fd 读取", f.read())
PY
~~~

两个名字起初对应同一个设备与 inode，硬链接数为 2。第一次 unlink 后另一个名字仍可解析，链接数为 1。第二次后两个名字都消失，fstat 仍成功，链接数为 0。已有 fd 经 struct file 保有文件引用，所以 seek 后仍读到 frame。进程退出或关闭最后一个相关 fd 后，还需考虑映射等活动引用；满足释放条件后，具体回收由文件系统完成。

~~~text
目录中的 clip ─┐
              ├─ 同一 inode ← 打开的 file ← 进程 fd
另一个硬链接 ──┘
unlink 改变左侧名字和硬链接数；close 归还右侧的打开引用。
~~~

<Sdk id="storage-unlink" />
<Sdk id="ext4-remove-name" />

看本版 vfs_unlink 如何检查目录和对象，再找 dir->i_op->unlink 分派给文件系统。ext4 的 __ext4_unlink 中可分别找到删除目录项、修改硬链接计数和对无链接 inode 的后续处理。需要定位录像删后空间没回升时，先在有权限的进程 /proc/PID/fd 中寻找带 (deleted) 的链接，记录设备号、inode、大小及持有者；再观察最后引用释放后的同一挂载可用空间。文件的逻辑长度、已分配块和整个挂载的空闲量是不同计数。确认板上录像目录时应查该路径所在的挂载，根分区为 ext4 无法证明 SD 卡或另一分区也用 ext4。

## 3.11 write、fsync 和录像封装分别完成什么？ {#writeback}

普通缓冲写把用户数据交给文件系统页缓存。页内容与存储内容不同时，内核将页标脏，之后由写回路径提交 I/O。写入速度若长期超过后台写回，写入者自己也可能被节流。下面给一个 4 MiB 样本计时。关闭 Python 文件缓冲，用 os.write 循环处理正的短写；单独计时文件 fsync，以及改名后父目录的 fsync。实验目录与上一节相同，临时内容在退出时清理。

~~~bash
python3 - <<'PY'
from pathlib import Path
from tempfile import TemporaryDirectory
import os
import time

payload = memoryview(b"F" * (4 * 1024 * 1024))
with TemporaryDirectory(dir=".") as tmp:
    partial, final = Path(tmp) / "clip.part", Path(tmp) / "clip.bin"
    with partial.open("xb", buffering=0) as stream:
        start = time.monotonic_ns()
        sent = 0
        while sent < len(payload):
            count = os.write(stream.fileno(), payload[sent:])
            if count == 0:
                raise RuntimeError("写入没有进展")
            sent += count
        accepted = time.monotonic_ns()
        os.fsync(stream.fileno())
        synced = time.monotonic_ns()
    partial.rename(final)
    directory = os.open(tmp, os.O_RDONLY | os.O_DIRECTORY)
    try:
        before_dir = time.monotonic_ns()
        os.fsync(directory)
        after_dir = time.monotonic_ns()
    finally:
        os.close(directory)
    assert final.stat().st_size == sent
    print("字节", sent, "write/fsync/目录fsync(ms)",
          [round(t/1e6, 3) for t in (accepted-start, synced-accepted, after_dir-before_dir)])
PY
~~~

本次 WSL 挂载为 ext4，写入 4,194,304 字节，write、文件 fsync、目录 fsync 分别耗时 3.741、9.316、1.557 ms。这些时间适用于本次主机挂载。一次样本能区分三个调用边界，但背景负载、日志提交时机和虚拟磁盘都会改变数值。即使 fsync 很快，也可能是必要写回已提前完成。理解数据去向时可以在源码里核对两处分派：

<Sdk id="ext4-buffered-write" />
<Sdk id="storage-vfs-sync" />
<Sdk id="ext4-file-sync" />

- 从 ext4_buffered_write_iter 找普通缓冲写进入通用写路径的位置。内核接受的字节数是调用者推进文件写入进度的依据。用户若用 fwrite，还有 libc 缓冲，fflush 才要求把其待写内容交给下层。
- 从 vfs_fsync_range 到 file->f_op->fsync，再看 ext4_sync_file 中的 file_write_and_wait_range、日志事务处理与条件性设备 flush。最后的写回错误也可能成为本次返回值。fdatasync 侧重数据及取回它必须的元数据；fsync 还要求同步该文件的其他相关元数据。检查返回值才能把成功与失败分开。

真正录像时，先让 muxer 完成该容器的尾部索引或分片，再排空用户缓冲，对最终内容执行文件同步，检查关闭结果，然后在同一文件系统内 rename，并按目录持久化需求同步父目录。若框架拥有 fd，应按其收尾接口安排这些步骤，避免在写尾部前就把同步当作完成。上面写的是固定字节，实验只能验证字节数与文件接口。

| 想证明的事 | 怎样验收 |
| --- | --- |
| 最终名字已可见 | 改名前后分别列所在目录，核对新路径对应预期文件 |
| 内容能播放到末尾 | 对真实分段做解封装和解码，检查末尾帧、持续时间、音视频时间轴及错误日志 |
| 故障恢复后仍能找到可用分段 | 明确文件系统、挂载和介质缓存条件，在授权的恢复测试中重新挂载并复验目录及内容；宿主的成功返回无法替代该测试 |

## 3.12 平均写入时间够短，队列怎么还会涨？ {#block}

文件系统将文件偏移映射为存储上的块范围。bio 描述提交的一次块 I/O 及涉及的内存段，块层可能合并、拆分或将多个 bio 组织成 request。驱动从队列取得请求并报告完成。日志事务、后台写回与设备队列都可能改变时序；一个 write 与一个硬件请求通常无法逐个对应。

<Sdk id="block-bio-submit" />
<Sdk id="block-request-start" />
<Sdk id="block-request-end" />

在 WSL 做确定性演算。生产者均匀送来 30 个等量数据块，帧间隔为 1000/30 ms，只有一个串行写者。每十个请求中有一个占用写者 120 ms，其余只占 4 ms。队列容量先设为无限，以便看清何时有丢帧风险。入队时统计的水位包含正在服务的那一项。

~~~bash
python3 - <<'PY'
from collections import deque
from math import ceil

ends = deque()
costs, waits = [], []
peak = 0
for frame in range(30):
    arrival = frame * 1000 / 30
    cost = 120 if frame % 10 == 0 else 4
    while ends and ends[0] <= arrival:
        ends.popleft()
    start = max(arrival, ends[-1]) if ends else arrival
    ends.append(start + cost)
    costs.append(cost)
    waits.append(start - arrival)
    peak = max(peak, len(ends))
p95 = sorted(costs)[ceil(len(costs)*0.95)-1]
print("平均服务/ms", sum(costs)/len(costs), "服务P95/ms", p95,
      "最大排队等待/ms", round(max(waits), 2), "在途峰值", peak)
PY
~~~

平均服务 15.6 ms，低于生产间隔，P95 却为 120 ms。首项完成前第 2、3、4 项已到达，在途峰值为 4，其中 3 项在等。若总缓冲容量只有 3 项，第 4 项到达时就要阻塞或按策略丢弃。平均吞吐能解释长期积压趋势，队列容量还得应对突发停顿。这里测量的是合成服务时间，实际录像还要区分编码输出突发和介质服务时间变化。

### 怎样用 diskstats 和时间线反驳一个猜测？

先查录像挂载对应的设备。下面只读 WSL 当前挂载和块设备计数，用于练习字段口径。在实际设备上从录像目标路径重新定位；若是 device mapper 等堆叠设备，记录观测层级，避免将上下两层相加。

~~~bash
findmnt -no TARGET,MAJ:MIN,FSTYPE -T "$PWD"
device=$(findmnt -no MAJ:MIN -T "$PWD" | xargs)
awk -v id="$device" '$1 ":" $2 == id {print $3, "完成写请求", $8, "写扇区", $10, "写累计毫秒", $11}' /proc/diskstats
~~~

取同一设备的前后两次快照，若设备身份稳定且计数未复位，窗口写吞吐可用“写扇区增量 × 512 / 窗口秒数”算 B/s。累计写毫秒增量除以完成写请求增量只能粗看平均值；零完成时不能做除法，跨窗口的在途请求也会影响解释。diskstats 既没有本应用的帧号，也不提供单请求 P95。若找不到对应行，先排查目标是否 tmpfs、网络文件系统或位于其他命名空间。

**排错记录怎么写。** 固定分辨率、帧率、编码参数、输入和队列上限，先记录 EOF 序号、编码输出字节、入队水位及每次 write/fsync 的同域时间。保留相同封装和数据量，比较消费相同编码输出的空 sink 与目标介质。若两组都在同一关键帧前开始积压，先查上游；若只有介质组写调用长尾且积压随后出现，再取对应设备的排队、发出、完成区间。块设备忙还可能来自其他进程。要把责任落到本分段，需对齐文件写回、目标设备和同一时间窗口，标出仍缺的关联。板端压力和掉电复验均留给选定窗口。

录像写者拿到的往往是编码器提供的缓冲。下一步回到上游，沿 DMA 映射、设备地址和共享 fd 核对谁有权使用那块内存。[缓冲地址与所有权](dma.md#ownership)
