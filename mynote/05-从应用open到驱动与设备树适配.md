# 05 从应用 open 到驱动与设备树适配

## 先看懂两条链，而不是把它们串成一条

**通常先有设备树解析、设备创建、驱动匹配和 probe，之后应用才能打开已经注册的视频节点。** open 并不是重新搜索 DTS、匹配 GPIO，再调用 sensor probe。

```text
启动/设备注册阶段：
DTB → 运行设备树 → 控制器驱动 → 创建 sensor 设备 → 匹配 sensor 驱动
                                                        ↓ probe
                                   获取资源 → 上电读 ID → 注册子设备
                                                        ↓
                         与 CSI/CIF/ISP 建立媒体关系、注册视频节点

应用使用阶段：
open 视频节点 → 系统调用 → VFS/字符设备 → V4L2 → RKISP open
ioctl 设置/查询 → 分配缓冲 → QBUF → STREAMON → 管线和 sensor 推流
DMA 写入图像缓冲 → 中断/完成处理 → DQBUF → 应用使用数据 → QBUF
```

视频节点可能在整条 sensor 链就绪前就注册，所以“存在 /dev/video23”和“open 成功”都不能单独证明摄像头可采帧。下面的调用图是依据本地 Linux 6.1.141 源码整理的主要路径，不是已经抓取的逐函数运行轨迹。

当前第一路已用原厂内核短时采帧成功。本篇解释原理并规划“如果新板尚未适配”的流程，不实际修改设备树、刷机或执行新测试。单项属性详解见 [04 IMX415 学习](04-IMX415适配与出图学习.md)。

## 1. 先用命令把当前对象对上（WSL）

在你普通 adb 已可用的终端执行，只读查询：

```bash
adb devices -l
adb shell 'v4l2-ctl --list-devices'
adb shell 'cat /sys/class/video4linux/video23/name'
adb shell 'cat /sys/class/video4linux/video23/dev'
adb shell 'ls -l /dev/video23'
adb shell 'readlink -f /sys/bus/i2c/devices/3-001a/of_node'
adb shell 'readlink -f /sys/bus/i2c/devices/3-001a/driver'
adb shell 'media-ctl -d /dev/media3 -p'
```

预期第一路输出名称为 rkisp_mainpath，sensor 绑定 imx415，媒体图显示 sensor 对应的 CIF/ISP 关系。video23、media3、3-001a 是本次已确认的编号，换固件后应重新查询。主次设备号以 dev 文件和 ls 输出为准，不写死 minor=23。

这些命令供用户复现；本篇没有重新执行板端查询，已有识别与拓扑证据在 02 的现场记录中。若 adb 不通，先处理连接，不继续以空输出推断摄像头故障。

## 2. 应用调用 open 后，怎样进入内核

应用代码常见写法是：

```c
int fd = open("/dev/video23", O_RDWR | O_NONBLOCK);
```

这是 API 示例，非完整采集程序。open 成功返回进程内的文件描述符 fd；失败通常返回 -1 并设置 errno。fd 是当前进程的句柄，不是引脚号、I2C 地址或设备树编号。

### 2.1 从 C 库到 AArch64 异常入口

应用调用的是 C 库封装。实际可能使用 openat 系统调用，而不是存在一个同名 open 系统调用；具体封装取决于目标 libc。本篇没有对板端应用进行 strace，因此不把具体库路径当成已测事实。

对于 AArch64 原生系统调用，用户态把系统调用号放入 x8、参数放入相应参数寄存器，执行 `svc #0`，由 EL0 同步异常进入 EL1 内核。这个“陷入”是受控的系统调用入口，不等于故障、也不一定会切换到另一个进程。

本地对应源码主干：

```text
arch/arm64/kernel/entry-common.c：el0_svc
  → arch/arm64/kernel/syscall.c：do_el0_svc
  → el0_svc_common / invoke_syscall
  → 按系统调用表分派到 openat/openat2 的内核实现
```

### 2.2 VFS 找路径、分配文件对象，再进入字符设备

本地 `fs/open.c` / `fs/namei.c` 的主要路径可概括为：

```text
openat 对应内核入口
  → do_sys_open → do_sys_openat2
  → 复制/校验用户传入的文件名，准备 flags，预留 fd
  → do_filp_open → path_openat → 路径解析/打开 inode
  → do_dentry_open
  → 对字符设备调用 chrdev_open
```

这里 `do_sys_openat2()` 是内部函数名；不能只看它就断言应用使用了 openat2 系统调用。

`/dev/video23` 是文件系统里的字符设备节点。其 inode 包含设备号，字符设备核心通过设备号找到已注册 cdev，并在 `chrdev_open()` 中替换文件操作表，调用对应 `.open`。**不是用文件名中的“video23”去匹配 DTS 的 compatible。**

成功后，`fd_install()` 把文件对象安装到进程 fd 表。后续 ioctl/poll/mmap/close 都可根据这个 fd 找回文件及其操作表。

## 3. V4L2 怎样转交给 RKISP，而非直接调用 IMX415 open

本次 `/dev/video23` 是 ISP 主输出节点，主要路径：

```text
fs/char_dev.c：chrdev_open
  → drivers/media/v4l2-core/v4l2-dev.c：v4l2_open
  → 对应 video_device 的 vdev->fops->open
  → drivers/media/platform/rockchip/isp/capture.c：rkisp_fh_open
```

为什么会到 RKISP？它注册节点前已经设置回调（同一文件中的关键赋值）：

```c
vdev->fops = &rkisp_fops;
vdev->ioctl_ops = &rkisp_v4l2_ioctl_ops;
video_set_drvdata(vdev, stream);
```

随后调用 `video_register_device(vdev, VFL_TYPE_VIDEO, -1)`。V4L2 注册字符设备并交由 devtmpfs/用户态设备管理机制形成 /dev 节点；具体设备节点管理方式以系统配置为准。

`rkisp_fops` 关键项：

```c
.open = rkisp_fh_open,
.release = rkisp_fop_release,
.unlocked_ioctl = video_ioctl2,
.poll = vb2_fop_poll,
.mmap = vb2_fop_mmap,
```

这是结构体成员摘录，不是完整定义。open/poll/mmap/ioctl 各自走不同回调，不能认为每次都调用 open。

`rkisp_fh_open()` 的核心工作：检查 probe 完成状态，调用 `v4l2_fh_open()` 建立本次打开的上下文，再调用 `v4l2_pipeline_pm_get()` 获取管线电源引用。**所以 open 通常不等于开始出帧，但它可能导致电源状态变化。**

IMX415 是另一个 V4L2 subdev，主要负责 sensor 控制；ISP 主输出是应用取图像的 video_device。打开 `/dev/v4l-subdev*` 的行为也不能直接等同于打开 `/dev/video23`。

## 4. 真正开始采集：ioctl、VB2、管线与 sensor

用户态 mmap 采集的典型顺序如下；实际应用可能由 RK 媒体库封装，但底层采用什么路径应结合实现核对：

| 操作 | 目的 |
| --- | --- |
| QUERYCAP / G_FMT | 查能力和当前格式 |
| 必要时 S_FMT | 设置受支持格式；会改变设备状态，需评估现有服务 |
| REQBUFS / QUERYBUF / mmap | 申请、查询并映射采集缓冲 |
| QBUF | 把空缓冲交给采集队列 |
| STREAMON | 请求开始流传输 |
| poll / DQBUF | 等待、取出已完成缓冲 |
| 使用数据后 QBUF | 把缓冲还回去供下一次采集 |
| STREAMOFF / 解除映射 / close | 停止并释放本次使用的资源 |

本地 ioctl 路径：

```text
应用 ioctl(fd, VIDIOC_STREAMON, ...)
  → ioctl 系统调用 / VFS 文件操作
  → V4L2 video_ioctl2 分派
  → rkisp_v4l2_ioctl_ops.vidioc_streamon = vb2_ioctl_streamon
  → VB2 的 streamon / vb2_core_streamon
  → 条件满足后调用队列 .start_streaming
  → 版本对应的 rkisp_start_streaming
  → dev->pipe.set_stream(..., true)
  → 通过实际管线里的子设备逐段开启采集
```

当前源码有 capture_v1x/v20/v21/v32/v35/v39 等实现。以 v35 为阅读入口可看到 `rkisp_start_streaming()` 调用 pipe.set_stream；实际设备选哪套回调要继续依据硬件版本初始化核对，不能因日志写着驱动 v03.02.00 就认定是 ISP32。也不是所有情况下在 STREAMON 当下立即调用 start_streaming，VB2 还受排队缓冲数等条件约束。

传感器端关键入口是 `imx415_subdev_video_ops.s_stream = imx415_s_stream`。这里通过 runtime PM 获取运行引用，执行 `__imx415_start_stream()`，后者写全局/模式寄存器、应用 controls，最后写控制寄存器启动输出。

寄存器最终由 `imx415_write_reg()` 经 `i2c_master_send(client, ...)` 发给 I2C 控制器，再由控制器硬件在选定的 SCL/SDA 引脚上产生事务。注意：**I2C 发的是寄存器控制；像素数据从 CSI-2 进入 DPHY/CIF/ISP，并通过 DMA 进入采集缓冲。** 图像不是经 I2C 或每次 DQBUF 临时从 sensor 复制过来。

帧结束后驱动把缓冲标记完成并唤醒等待者，DQBUF 取得缓冲描述与时间戳；mmap 方式下应用通过已映射内存访问数据。中断、完成和锁的更细实现留待后续单独跟读，不在此伪造完整逐函数栈。

## 5. 设备树、probe 与引脚为什么在此之前就能对应

### 5.1 控制器和 sensor 各有自己的驱动与 probe

| 对象 | 描述/匹配 | probe 的责任 |
| --- | --- | --- |
| I2C3 控制器 | `rv1126b.dtsi` 中 i2c@21120000，compatible 为 rockchip,rv1126b-i2c | `i2c-rk3x.c` 的 rk3x_i2c_probe 获取控制器资源、注册 adapter |
| IMX415 | I2C 控制器下 reg=0x1a、compatible=sony,imx415 | imx415_probe 获取 sensor 资源、上电读 ID、注册 subdev |
| GPIO/时钟/pinctrl/CSI/ISP | 各自设备树节点与驱动 | 注册提供者、控制器或媒体组件，供其他驱动使用 |

SoC 控制器节点通常通过 OF/platform 等机制建立设备；I2C 子设备则由 I2C 核心枚举。不是设备树中所有节点都直接变成 platform_device。

```text
I2C 控制器 probe 注册 adapter
  → of_i2c_register_devices 枚举可用子节点
  → 读取 reg 和节点引用，i2c_new_client_device 创建 client
sensor 驱动通过 i2c_add_driver 注册
  → I2C match 按 compatible / of_match_table 等匹配
  → 设备核心准备资源与 pinctrl
  → i2c_device_probe → imx415_probe(client, ...)
```

谁先注册不保证固定，资源提供者未就绪也可能延迟 probe。probe 是驱动接手设备时的初始化回调，不是应用每次 open 都调用一次。解绑、重新注册等情况下可能再次 probe，但不是本次教学默认操作。

### 5.2 驱动从哪里取回这个节点

client 的 device 保存 of_node。IMX415 probe 中：

```c
struct device *dev = &client->dev;
struct device_node *node = dev->of_node;
```

后续 `devm_clk_get(dev, "xvclk")`、`devm_gpiod_get(dev, "reset", GPIOD_ASIS)` 等以 dev 为入口，就能找到这个 sensor 节点及其资源引用。

| DTS 配置 | 查找路径 | 实际效果 |
| --- | --- | --- |
| clock-names=xvclk + clocks | 名称找到 clocks 第几项，再解析 CRU phandle 和时钟 ID | 取得 clk；后续 set_rate/prepare_enable 才设置频率并启用 |
| reset-gpios | reset 名称拼接属性，解析 gpio4 phandle、引脚偏移、极性 | 取得 GPIO 描述符；后续方向/逻辑值调用才产生 GPIO 操作 |
| pinctrl-names + pinctrl-0 | 状态名与配置组建立索引关系，解析 rockchip,pins | 选择状态时配置引脚复用与电气设置 |
| remote-endpoint | 解析对端 phandle，媒体异步匹配关联子设备 | 描述图像连接，不是直接给数据线写电平 |

### 5.3 从源码引脚名到硬件针脚，中间还差原理图

本板 SDK 配置的对应关系：

| 用途 | DTS 来源 | SoC 配置含义 |
| --- | --- | --- |
| sensor I2C 控制 | i2c3m1_pins | GPIO4_A4 用功能 6 作 SCL，GPIO4_A5 用功能 6 作 SDA |
| sensor 输入时钟 | cam_clk0_pins | GPIO4_B1 用功能 3，时钟由 CRU 提供 |
| reset | reset-gpios | GPIO4_A0，逻辑低有效 |
| power 控制 | power-gpios | GPIO4_A2，逻辑高有效 |
| 图像输入 | endpoint、lane 列表与 DPHY 节点 | CSI-2 数据 lane 接收关系，不是普通 GPIO 切换 |

上表来自本地 DTS/pinctrl 源码，不代表已经测量了每个引脚。要连到实际硬件还需：**SoC 引脚/球位资料 → 板级原理图网络名 → 连接器针脚 → 模组引脚定义**。GPIO4_A0 不是连接器“第 0 脚”，`3`、`6` 是本平台复用功能编码而非电压。差分极性、lane 排序和时钟对也需核对硬件与 PHY 支持。

## 6. 假设新板没有适配 IMX415：设备树实际怎么改

### 第 0 步：先确定现状，不直接粘贴节点

确认内核是否已有适用驱动和 Kconfig、板级 DTS 构建目标、SoC 资源定义、模组资料、原理图、接口接法、供电/时钟/复位及输出模式。sensor 没上电或时钟错误时，软件节点再完整也不能读出正确 ID。

当前驱动已存在且 CONFIG_VIDEO_IMX415=y。如果另一个内核没有该驱动，单独改 DTS 不能凭空实现寄存器配置、V4L2 操作和电源时序，需要另做驱动移植。

### 第 1 步：选择真正参与构建和启动的板级文件

本次候选 `rv1126b-alientek-mipi720x1280.dts` 包含 `rv1126b-alientek.dtsi`，后者再包含 SoC 的 `rv1126b.dtsi`。一般保留 SoC 通用资源定义，在实际产品板级 DTS/DTSI 配置连接与启用状态，避免无意影响其他板型。

先查：

```bash
cd /home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'rv1126b-alientek' arch/arm64/boot/dts/rockchip/rv1126b-alientek*.dts
rg -n 'RK_KERNEL_DTS_NAME|RK_KERNEL_CFG' ../device/rockchip/.chips/rv1126b/01_atk_dlrv1126b_automipi_defconfig
```

构建目标只是候选，需要再核对启动镜像实际携带和加载的 DTB；烧错文件或只改未被包含的 DTSI，不会生效。

### 第 2 步：启用正确 I2C，并添加唯一适用的 sensor 节点

**下面是基于本板已知配置的学习示例，不是可用于任意新板的通用 GPIO 表。当前板子已经有这些标签，不要重复粘贴。** 对假设尚无 sensor 节点的目标板，修改相应板级文件：

```dts
&i2c3 {
    status = "okay";
    pinctrl-0 = <&i2c3m1_pins>;

    imx415_0: imx415_0@1a {
        status = "okay";
        compatible = "sony,imx415";
        reg = <0x1a>;
        clocks = <&cru CLK_MIPI0_OUT2IO>;
        clock-names = "xvclk";
        reset-gpios = <&gpio4 RK_PA0 GPIO_ACTIVE_LOW>;
        power-gpios = <&gpio4 RK_PA2 GPIO_ACTIVE_HIGH>;
        pinctrl-names = "default";
        pinctrl-0 = <&cam_clk0_pins>;
        rockchip,camera-module-index = <0>;
        rockchip,camera-module-facing = "back";
        rockchip,camera-module-name = "default";
        rockchip,camera-module-lens-name = "default";
        port {
            imx415_out0: endpoint {
                remote-endpoint = <&csi_dphy_input0>;
                data-lanes = <1 2 3 4>;
            };
        };
    };
};
```

这个完整示例只覆盖 sensor 和父总线，**不是完整出图补丁**。I2C 的 default pinctrl-names 由 SoC 定义继承；若新板无该定义，需要一并补齐。

若已有同地址的其他 sensor 候选节点，先了解厂商自动识别机制和注册策略。为新产品选择受支持的单一节点时，需要明确禁用哪些不适用节点，不能留下同总线、同地址的活动设备冲突；也不能在当前已工作的 SDK 上盲目批量禁用。

`dvdd/dovdd/avdd-supply` 是否需要添加，取决于新板供电设计及驱动约定；有可控 regulator 时应连接到对应提供者，不能拿当前 dummy regulator 的行为作为所有板子的模板。reset/power 极性也以电路和驱动逻辑为准。

### 第 3 步：补 DPHY、CSI、CIF、ISP 的完整连接

传感器和接收端要互相引用。传感器端引用在上例，DPHY 端可查看本板的：

```dts
csi_dphy_input0: endpoint@1 {
    reg = <1>;
    remote-endpoint = <&imx415_out0>;
    data-lanes = <1 2 3 4>;
};
```

这是本地 `csi2_dphy0` ports 中的摘录，**不是能脱离父节点直接粘贴的补丁**。接着对照本板已有链路逐段启用/连通：

```text
imx415_out0 ↔ csi_dphy_input0
DPHY 输出 csidphy0_out ↔ mipi0_csi2_input
mipi0_csi2_output ↔ cif_mipi_in0
CIF 的 SDITF 输出 mipi_lvds_sditf ↔ ISP 输入 isp_vir0
```

本板涉及 `csi2_dphy0`、`mipi0_csi2`、`rkcif`、`rkcif_mipi_lvds`、`rkcif_mipi_lvds_sditf`、`rkcif_mmu`、`rkisp`、`rkisp_mmu`、`rkisp_vir0` 等配置。资源和父节点是否已启用需要检查完整继承关系；不要给未知的 PHY/电源域/中断填猜测值。

这里 endpoint 的 reg 表示端口/端点编号，与 sensor 的 I2C reg、控制器的 MMIO reg 语义不同。相同属性名的含义由所在 binding/父总线决定。

### 第 4 步：核对驱动约定，先静态检查再编译

检查以下项目：引用标签是否存在、两端是否对应、GPIO/时钟宏是否来自正确头文件、lane 是否匹配、必填模组属性是否齐全、同地址节点是否冲突、电源模型和状态名称是否与驱动一致。

本板已有的 default 与驱动 camera_default/camera_sleep 名称差异见 04。不能简单改名来消除日志；要考虑设备核心默认选择及驱动显式状态路径，并验证启动、关闭与恢复行为。

使用 [03 编译复现指南](03-交叉编译原理与构建排错.md) 的工具环境编译。若只学习 DTB 构建，可在已准备好本地依赖的 WSL 执行：

```bash
(
set -e
cd /home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk
sdk="$PWD"
base="$sdk/output/kernel-baseline"
out="$base/dt-study"
cross="$sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"
export PATH="$base/host/usr/bin:$PATH"
export M4="$base/host/usr/bin/m4"
export BISON_PKGDATADIR="$base/host/usr/share/bison"
cd "$sdk/kernel-6.1"
make O="$out" ARCH=arm64 CROSS_COMPILE="$cross" alientek_rv1126b_defconfig
make O="$out" ARCH=arm64 CROSS_COMPILE="$cross" \
  rockchip/rv1126b-alientek-mipi720x1280.dtb
ls -lh "$out/arch/arm64/boot/dts/rockchip/rv1126b-alientek-mipi720x1280.dtb"
)
```

这段是新学习目录的计划命令，本轮只检查语法，没有执行或声称该目录构建成功。每次运行会恢复该目录默认配置；已有配置实验应另存。通过 DTB 编译只说明生成成功，不能证明板级引脚、供电和时序正确；驱动也改动时还需重编内核/模块。

### 第 5 步：准备具体部署和恢复，再请求确认

先确认分区、boot/FIT 等打包格式、镜像来源、新内核与模块关系、当前备份和串口恢复方法。设备树可能在镜像中或由 bootloader 选择，不是随意复制到 /boot 就生效。

本项目约定部署涉及重启/刷机时必须先确认具体操作。此处不提供猜测的 dd/升级写入命令，也不执行部署。需要时先把可 review 的打包产物与恢复方案准备齐全。

### 第 6 步：按证据分层验收

| 检查层 | 应得到的证据 | 失败先检查 |
| --- | --- | --- |
| 新配置生效 | 运行设备树属性与预期差异一致 | 构建目标、镜像打包、bootloader 选择是否正确 |
| I2C 设备创建 | 对应的 sysfs client/of_node | 控制器状态、子节点是否可用、reg 和地址冲突 |
| 驱动绑定/probe | driver 链接、相关日志 | 驱动是否编入/加载、compatible、资源与延迟 probe |
| ID 校验 | 正确 ID 检测日志 | 供电/时钟/复位、I2C 引脚与地址、返回错误 |
| 媒体链路 | sensor/CSI/CIF/ISP 实际拓扑 | endpoint、接收端就绪和异步绑定 |
| 输出采集 | 有限帧、字节数、时间戳、可查看图像 | 格式、缓冲、ISP/3A、CSI 接收错误 |
| 回归 | 反复启停、资源恢复及实际目标功能 | 电源管理、时序、共享资源和异常清理 |

probe 失败时 client 未必消失，节点存在但 driver 链接缺失是有价值的区别；反之匹配后也可能在 probe 内失败。不要用一个“摄像头不工作”覆盖全部层次，也不要先用 I2C 扫描/寄存器乱写代替上电和日志分析。

## 7. 本轮成果、限制及后续阅读方式

本轮只读核对 SDK 里的系统调用/VFS、V4L2、RKISP、I2C、sensor 和 DTS/pinctrl，完成两条链路及首次适配操作说明；没有新增应用程序、动态抓栈、修改 DTS 或执行新板适配。已出图事实来自此前默认固件测试，不能在简历写成“从零完成 sensor 移植”。

下一轮建议先读第 1—3 节，用实际节点和源码确认 open 路径；理解后再进入第 5—6 节的 probe 和适配流程。文档完整列出流程不等于本轮要全部执行。

### 本地源码导航（函数名优先）

| 内容 | 内核相对路径 |
| --- | --- |
| 系统调用异常与分派 | arch/arm64/kernel/entry-common.c、syscall.c |
| open/VFS/字符设备 | fs/open.c、fs/namei.c、fs/char_dev.c |
| V4L2 open 与注册 | drivers/media/v4l2-core/v4l2-dev.c |
| ISP open/ioctl/注册 | drivers/media/platform/rockchip/isp/capture.c |
| 版本化的采集启动 | drivers/media/platform/rockchip/isp/capture_v35.c 等 |
| VB2 队列状态 | drivers/media/common/videobuf2/videobuf2-core.c |
| I2C 控制器 | drivers/i2c/busses/i2c-rk3x.c |
| I2C 枚举/匹配/probe | drivers/i2c/i2c-core-of.c、i2c-core-base.c |
| sensor 资源、ID、推流 | drivers/media/i2c/imx415.c |
| SoC/板级/引脚配置 | arch/arm64/boot/dts/rockchip/rv1126b.dtsi、rv1126b-alientek.dtsi、rv1126b-pinctrl.dtsi |

例如在内核目录执行 `rg -n 'rkisp_fh_open|rkisp_fops|video_register_device' drivers/media/platform/rockchip/isp/capture.c` 即可找到相关行。各项依据为本地版本源码；本篇没有套用其他 SoC 的接口或寄存器值。
