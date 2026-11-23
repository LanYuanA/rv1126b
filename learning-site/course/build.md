# 02　亲手读懂一次内核构建

## 2.1 用已有工具链生成独立输出

WSL 从工作区根目录执行。依赖是本工作区上一轮解包的 host 工具和 SDK 自带的 AArch64 GCC。步骤在 `output/kernel-baseline/textbook` 中生成候选产物，基线保存在 `normal`。先用 `df -h .` 估算空间，保留编译首条错误。候选屏幕 DTS 是否就是板上启动的那份，仍需核对。

~~~bash
(
set -eu -o pipefail
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
base="$sdk/output/kernel-baseline"
out="$base/textbook"
cross="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"
export PATH="$base/host/usr/bin:$PATH" BISON_PKGDATADIR="$base/host/usr/share/bison" M4="$base/host/usr/bin/m4"
test -x "$M4"
test -f "$base/host/usr/include/x86_64-linux-gnu/openssl/opensslconf.h"
mkdir -p "$out"
cd "$sdk/kernel-6.1"
args=(O="$out" ARCH=arm64 CROSS_COMPILE="$cross"
      HOSTCFLAGS="-I$base/host/usr/include -I$base/host/usr/include/x86_64-linux-gnu"
      HOSTLDFLAGS="-L$base/host/usr/lib/x86_64-linux-gnu")
make "${args[@]}" alientek_rv1126b_defconfig
make "${args[@]}" -j4 Image modules rockchip/rv1126b-alientek-mipi720x1280.dtb 2>&1 | tee "$out/build.log"
file "$out/vmlinux" "$out/arch/arm64/boot/Image" "$out/arch/arm64/boot/dts/rockchip/rv1126b-alientek-mipi720x1280.dtb"
)
~~~

## 2.2 沿 Kconfig → Makefile → ELF 读一遍

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'config VIDEO_IMX415' drivers/media/i2c/Kconfig
rg -n 'CONFIG_VIDEO_IMX415' drivers/media/i2c/Makefile ../output/kernel-baseline/normal/.config
~~~

Kconfig 声明选项、类型和依赖。defconfig 给出板型建议，生成的 `.config` 才是本次求解后的选择。Kbuild 的 `obj-$(CONFIG_VIDEO_IMX415)` 把选择映射为内建对象、可加载模块或忽略。`y` 时要在内核对象/符号中找驱动，`m` 时要考虑根文件系统中的模块、依赖和加载时机。主机还会编译并运行 dtc 等工具，设置 `CROSS_COMPILE` 无法解决 host 缺少头文件。

## 2.3 从第一次失败读构建日志

本项目曾因 host 缺 flex、bison、m4 及 OpenSSL 架构头文件而阻塞。遇到 `openssl/opensslconf.h` 时，先读失败命令开头究竟是 `HOSTCC` 还是目标 `CC`，再看缺失头在哪个架构目录。这里通过给 host 编译选项补本地路径修复，验证是完整构建退出码和三个产物。`tee` 会引入管道，`pipefail` 保留 make 的失败状态。上一轮基线已编译完成，新内核的启动行为仍需部署验证。

## 2.4 从内核产物回查 SDK 打包入口

~~~bash
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
rg -n 'RK_KERNEL_DTS_NAME|RK_KERNEL_MULTI_DTS' "$sdk/device/rockchip/.chips/rv1126b" | head -20
rg -n 'RK_KERNEL_DTS_NAME|boot.img|mkbootimg|mk-fitimage' "$sdk/device/rockchip/common/scripts/mk-kernel.sh" | head -25
ls "$sdk/device/rockchip/common/scripts"/{mk-rootfs.sh,mk-firmware.sh}
~~~

第一个命令会看到 auto-MIPI 和固定屏幕版本。auto 配置还能列出多个 DTB，这解释了为什么 build 目录里有一份 DTB 不能证明 bootloader 选了它。`mk-kernel.sh` 描述厂商如何组织内核相关产物，`mk-rootfs.sh` 与 `mk-firmware.sh` 分别是用户空间和固件阶段的入口。真正部署前应记录引导日志里所选配置、运行活动树、现有可恢复镜像与校验值，并核对板修订。仅修改 GStreamer 或 IQ 文件通常属于 rootfs/运行配置；仅修改 sensor 驱动需判断它是内建还是模块；修改引脚接线描述则需更新引导器实际加载的 DTB。这样才知道该重建哪一层。

**复盘**　两个 defconfig 的名字都含 RV1126B，如何选择？从运行板导出配置，与隔离目录生成的配置用 `scripts/diffconfig` 比较，随后核对 DTS 和硬件。配置零项差异仍允许编译器、补丁、引导器选择不同。下一节从一个能立即运行的字符设备进入内核。[fd 与字符设备](first-lesson.md)
