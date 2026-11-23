# 04　写一个字符驱动，再看相机为什么还需要子系统

## 4.1 驱动至少有哪几块

从 `/dev/null` 读取一个字节会得到 EOF。现在写一个更容易观察的设备：打开时得到一本空便笺，在同一个 fd 写一条消息，可以分两次读完。另一次 open 得到另一本便笺。这能检验你对“一次打开”和“整个设备”的理解。完整示例位于 `learning-site/examples/char`。

| 生命周期 | 本例对应 | 相机里对应的问题 |
| --- | --- | --- |
| 注册可访问接口 | `module_misc_device(note_dev)` | 谁创建 video node？由 V4L2/采集驱动管理 |
| 一次打开 | `note_open` 分配私有上下文 | 哪些属于本次打开，谁有权启动队列 |
| 操作表 | `.read / .write` 函数指针 | 框架把 ioctl 分派给格式或队列回调 |
| 关闭 / 注销 | `note_release` 与 misc 注销 | 单个文件的释放、设备解绑和卸载有不同生命周期 |

读 C 代码时先看结构体实例，再读右侧指针指向的函数。`file->private_data` 是可保存上下文的字段，`struct file *` 由 VFS 传入；`__user` 标出用户地址，用户传来的地址可能无效，也可能触发缺页。由此理解为什么要调用 `copy_from_user` 和为什么这里能用 mutex。

<<< ../examples/char/rvnote.c

**顺着一次写入读。** `src/count` 由用户传入，超过 128 字节返回 `-EMSGSIZE`。先复制到栈上固定大小的临时区，整条消息复制成功才持锁替换旧值，并重置本实例游标；第二次小块读从更新后的游标继续。`simple_read_from_buffer` 处理长度、用户复制和游标，到消息末尾返回 0。`release` 在这份打开文件的最后引用释放时收尾。`dup` 产生的 fd 共享这份实例。锁保护共享内容和游标。设计题：如果要让所有打开者看到同一条消息，状态要移到设备对象，还要重新定义谁消费消息和如何同步。

## 4.2 三种注册方法各承担什么

| 方式 | 建立路径 | 学习时观察什么 |
| --- | --- | --- |
| 传统 `register_chrdev` | 给一组 minor 注册同一 `fops`，动态申请时返回主设备号 | 老例子常配合手工 `mknod`。设备号预留范围和用户节点的创建是两件事 |
| 显式 `cdev` | `alloc_chrdev_region → cdev_init → cdev_add`；常配 `class_create → device_create` 暴露设备模型 | 适合管理多个实例。6.1 的 `class_create(THIS_MODULE, name)` 有两个参数。退出按已成功的阶段逐项撤销 |
| `miscdevice` | `misc_register` 复用 misc 主设备号，请求动态 minor，提供自己的 fops | 简单字符接口代码短。框架先找到对应 misc 实例，再调用这张表 |

看实际驱动时还会遇到两个时代的板级描述。较早的板文件可以在 C 中登记 `platform_device` 和 `platform_data`，提供 MMIO、IRQ 或 GPIO 编号。设备树把板级连接放到 DTS，由总线和驱动解析。**如何描述一块板**和**如何导出一个字符接口**是两道独立的选择题。IMX415 同时复用 I2C 与 V4L2，自己另注册一个 misc 节点会绕开应用已经使用的标准相机接口。[Linux 6.1 字符设备注册实现](https://github.com/torvalds/linux/blob/v6.1/fs/char_dev.c) · [misc 的二次分派](https://github.com/torvalds/linux/blob/v6.1/drivers/char/misc.c)

### 到两个真实驱动看注册和注销

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'chr_dev_init|memory_open|register_chrdev\(|device_create' drivers/char/mem.c
rg -n '__register_chrdev\(|cdev_add\(' fs/char_dev.c
rg -n 'alloc_chrdev_region|cdev_init\(|cdev_device_(add|del)|unregister_chrdev_region' drivers/iio/industrialio-core.c
~~~

回到 `/dev/null` 的实现。`chr_dev_init` 用 `register_chrdev(MEM_MAJOR, "mem", &memory_fops)` 登记一整类设备，通过 `device_create` 创建相应实例；`memory_open` 再利用 minor 找具体的设备操作。继续读 `__register_chrdev`，会发现旧接口内部同样取得 cdev 并调用 `cdev_add`，两种写法共享核心机制。

再看 IIO 的显式写法。在框架初始化时 `alloc_chrdev_region` 预留设备号；注册单个实例时 `cdev_init` 根据是否带缓冲或事件选择 fops，然后 `cdev_device_add` 把字符接口与相应 `struct device` 的生命周期联系起来。注销时先让接口停止接受新访问，再按引用生命周期释放实例。仅仅把 /dev 下的名字删掉，不会关闭早已打开的 fd。对照本例：只有一个入口和每次 open 的小块私有内存，misc 减少了设备号与设备模型样板代码。相机则复用 V4L2，格式、队列和子设备控制都有现成 ABI。

## 4.3 在 WSL 交叉编译，产物留在实验目录

先完成基线内核构建，确认 `normal/Module.symvers` 存在。在仓库根目录执行。`M=` 告诉 Kbuild 外部模块所在目录，`Kbuild` 中唯一一行是 `obj-m := rvnote.o`。

~~~bash
(
set -eu
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
lab="$PWD/output/textbook-check/char"
cross="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"
mkdir -p "$lab"
cp learning-site/examples/char/{rvnote.c,Kbuild} "$lab/"
test -f "$sdk/output/kernel-baseline/normal/Module.symvers"
make -C "$sdk/kernel-6.1" O="$sdk/output/kernel-baseline/normal" M="$lab" ARCH=arm64 CROSS_COMPILE="$cross" modules
file "$lab/rvnote.ko"
)
~~~

验收时看 `ELF 64-bit ... ARM aarch64`。`Invalid module format` 发生在加载阶段时，应对照运行内核版本、vermagic、符号版本和签名策略。编译通过能证明接口与本地构建树相容。隔离实验内核加载后再验证如下行为，本轮不把模块加载到原厂板。

~~~python
# 在已加载便笺模块且有节点访问权限的实验系统运行。
import os
a = os.open("/dev/rvnote", os.O_RDWR)
b = os.open("/dev/rvnote", os.O_RDWR)
try:
    assert os.write(a, b"frame") == 5
    assert (os.read(a, 2), os.read(a, 8), os.read(a, 1)) == (b"fr", b"ame", b"")
    assert os.read(b, 8) == b""
finally:
    os.close(b)
    os.close(a)
~~~

在允许加载且与构建完全匹配的隔离内核上，完整顺序是先 `uname -r` 并核对 `modinfo ./rvnote.ko`，再以具备模块权限的账户 `insmod ./rvnote.ko`。用 `ls -l /dev/rvnote` 和 `cat /sys/class/misc/rvnote/dev` 验证节点与设备号，运行上面的 Python 断言，待全部 fd 关闭后 `rmmod rvnote` 并核对节点退出。AArch64 模块已在 WSL 交叉编译通过。加载、运行断言和卸载仍待匹配的实验内核验证。

## 4.4 模块生成后，怎样检查它与构建树的关系

在 WSL 仓库根目录执行。交叉工具链中的 `readelf` 可以直接读取上一节生成的 `.ko`，包括模块元数据和需要内核提供的符号。

~~~bash
(
set -euo pipefail
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
base="$sdk/output/kernel-baseline/normal"
tool="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-readelf"
mod=output/textbook-check/char/rvnote.ko
cat "$base/include/config/kernel.release"
"$tool" -p .modinfo "$mod" | rg 'vermagic=|name='
"$tool" -Ws "$mod" | rg 'UND.*misc_(register|deregister)'
rg '[[:space:]]misc_(register|deregister)[[:space:]]' "$base/Module.symvers"
)
~~~

`kernel.release` 给出构建树的发布字符串。`scripts/mod/modpost.c` 生成的模块元数据引用 `VERMAGIC_STRING`，其中包含发布字符串和若干构建特征。`misc_register`、`misc_deregister` 在模块的符号表中是 `UND`，表示由内核解析。`Module.symvers` 中可查到相应导出记录。当启用 `CONFIG_MODVERSIONS` 时，还要核对符号版本。即使实际板端的 `uname -r` 与构建树相同，也只完成了发布字符串这一项核对。

<Sdk id="module-vermagic" />
<Sdk id="modpost-vermagic" />

本次交叉构建得到 `vermagic=6.1.141 SMP mod_unload aarch64`，两条 `misc_*` 符号都能在 `Module.symvers` 中找到。目标板能否加载仍待在匹配的实验内核上验证。

**面试追问。** `echo hello > /dev/rvnote` 后用另一个 `cat` 为何读空？两个命令分别 open，首个实例已经释放。状态归属可回读 `note_open` 与 `file->private_data`。设备异步通知应用时，还要追踪中断和等待队列。[IRQ、等待和调度](interrupts.md)
