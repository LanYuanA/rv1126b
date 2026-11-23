# 01　刚拿到开发板，先建立一份能回查的基线

## 1.1 在三个环境之间认路

桌面上有 WSL、板子和串口终端。WSL 负责读源码和生成 AArch64 文件。板子运行自己的内核和根文件系统。串口能看到部分发生在 adb 服务起来之前的信息。第一步先分别回答“命令在哪颗 CPU 上运行”和“我正在观察哪次启动”。从工作区根目录，在 WSL 执行下列只读查询。

~~~bash
pwd
uname -m
git -C atk_dlrv1126b_linux6.1_sdk/kernel-6.1 rev-parse HEAD
adb devices -l
adb shell 'uname -a; cat /proc/sys/kernel/random/boot_id'
adb shell 'tr -d "\000" </proc/device-tree/model; echo; cat /proc/cmdline'
adb shell 'cat /proc/mounts | head -12; ls /dev/media*'
~~~

`uname` 与 `adb shell uname` 查的是两处内核。`boot_id` 在同一次启动内可用于配对两份记录。历史基线是 Alientek RV1126B、aarch64、6.1.141。源码定位基于 `a04e4b3c96aaead0a6049d5d76416bc8ca3d93d1`。换版本后先用函数名搜索，再使用行号。现场若列出多块板，用 `adb -s 序列号 shell ...` 指定目标。列表为空先检查使用的 adb server 和端口，本项目曾通过 Windows 的 5038 服务连接。

## 1.2 谁先于 Linux 工作

~~~text
上电 → SoC 固化的启动代码 → 引导阶段建立可用内存、选择启动介质
     → 引导器准备内核和 DTB → AArch64 内核入口 → start_kernel
     → 内存、中断、调度和驱动初始化 → 挂载根文件系统 → PID 1 → 相机服务
~~~

这是阅读顺序。具体从哪个介质和分区加载、是否经过 initramfs、板上启用了哪些前级固件，需要对应启动日志和镜像布局。在已有日志里找内核命令行、根设备、挂载成功和 PID 1 的线索。若串口只显示引导器信息，先看加载目标和内核入口。若已有 `VFS: Unable to mount root fs`，内核已执行，应优先查 root 参数、存储控制器和文件系统驱动。

| 实物或文件 | 提供什么 | 判断依据 |
| --- | --- | --- |
| 模组、排线、板卡原理图 | 接口电源、引脚、lane 顺序、插座方向 | 确认具体板修订及电压，禁止凭同名芯片套图 |
| `Image` / `vmlinux` | 可引导的内核主体 / 带 ELF 信息供反汇编和定位 | `file`、架构、内核提交与构建配置 |
| DTB | 启动时向内核描述板上连接 | 比对活动树中的路径、属性与候选 DTB |
| 根文件系统 | 驱动以外的服务、设备管理、GStreamer 插件和 IQ 文件 | 查看挂载表、进程与可执行文件 |
| SDK 和恢复资料 | 重建同一输入、识别板型、恢复已知系统 | 保存候选和基线的文件名、哈希、恢复入口 |

## 1.3 拿不到图之前，要保存什么

新板日志按同一次启动记五项：板型、运行内核、配置、活动设备树、媒体拓扑。单存一张彩色图，不能回答哪条链路产出了它。先画出 sensor → 接收端 → ISP → video node，再给每一箭头留出一个可观测点。工作区的 `mynote/01` 保存构建基线，`04` 保存板级配置，`05` 有可点的本机代码行号。实验成绩写回这些主题。

## 1.4 离线复盘一次原厂启动

在 WSL 项目根目录执行。下面读取工作区以前保存的板端内核日志，可以先用它练习定位，不需要连板。没有这份本地产物时，可用表中的实测摘录做同样的判断。

~~~bash
log=output/camera-check/dmesg-before.log
rg -n 'Linux version|Machine model|Kernel command line|VFS: Mounted root|Run .+ as init process' "$log"
~~~

| 实测标志 | 它把排查推进到哪一步 |
| --- | --- |
| `1.570848`，`Linux version 6.1.141` | 已进入内核，版本字符串描述这次运行的镜像 |
| `1.575822`，`Machine model: Alientek RV1126B Board` | 内核读到了固件传入的板型描述。多个 DTB 可以共用这个字符串 |
| `1.633560`，`Kernel command line: storagemedia=emmc …` | 可以继续核对传递给内核的 `root=`、`rootwait` 与 console 参数 |
| `3.303258`，`VFS: Mounted root (ext4 filesystem) on device 179:6.` | 本次内核已挂载根文件系统，设备号用于与块设备记录对照 |
| `3.309361`，`Run /sbin/init as init process` | 内核正尝试执行 init。要证明用户态服务起来了，还需查看 PID 1 或后续服务日志 |

先找到最后一个明确完成的步骤。例如已看到挂载成功，但紧跟着出现 init 执行失败，优先检查根文件系统里的 init 路径及 ELF 解释器。若串口已经显示启动，而 ADB 没有设备，先从串口确认系统和 adbd 的状态，同时确认 WSL 查询的是哪个 ADB 服务。上面的日志由内核保存，从它开头看不到 U-Boot 属于正常现象。要判断引导器到底选择了哪个配置，需要串口的前段记录。

## 1.5 在源码里对照三个启动标志

`head.S` 的 `primary_entry` 保存引导参数并建立早期执行环境，后续经 `__primary_switched` 进入 `start_kernel`。沿 `init/main.c` 读到 `kernel_init_freeable`，可找到等待初始化并在适用分支调用 `prepare_namespace` 的位置。最后回到 `kernel_init` 看怎样尝试执行 init。存在可用的 initramfs 入口时，根文件系统切换可以交给早期用户态处理。

<Sdk id="arm64-entry" />
<Sdk id="start-kernel" />
<Sdk id="prepare-root" />
<Sdk id="kernel-init" />

**复盘。** 只拿到 `Linux version` 和 `Machine model` 时，能确认当前板子使用的是你刚编译的 DTB 吗？这两条只给内核版本字符串与活动树中的板型。进一步应对照引导日志中的所选配置与活动树里的具体节点、属性，再结合构建产物记录。内核和设备树可以分别更新。[内核构建与产物](build.md)
