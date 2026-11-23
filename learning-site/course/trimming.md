# 18　裁剪一个内核，怎样证明收益并保住相机

## 18.1 先在两个配置文件间做实验

目标是学会修改可回滚的输入、识别 Kconfig 的依赖结果。采用**关闭 IKCONFIG_PROC 的离线样例**，假设目的是移除运行时导出配置接口。本板学习环境还要用它核对配置，因此只操作临时目录。这个练习不会自动产生可观的镜像收益。

~~~bash
(
set -eu
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
k="$sdk/kernel-6.1"
base="$sdk/output/kernel-baseline"
work=$(mktemp -d)
cp "$base/normal/.config" "$work/.config"
cp "$work/.config" "$work/before"
export PATH="$base/host/usr/bin:$PATH" M4="$base/host/usr/bin/m4" BISON_PKGDATADIR="$base/host/usr/share/bison"
cross="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"
"$k/scripts/config" --file "$work/.config" --disable IKCONFIG_PROC
make -s -C "$k" O="$work" ARCH=arm64 CROSS_COMPILE="$cross" olddefconfig
"$k/scripts/diffconfig" "$work/before" "$work/.config"
echo "$work"
)
~~~

预期读到 `IKCONFIG_PROC y → n`。若还有其他项，先比较工具链和原配置生成条件。`depends on` 限制一个符号可选的范围，`select` 可以由另一个符号反向启用，`olddefconfig` 会重新求解。`scripts/config` 修改某行成功不代表最后 .config 中保留了这个值。设为模块还要有加载器、模块文件和早期可达性。

本工作区离线实跑时，`scripts/diffconfig` 只列出 `IKCONFIG_PROC y -> n`。这个结果验证了配置变更范围。镜像大小和运行内存效果还要分别构建、部署和测量。

## 18.2 审一张相机的依赖图

~~~text
可启动 → 串口 / 存储 / 根文件系统 / init
板级设备 → OF / pinctrl / GPIO / clock / regulator / runtime PM
控制总线 → I2C core / rk3x / IMX415
像素管线 → DPHY / CSI / CIF / ISP / MMU / VB2 allocator / V4L2
业务功能 → rootfs 里的 RKAIQ、IQ、插件、编码器、文件系统
排错与恢复 → 日志、符号文件、备选启动介质和可用的调试接口
~~~

在 SDK `drivers/media/platform/rockchip/isp/Makefile` 和 Kconfig 中追具体 `CONFIG_*`，再用 sysfs driver 链接、媒体图与运行配置互证。`lsmod` 看不到 built-in。启动早期必须访问的块设备和文件系统若编成模块，必须有能在挂根前加载它们的 initramfs 等方案，否则构建成功也可能无法挂根。一个平台上没有出现驱动绑定，只能说明本次启动没有观察到，不能说明所有产品模式都不依赖它。

## 18.3 如何设计一次能写进简历的裁剪

| 阶段 | 实际动作 | 验收 |
| --- | --- | --- |
| A 基线 | 固定源码、编译器、配置和 DTB，保存镜像、符号、构建日志与恢复入口 | 记录 hash、Image 字节数、启动里程碑、内存和相机基线 |
| B 单变量 | 在独立输出目录只改一组有明确理由的符号，olddefconfig 后再 diff | 能解释直接和传递变化，构建成功，比较相同压缩/打包层次的文件 |
| B 设备回归 | 经确认的恢复方案下在实验系统验证 | 上电、根文件系统、ADB/串口、probe、第一帧、停流重开、业务链和负载窗口 |
| 再回 A | 恢复基线，重复控制场景 | 检查噪声、冷热启动和温度，报告变化范围与失败样本 |

Image 体积、vmlinux 调试符号大小、boot 分区占用、运行时可用内存和启动延迟分别测量，不能把删除符号文件的大小算作板端节省。运行内核未启用 `CONFIG_BPF_SYSCALL` 和 `CONFIG_KPROBES`。为了研究内存分配可以另外做“增加观测能力”的实验内核，并保留低开销对照。`HAVE_EBPF_JIT=y` 表示架构具备相关实现，不等于用户态可以调用 bpf 加载程序。

**复盘**　为何不一上来裁掉所有 tracing？故障复现时可能失去建立证据的接口。不同产品可有调试/发行两种配置，验收仍须在实际发行配置重测。下一节把诊断和相机整合为可分阶段开发的项目。[FrameScope](framescope.md)
