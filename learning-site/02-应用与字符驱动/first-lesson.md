# 2.3 VFS 中的路径、设备号与一次打开

<a id="io"></a>

从字节数与错误码开始，请读[2.1 应用文件 I/O 与 errno](file-io.md)。

<a id="svc"></a>

从异常入口和寄存器传参开始，请读[2.2 ARM64 同步异常与系统调用](arm64-syscall.md)。

## 2.3 同一路径打开两次，究竟共享什么？ {#vfs}

若只观察 fd 的整数值，很难知道哪两个读者会抢同一段数据。下面让 A、B 各打开一次普通文件，C 复制 A 的 fd。先在纸上写下 A、C、B 各读一个字节的预测，再对照已记录的实验结果。

| 操作后 | 读出 | A 与 C 的共同偏移 | B 的偏移 |
| --- | --- | --- | --- |
| A.read(1) | f | 1 | 0 |
| C.read(1) | r | 2 | 0 |
| B.read(1) | f | 2 | 1 |
| 关闭 A，再从 C 读 | a | 3，此时由 C 引用 | 1 |

这份对照采用无用户态缓冲的逐字节读取。进程的 fdtable 中 A 和 C 占两个槽位，指向同一份打开文件描述（内核中的 struct file）；B 有自己那份。三者通过路径引用同一个 inode。fork 后，子进程继承的 fd 也可引用父进程已经打开的 file。关闭一个槽位只丢掉相应引用，最后引用释放时才进入最终的文件释放路径。

### 把路径换成 /dev/null

~~~bash
stat -c '类型=%F 设备号(十六进制)=%t:%T inode=%i' /dev/null
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'path_openat\(|link_path_walk\(' "$k/fs/namei.c"
rg -n 'get_unused_fd_flags|do_filp_open|fd_install' "$k/fs/open.c"
~~~

本机显示字符特殊文件，设备号为 1:3。先从进程的挂载视图和起始目录解析路径。dentry 把名字与对应 inode 联系起来；若跨越挂载点还需要切换到对应挂载。最终字符设备 inode 的 i_rdev 保存主次设备号。打开期间 VFS 创建 file，字符设备核心根据设备号找到 cdev，再替换本次 file 的操作表，最后调用设备提供的 open。这里区分三个对象就够用：名字用于找到 inode，设备号用于定位驱动，fd 用于找到**本次打开**。

<Sdk id="vfs-path-open" />
<Sdk id="char-open" />
<Sdk id="open-install-fd" />

在 `do_sys_openat2` 里找到三行：`get_unused_fd_flags` 预留编号，`do_filp_open` 尝试打开，成功才 `fd_install`。失败时看它怎样归还预留的编号。于是 ENOENT 可以发生在查找路径期间，字符设备存在却没有对应 cdev 时还可能在 `chrdev_open` 得到 ENXIO。相同报错文本要结合实际系统调用和内核分支解释。

**复盘。** 同一主次设备号只能说明两次打开访问同一设备入口。驱动可在 open 中分配单次会话数据，也可让多个会话访问共享硬件。普通文件的偏移实验无法推出摄像头允许两个应用并行启动队列。下一节用本地可编译的便笺模块核对设备号、操作表与实例的真实关系。[模块与字符设备注册](char-driver.md)
