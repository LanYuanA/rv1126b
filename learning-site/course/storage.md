# 07　从录像文件名追到写回和持久化

## 7.1 用同一个 inode 看懂路径、fd 和生命周期

在 WSL 运行这个临时目录实验。预测删除目录项之后最后一次 read 会得到什么。

~~~python
import os, tempfile
with tempfile.TemporaryDirectory() as folder:
    name = folder + "/clip"
    with open(name, "w+b") as f:
        f.write(b"frame")
        f.flush()
        print("inode", os.fstat(f.fileno()).st_ino, os.stat(name).st_ino)
        os.unlink(name)
        f.seek(0)
        print("路径还在", os.path.exists(name), "已有引用能读", f.read())
~~~

dentry 描述名字与 inode 的关系。inode 描述文件对象及其元数据，挂载决定在哪个文件系统实例解释这些对象。已打开的 `struct file` 持有引用，fd 是当前进程访问这份 file 的索引。`unlink` 删除目录中的名字，旧描述符仍可读；最后的链接和活动引用消失后才满足回收条件。这解释了“录像已删、空间暂时没回来”的一种真实机制。先查哪个进程仍打开文件，再区分容器缓存和磁盘块。

## 7.2 write 成功以后，数据经过哪里

~~~text
编码输出 → muxer 组织容器 → 用户缓冲 → write → 文件页缓存（脏页）
    → 文件系统分配块并提交写回 → 块层请求 → 存储控制器 / 介质
fsync(fd) → 请求提交该文件必要的数据和元数据 → 等待结果或返回错误
~~~

录像走的是普通文件的写路径。`/dev/videoN` 的 ioctl 与普通文件的写回虽都经过 VFS，后续操作表不同。缓冲写返回通常意味着内核接受了数据。`fflush` 或 Python `flush` 将用户态缓冲交给内核。用了临时文件加 `rename` 做原子替换，若还要求掉电后的目录项持久，需要考虑文件 fsync、rename 和目录 fsync 及底层介质保障。

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'vfs_write|ksys_write' fs/read_write.c
rg -n 'vfs_fsync_range|do_fsync' fs/sync.c
rg -n 'ext4_sync_file' fs/ext4/fsync.c
adb shell 'cat /proc/mounts; cat /proc/diskstats | tail -10'
~~~

ext4 是阅读样例。先从板上挂载表确认录像实际写入哪种文件系统和哪种介质。日志文件系统用事务保护相应元数据，一般不能替代应用正确结束 MP4 封装。掉电后文件可见和视频可解码是两项验收。[Linux 6.1 ext4 fsync](https://github.com/torvalds/linux/blob/v6.1/fs/ext4/fsync.c)

## 7.3 录像停顿怎样排查

失败假设有三层。若 V4L2 EOF 序号连续、编码产出均匀但写队列持续增长，优先看写盘；若 `Dirty` 上涨且间歇停顿伴随 write/fsync 耗时增长，检查脏页节流和存储请求；若编码输出本身间歇突增，还应比对关键帧和 GOP。安排同输入依次写空 sink、正常介质，改变单项变量，采样队列高水位和尾延迟。只看平均 MB/s 会掩盖偶发的长尾。

**本节验收**　能说明 `write` 返回、`fsync` 返回、分段文件可播放各证明了什么。下一节从文件系统回到硬件，学习在它还没有节点时怎样声明一颗 sensor。[设备树与设备模型](devicetree.md)
