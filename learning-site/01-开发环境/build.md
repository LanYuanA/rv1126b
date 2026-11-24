# 1.6 编译、链接与目标板上的第一个 ELF

应用编译结束后，板端还需要哪些文件才能执行它？用后续查询视频节点能力的同一个 C 文件做对照。它调用 `open` 和 `ioctl`。这一节先在 WSL 看它们何时出现为符号，跟到板上运行的部分留给采集实验。

## 拆开一条 gcc 命令 {#elf}

在 WSL 项目根目录运行。每条命令都能单独重跑，文件放入已有的忽略目录。

~~~bash
src=learning-site/examples/querycap.c
lab=output/textbook-check/querycap-elf
tool="$PWD/atk_dlrv1126b_linux6.1_sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"
mkdir -p "$lab"
cc -E "$src" -o "$lab/host.i"
cc -S "$lab/host.i" -o "$lab/host.s"
cc -c "$lab/host.s" -o "$lab/host.o"
cc "$lab/host.o" -o "$lab/host"
"${tool}gcc" -Wall -Wextra -Werror "$src" -o "$lab/target"
file "$lab"/{host.o,host,target}
nm -u "$lab/host.o"
readelf -h "$lab/target" | rg 'Machine:|Entry point'
readelf -l "$lab/target" | rg 'interpreter'
readelf -d "$lab/target" | rg 'NEEDED'
"${tool}gcc" -print-sysroot
~~~

| 停在哪一步 | 看哪个文件 | 如果失败，从哪里查 |
| --- | --- | --- |
| 预处理 | `host.i` 展开头文件和宏，已经包含结构体声明 | 找不到 `linux/videodev2.h` 时检查**该编译器**的头文件搜索路径 |
| 编译 | `host.s` 是给主机 CPU 的汇编 | 类型或参数错误要回到报错的 C 表达式 |
| 汇编 | `host.o` 已有机器指令。符号表里 `U ioctl` 表示该对象引用了外部实现 | `readelf -h` 查看机器架构。链接输入必须能用于同一目标 |
| 链接 | `host` 有可执行入口；动态依赖由加载器在运行时解析 | 链接错误先核对参与链接的对象和库，运行时报缺库则查看目标根文件系统 |

这里的宿主产物为 x86-64，目标产物为 AArch64。目标程序请求解释器 `/lib/ld-linux-aarch64.so.1`，并声明对 `libc.so.6` 的依赖。sysroot 是交叉编译时寻找目标头文件和库的根；运行时内核会在**进程所在的根文件系统**解析解释器路径。因此文件明明存在，执行仍可能因缺解释器得到 ENOENT。静态链接会把所需静态库代码链接进程序，需要相应的目标架构归档库，产物体积和升级共享库后的行为也会改变。

### 用 /dev/null 区分构建与运行错误

~~~bash
output/textbook-check/querycap-elf/host /dev/null
echo "退出码=$?"
~~~

本次得到 `VIDIOC_QUERYCAP: Inappropriate ioctl for device` 和退出码 1。程序成功启动并打开字符节点，失败发生在能力查询。将参数换成不存在的路径，程序会停在 `open` 并给出该阶段的报错。若改用目标文件交给主机执行，行为还取决于主机有无模拟器；直接读 ELF 头即可验证架构。复盘时能解释三种失败就达到了本节目标：编译找不到头文件、加载器找不到依赖、设备拒绝 ioctl。

接下来可直接[跟一次上电到 PID 1](board.md#boot)。以下命令留给需要构建内核基线时查阅。

## 用已有工具链生成独立输出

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

## 沿 Kconfig、Makefile 和内建清单读一次 IMX415

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'config VIDEO_IMX415' drivers/media/i2c/Kconfig
rg -n 'CONFIG_VIDEO_IMX415' drivers/media/i2c/Makefile ../output/kernel-baseline/normal/.config
~~~

Kconfig 声明选项、类型和依赖。defconfig 给出板型建议，生成的 `.config` 才是本次求解后的选择。Kbuild 的 `obj-$(CONFIG_VIDEO_IMX415)` 把选择映射为内建对象、可加载模块或忽略。`y` 时要在内核对象/符号中找驱动，`m` 时要考虑根文件系统中的模块、依赖和加载时机。主机还会编译并运行 dtc 等工具，设置 `CROSS_COMPILE` 无法解决 host 缺少头文件。

<Sdk id="kconfig-defconfig" />
<Sdk id="imx415-kconfig" />
<Sdk id="imx415-kbuild" />

如果要确认当前源码仍能生成同样的默认配置，从 WSL 仓库根目录运行下面这段。`O=` 指向单独的目录，只生成配置所需的宿主工具和 `.config`。完整内核构建可沿用上一节。

~~~bash
(
set -euo pipefail
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
base="$sdk/output/kernel-baseline"
out="$PWD/output/textbook-check/rv1126b-config"
cross="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"
export PATH="$base/host/usr/bin:$PATH"
export BISON_PKGDATADIR="$base/host/usr/share/bison" M4="$base/host/usr/bin/m4"
make -s -C "$sdk/kernel-6.1" O="$out" ARCH=arm64 CROSS_COMPILE="$cross" alientek_rv1126b_defconfig
rg '^CONFIG_VIDEO_IMX415=' "$out/.config"
"$sdk/kernel-6.1/scripts/diffconfig" "$base/normal/.config" "$out/.config"
)
~~~

本次生成结果为 `CONFIG_VIDEO_IMX415=y`，`diffconfig` 没有输出，表示两份配置的选项相同。有输出时先读具体选项及其依赖。`diffconfig` 会打印差异内容，不能把进程退出码 0 当成两份配置相同的证据。

回到 WSL 的仓库根目录，逐项检查已有 `normal` 产物。看到 `modules.builtin` 中的 `imx415.ko` 路径时，核对同一次构建的 `.config` 和符号表再判断驱动放在哪里。清单以模块形式命名其条目，供工具识别哪些驱动已在内核内部。

~~~bash
base=atk_dlrv1126b_linux6.1_sdk/output/kernel-baseline/normal
rg '^CONFIG_VIDEO_IMX415=' "$base/.config"
rg '(^|/)imx415\.ko$' "$base/modules.builtin"
rg '[[:space:]]imx415_probe$' "$base/System.map"
file "$base/vmlinux" "$base/arch/arm64/boot/Image" \
  "$base/arch/arm64/boot/dts/rockchip/rv1126b-alientek-mipi720x1280.dtb"
~~~

预期 `CONFIG_VIDEO_IMX415=y`，清单里出现 `kernel/drivers/media/i2c/imx415.ko`，`System.map` 列出 `imx415_probe`。三条对应内建选择、内建索引和最终符号。若查看的是 `m` 配置，应进一步核对 `modules.order`、实际生成的 `.ko` 及该次内核的发布版本。外部字符模块的构建与匹配实验可沿用同一个输出目录。[编译便笺字符模块](../02-应用与字符驱动/char-driver.md)

## 从第一次失败读构建日志

本项目曾因 host 缺 flex、bison、m4 及 OpenSSL 架构头文件而阻塞。遇到 `openssl/opensslconf.h` 时，先读失败命令开头究竟是 `HOSTCC` 还是目标 `CC`，再看缺失头在哪个架构目录。这里通过给 host 编译选项补本地路径修复，验证是完整构建退出码和三个产物。`tee` 会引入管道，`pipefail` 保留 make 的失败状态。上一轮基线已编译完成，新内核的启动行为仍需部署验证。

## 从内核产物回查 SDK 打包入口

~~~bash
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
rg -n 'RK_KERNEL_DTS_NAME|RK_KERNEL_MULTI_DTS' "$sdk/device/rockchip/.chips/rv1126b" | head -20
rg -n 'RK_KERNEL_DTS_NAME|boot.img|mkbootimg|mk-fitimage' "$sdk/device/rockchip/common/scripts/mk-kernel.sh" | head -25
ls "$sdk/device/rockchip/common/scripts"/{mk-rootfs.sh,mk-firmware.sh}
~~~

第一个命令会看到 auto-MIPI 和固定屏幕版本。auto 配置还能列出多个 DTB，这解释了为什么 build 目录里有一份 DTB 不能证明 bootloader 选了它。`mk-kernel.sh` 描述厂商如何组织内核相关产物，`mk-rootfs.sh` 与 `mk-firmware.sh` 分别是用户空间和固件阶段的入口。真正部署前应记录引导日志里所选配置、运行活动树、现有可恢复镜像与校验值，并核对板修订。仅修改 GStreamer 或 IQ 文件通常属于 rootfs/运行配置；仅修改 sensor 驱动需判断它是内建还是模块；修改引脚接线描述则需更新引导器实际加载的 DTB。这样才知道该重建哪一层。

<Sdk id="sdk-multi-dtb" />

**复盘**　两个 defconfig 的名字都含 RV1126B，如何选择？从运行板导出配置，与隔离目录生成的配置用 `scripts/diffconfig` 比较，随后核对 DTS 和硬件。配置零项差异仍允许编译器、补丁、引导器选择不同。下一节从一个能立即运行的字符设备进入内核。[fd 与字符设备](../02-应用与字符驱动/first-lesson.md)
