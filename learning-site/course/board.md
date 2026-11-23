# 接手 RV1126B 与 IMX415

拿到板子时，先解决三个可以独立验证的问题。手上的模组接在哪个接口？眼前的命令在哪台机器运行？程序说“打不开”时，究竟是哪一次操作失败了？以下从第一路 IMX415 开始。手边只有 SDK 时，也能完成源码核对和文件实验。

## 1.1 认识板卡、模组与原理图 {#hardware}

### 从板级节点找出第一根线

在 WSL 项目根目录执行。第一条检索限定板型和第一颗 sensor，第二条追到 SoC 的管脚复用定义。先猜一下，在 sensor 节点中找不到 SCL、SDA 两个属性，该往上找父节点还是往下找 endpoint？

~~~bash
tree=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip
rg -n -A25 '^&i2c3 ' "$tree/rv1126b-alientek.dtsi"
rg -n -A7 'cam_clk0_pins:|i2c3m1_pins:' "$tree/rv1126b-pinctrl.dtsi"
~~~

父节点 `&i2c3` 选择 `i2c3m1_pins`。跟到 `rockchip,pins`，SCL 对应 `<4 RK_PA4 6 …>`，SDA 对应 `<4 RK_PA5 6 …>`。第一格是 GPIO bank，第二格是 bank 内的引脚，第三格选择复用功能，最后一格引用电气配置。两根线服务于整条控制总线。sensor 节点自己的 `pinctrl-0` 指向 `cam_clk0_pins`，这一组把 GPIO4_B1 复用为传感器输入时钟输出。两个同名属性处在不同节点，应沿各自的引用跟读。

<Sdk id="board-dts" />
<Sdk id="board-i2c-pins" />
<Sdk id="board-xclk-pin" />

~~~text
板上供电 → 模组电源轨
RV1126B → XCLK、复位及电源控制 → 模组
I2C3    ↔ SCL/SDA 控制总线     ↔ IMX415 寄存器
IMX415  → CSI-2 像素流 → SoC 接收端 → 采集/ISP → DDR 中的帧缓冲
存储介质 → 引导镜像与根文件系统             应用 → 编码后写入存储
~~~

DDR 存放正在处理的帧。应用可从内存中的缓冲取图，写录像文件才涉及持久存储。读到芯片 ID 只走控制总线，排线中传输 CSI 数据的差分对要单独核对。若 ID 正确而无帧，先留存 ID 证据，再检查出流和接收端。

### 把软件名字落到连接器上

先记录 PCB 丝印的板型与修订、相机连接器位号、模组丝印和排线触点朝向。打开**与板修订一致**的原理图，从连接器的一脚沿网络标签查到 SoC 或供电器件。若中间有电平转换、反相或跳线选择，在表里加上这一段。以下是本地 SDK 能预填的部分。

| 信号 | SoC 一侧与方向 | 到实物还要核对 |
| --- | --- | --- |
| SCL / SDA | 第一组分别为 GPIO4_A4 / A5。控制器产生时钟，数据线双向 | 原理图网络名、上拉电压、连接器脚号 |
| XCLK | GPIO4_B1 复用输出，接到模组时钟输入 | 连接器对应脚、模组允许频率 |
| RESET / POWER | GPIO4_A0 描述为低有效复位，GPIO4_A2 描述为高有效电源控制 | 有效电平经板上器件到模组后是否反转，实际电源轨与时序 |
| CSI 数据 lane | `data-lanes = <1 2 3 4>` 描述四条数据 lane，endpoint 引用接收端 | 模组与主板两端各对差分线的编号、极性、连接器脚号 |

`GPIO4_A4` 是 SoC 管脚名，无法直接推出排线第几脚。本工作区目前只有板卡资料入口，表中连接器脚号与 PCB 修订仍待实物和对应图纸确认。自己的接线记录要同时写“哪版原理图的哪一页”和“哪一个运行节点”，这样模组或板子换版后才知道要查哪里。[设备树属性及资源提供者](devicetree.md)

## 1.2 分清 WSL、串口、ADB 与目标机 {#terminals}

### 给每份输出标记执行位置

~~~text
WSL shell → uname                         → WSL 内核
WSL shell → ADB client → server → adbd → 板端 shell → 板端内核
串口终端  ↔ USB 转串口 ↔ 板上 UART        → 当前阶段的引导日志或 Linux 控制台
~~~

在 WSL 运行 `uname -m`，本工作区得到 `x86_64`。历史板端的 `adb shell uname -m` 为 `aarch64`。两次都可以在同一扇终端输入，区别在于谁执行 `uname`。串口程序只负责收发字符。看到 Linux 登录提示并登录后，输入的命令才由目标 shell 执行。只看到引导器提示符时，应先辨认所在启动阶段。

已连接设备时，在 WSL 先运行 `adb devices -l`。从输出选定状态为 `device` 的序列号，再执行下面的只读查询。第一行会提示输入刚刚看到的序列号。

~~~bash
read -r -p '目标板序列号：' serial
adb -s "$serial" shell 'uname -mr; cat /proc/sys/kernel/random/boot_id'
adb -s "$serial" shell 'tr -d "\000" < /proc/device-tree/model; echo; cat /proc/cmdline'
adb -s "$serial" shell 'cat /proc/mounts | head -12; ls /dev/media*'
~~~

`boot_id` 是本次启动的标识。同一台板先后取两段日志时，把它和板型、内核版本一起记下来。若两次 boot ID 不同，就不能直接用两份中断计数求这段时间内的增量。若想核对具体相机链，再保存同一次启动的活动树、运行配置和 media 拓扑。

### ADB 列表为空时，先判断查的是哪个服务

本项目遇到过 Windows 已识别 USB 接口，而默认查询没有设备的情形。第一种解释是设备未出现在 USB 传输层，第二种是终端连到了另一个 ADB server。已保存的排查记录显示 Windows server 监听 5038。在当时的 WSL 终端用 `adb.exe -P 5038 devices -l` 查到设备，这一对照解释了为什么改端口就能继续。复现查询时，后续的 `-s` 和 `shell` 同样要发给已选定的 server。换环境应以当地端口和设备列表为准。[ADB 的 client、server 与 daemon](https://developer.android.com/tools/adb)

串口是另一条观察通道。先核对接口电压域，共地后将转换器 TX 接板端 RX、转换器 RX 接板端 TX。端口号、波特率、数据位、校验和停止位按对应板卡资料设置。它们与 ADB 服务端口属于不同层次。现场若只有乱码，优先查串口参数和电平。若串口已有完整启动日志而 ADB 列表为空，继续查 USB、server 和板上的 adbd。这里尚无本次串口实测参数。

## 1.3 从一次失败读懂路径、权限和进程 {#files}

在 WSL **普通账户**的 Bash 里复制整段。临时目录中只有自己创建的文件。实验先构造一个悬空链接，再修复目标，最后只改变其模式位。运行前先预测，链接本身一直存在，哪一次读取会失败？

~~~bash
(
set -eu
export LC_ALL=C
lab=$(mktemp -d)
trap 'rm -rf -- "$lab"' EXIT
cd "$lab"
id
ln -s sample current
readlink current
if cat current; then exit 1; else echo "missing status=$?"; fi
printf 'frame\n' > sample
chmod 600 sample
stat -c '%A %u:%g %n' sample current
cat current
exec 3<current
readlink "/proc/$BASHPID/fd/3"
chmod 000 sample
if cat current; then exit 1; else echo "denied status=$?"; fi
cat <&3
exec 3<&-
chmod 600 sample
cat current
)
~~~

| 现象 | 为什么会发生 | 如何区分和复测 |
| --- | --- | --- |
| `No such file or directory`，`missing status=1` | `current` 保存了目标名 `sample`，此时目录里还没有这个目标 | `readlink current` 仍打印 `sample`。创建目标后同一条 `cat current` 成功 |
| `Permission denied`，`denied status=1` | 目标已存在，模式 `000` 使普通进程新打开它时缺少读权限 | `stat` 查看模式和属主，`id` 查看调用者身份。恢复 `600` 后再次读取成功 |
| 仍能用 `cat <&3` 读到 `frame` | fd 3 在权限改变前已成功打开。shell 把该打开文件作为 cat 的标准输入 | `/proc/$BASHPID/fd/3` 属于当前 shell，能看到它指向的目标。关闭后再次按路径打开要重新检查权限 |

这里两个失败的 **shell 退出码都为 1**，错误原因却不同。stderr 是 `cat` 对系统调用错误的解释。把 stderr 和退出码一起保留，再核对失败发生在路径解析、权限检查还是设备操作。`stat` 中权限分为属主、组、其他用户三组。目录的执行位影响能否穿过该目录查找子项；排查真实路径时可用 `namei -l 路径` 逐级看。挂载位置可用 `findmnt -T 路径` 核对，同一个路径字符串在 WSL 与板端可能落到不同文件系统。

<Sdk id="board-open-check" />
<Sdk id="board-proc-fd" />

换成 `/dev/video23`，先记执行账户、设备节点和完整报错。若 `open` 成功而随后 `VIDIOC_DQBUF` 失败，此时已走过了节点打开阶段，应该记录 ioctl 名称、errno 和队列状态。把应用 stderr 附在同一启动的内核日志旁，按发生时间查对应驱动消息。节点编号会随固件变化，先用 `v4l2-ctl --list-devices` 对照本次枚举结果。[从应用 fd 追到驱动](first-lesson.md)

## 附录　离线复盘一次原厂启动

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

### 在源码里对照三个启动标志

`head.S` 的 `primary_entry` 保存引导参数并建立早期执行环境，后续经 `__primary_switched` 进入 `start_kernel`。沿 `init/main.c` 读到 `kernel_init_freeable`，可找到等待初始化并在适用分支调用 `prepare_namespace` 的位置。最后回到 `kernel_init` 看怎样尝试执行 init。存在可用的 initramfs 入口时，根文件系统切换可以交给早期用户态处理。

<Sdk id="arm64-entry" />
<Sdk id="start-kernel" />
<Sdk id="prepare-root" />
<Sdk id="kernel-init" />

**复盘。** 只拿到 `Linux version` 和 `Machine model` 时，能确认当前板子使用的是你刚编译的 DTB 吗？这两条只给内核版本字符串与活动树中的板型。进一步应对照引导日志中的所选配置与活动树里的具体节点、属性，再结合构建产物记录。内核和设备树可以分别更新。[内核构建与产物](build.md)
