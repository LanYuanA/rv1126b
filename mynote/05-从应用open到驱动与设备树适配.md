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

## 阅读地图：先沿图找阶段，再点源码

下面四张图是总体地图。图中 B/P/O/S/F/D 编号对应后面的可点击源码表，先找阶段，再点相应函数；无需一次读完全部文件。文件链接指向当前工作区绝对路径和已核对行号。源码基线为 `a04e4b3c96aaead0a6049d5d76416bc8ca3d93d1`；修改源码后行号可能变化，可用函数名重新搜索。普通 Markdown 阅读器是否支持点击后跳到指定行，取决于编辑器集成。

### 图 A：开发、启动、运行是三个阶段

```mermaid
flowchart TD
    A[硬件原理图与模组手册] --> B[板级 DTS/DTSI 和 sensor 驱动]
    B --> C[交叉编译：内核、DTB、必要模块]
    C --> D[按启动方案打包与部署，先确认权限和恢复]
    D --> E[上电：BootROM / loader / U-Boot 等启动链]
    E --> F[启动 Linux，传递 DTB]
    F --> G[图 B：解析硬件描述、匹配驱动并 probe]
    G --> H[图 C：应用打开视频节点并启动采集]
    H --> I[图 D：硬件帧完成，应用取得缓冲]
```

BootROM/loader/固件的具体组织、DTB 选择和启动参数要以当前启动配置核对；此图不声称已经反汇编或验证全部启动阶段。

### 图 B：上电后怎样发现并初始化摄像头

```mermaid
flowchart TD
    B1[B1/B2：start_kernel / setup_arch 读取并展开 DTB] --> B3[B3/B4：创建 SoC 设备并匹配控制器驱动]
    B3 --> B5[B5/B6：I2C 控制器 probe，注册 adapter]
    B5 --> B7[B7/B8：枚举 sensor 子节点，按 reg 创建 client]
    B9[B9/B11：注册 IMX415 驱动及匹配表] --> B10[B10：按 compatible 匹配 client 与 driver]
    B7 --> B10
    B10 --> B12[B12/B13：设备核心处理 pinctrl 等准备]
    B12 --> B14[B14/P1：I2C 核心调用 imx415_probe]
    B14 --> P2[P2：解析属性、时钟、GPIO、pinctrl 和电源]
    P2 --> P3[P3：执行上电动作与等待时序]
    P3 --> P4[P4/P5：通过 I2C 读取芯片 ID]
    P4 --> Q{读取成功且 ID 匹配？}
    Q -->|否| R[返回错误，清理资源，保留日志]
    Q -->|是| P6[P6：注册 V4L2 sensor subdev]
    P6 --> P7[P7：接收侧异步匹配媒体组件]
    P8[P8：ISP 注册视频输出节点] --> T[节点和链路分别验证]
    P7 --> T
```

**“发现”包含两层**：设备树让内核知道“预期在这里有一颗设备”；实际 I2C 读取并校验 ID 才验证该地址上的硬件是否符合驱动预期。它不是启动时自动扫描所有地址猜出摄像头型号。其他候选 sensor、第二个接口未连接和 probe 顺序另看板级策略。

图中不是全系统严格时序图：GPIO/CRU/pinctrl 等提供者各自初始化，可能触发资源依赖；ISP 注册 video_device 与 sensor 异步绑定不保证固定先后。节点创建或 open 成功都不能代替出帧验证。

### 图 C：应用 open 后，怎样请求第一帧

```mermaid
sequenceDiagram
    participant U as 应用 / 媒体库
    participant K as 系统调用 / VFS
    participant V as 字符设备 / V4L2
    participant I as RKISP / VB2
    participant P as CSI/CIF 等媒体管线
    participant S as IMX415 驱动
    U->>K: open，C 库可能转成 openat（O1/O2）
    K->>V: 按路径与设备号找到已注册字符设备（O3/O4）
    V->>I: v4l2_open 转发 rkisp_fh_open（O5/O6）
    I->>I: 文件上下文和管线电源引用（O7）
    I-->>U: 返回打开结果，成功得到 fd
    U->>I: ioctl 查询/配置、REQBUFS，mmap，QBUF
    U->>I: ioctl STREAMON（S1/S2/S3）
    I->>P: start_streaming / pipe.set_stream（S4/S5）
    P->>S: 经实际 subdev 链调用 s_stream（S6）
    S->>S: runtime PM、写模式/控制寄存器（S7/S8）
    S-->>P: sensor 启动后在 CSI-2 链路发送像素
```

图中的箭头表示控制关系，**不是每个箭头都代表 syscall**。系统调用发生在用户态进入内核的边界；进入内核后，V4L2、VB2、RKISP 与 sensor 之间主要是内核函数/回调调用。实际管线可能经中间子设备或其他分支，不能据示意图宣称 RKISP 永远直接调用 sensor。

### 图 D：已经曝光的像素怎样回到应用

```mermaid
flowchart TD
    U[应用 QBUF：空缓冲交给采集队列] --> H[驱动配置下一帧 DMA 目标]
    S[Sensor 输出 RAW 像素] --> C[CSI/DPHY/CIF 接收]
    C --> I[ISP 处理并输出目标格式]
    I --> H
    H --> M[硬件 DMA 写入采集缓冲]
    M --> IRQ[F1/F2：中断或后续完成处理]
    IRQ --> DONE[F3/F4/F5：更新序号/时间戳/有效长度，提交完成缓冲]
    DONE --> W[VB2 完成队列，唤醒等待者]
    W --> DQ[F6/F7：poll 或 DQBUF 获知可用缓冲]
    DQ --> READ[应用在 mmap 内存中访问数据]
    READ --> Q{仍继续采集？}
    Q -->|是| U
    Q -->|否| OFF[STREAMOFF、munmap、close，F8 释放引用]
```

不同模式可能采用提前完成、tasklet、workqueue 或其他处理分支。图 D 按普通 VB2 mmap 采集帮助理解，具体路径以模式和版本核对。共享 DMA、内存可见性与缓存同步也由相关框架/驱动管理，不能把 mmap 宣传成全链路必然零拷贝。

### 可以直接点开的源码表

B=启动/匹配，P=probe，O=open，S=推流，F=帧完成，D=资源与引脚。每个链接跳到一个起始行，不要求现在全文通读。

| 编号 | 代码入口（可点击） | 内核相对路径 |
| --- | --- | --- |
| B1 | [内核启动](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/init/main.c:939) | `init/main.c` |
| B2 | [ARM64 读取 DTB/展开设备树](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/kernel/setup.c:290) | `arch/arm64/kernel/setup.c` |
| B3 | [OF 创建设备入口](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/of/platform.c:517) | `drivers/of/platform.c` |
| B4 | [平台总线匹配](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/base/platform.c:1331) | `drivers/base/platform.c` |
| B5 | [I2C 控制器 probe](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/busses/i2c-rk3x.c:1923) | `drivers/i2c/busses/i2c-rk3x.c` |
| B6 | [I2C adapter 注册](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/busses/i2c-rk3x.c:2095) | `drivers/i2c/busses/i2c-rk3x.c` |
| B7 | [枚举 I2C 子节点](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/i2c-core-of.c:85) | `drivers/i2c/i2c-core-of.c` |
| B8 | [读 I2C reg 和 of_node](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/i2c-core-of.c:22) | `drivers/i2c/i2c-core-of.c` |
| B9 | [注册 sensor 驱动](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:3389) | `drivers/media/i2c/imx415.c` |
| B10 | [I2C 设备与驱动匹配](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/i2c-core-base.c:139) | `drivers/i2c/i2c-core-base.c` |
| B11 | [IMX415 OF 匹配表](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:3366) | `drivers/media/i2c/imx415.c` |
| B12 | [设备核心准备 pinctrl](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/base/dd.c:616) | `drivers/base/dd.c` |
| B13 | [默认 pinctrl 状态处理](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/base/pinctrl.c:21) | `drivers/base/pinctrl.c` |
| B14 | [I2C probe 分派](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/i2c-core-base.c:489) | `drivers/i2c/i2c-core-base.c` |
| P1 | [IMX415 probe](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:3163) | `drivers/media/i2c/imx415.c` |
| P2 | [获取时钟和 GPIO](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:3238) | `drivers/media/i2c/imx415.c` |
| P3 | [上电函数](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:1472) | `drivers/media/i2c/imx415.c` |
| P4 | [读取并校验 ID](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:3127) | `drivers/media/i2c/imx415.c` |
| P5 | [I2C 读寄存器](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:1408) | `drivers/media/i2c/imx415.c` |
| P6 | [注册 sensor 子设备](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:3319) | `drivers/media/i2c/imx415.c` |
| P7 | [CIF 异步图解析](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/cif/dev.c:2258) | `drivers/media/platform/rockchip/cif/dev.c` |
| P8 | [ISP 视频节点注册](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture.c:1888) | `drivers/media/platform/rockchip/isp/capture.c` |
| O1 | [ARM64 SVC 分派](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/kernel/syscall.c:201) | `arch/arm64/kernel/syscall.c` |
| O2 | [内核 open 实现](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/fs/open.c:1302) | `fs/open.c` |
| O3 | [VFS 路径打开](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/fs/namei.c:3802) | `fs/namei.c` |
| O4 | [字符设备 open](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/fs/char_dev.c:373) | `fs/char_dev.c` |
| O5 | [V4L2 open](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/v4l2-core/v4l2-dev.c:409) | `drivers/media/v4l2-core/v4l2-dev.c` |
| O6 | [RKISP open](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture.c:1004) | `drivers/media/platform/rockchip/isp/capture.c` |
| O7 | [管线电源引用](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/v4l2-core/v4l2-mc.c:543) | `drivers/media/v4l2-core/v4l2-mc.c` |
| S1 | [V4L2 ioctl 通用入口](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/v4l2-core/v4l2-ioctl.c:3433) | `drivers/media/v4l2-core/v4l2-ioctl.c` |
| S2 | [VB2 STREAMON 入口](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/common/videobuf2/videobuf2-v4l2.c:1078) | `drivers/media/common/videobuf2/videobuf2-v4l2.c` |
| S3 | [VB2 核心 STREAMON](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/common/videobuf2/videobuf2-core.c:2115) | `drivers/media/common/videobuf2/videobuf2-core.c` |
| S4 | [V35 采集回调](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture_v35.c:1596) | `drivers/media/platform/rockchip/isp/capture_v35.c` |
| S5 | [RKISP 管线推流](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/dev.c:385) | `drivers/media/platform/rockchip/isp/dev.c` |
| S6 | [sensor 推流入口](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:2530) | `drivers/media/i2c/imx415.c` |
| S7 | [写模式与启动输出](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:2487) | `drivers/media/i2c/imx415.c` |
| S8 | [I2C 写寄存器](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:1358) | `drivers/media/i2c/imx415.c` |
| F1 | [V35 MI 中断处理](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture_v35.c:1851) | `drivers/media/platform/rockchip/isp/capture_v35.c` |
| F2 | [V35 帧结束处理](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture_v35.c:1046) | `drivers/media/platform/rockchip/isp/capture_v35.c` |
| F3 | [ISP 提交完成缓冲](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture.c:1815) | `drivers/media/platform/rockchip/isp/capture.c` |
| F4 | [完成 tasklet](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture.c:1785) | `drivers/media/platform/rockchip/isp/capture.c` |
| F5 | [VB2 完成与唤醒](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/common/videobuf2/videobuf2-core.c:1062) | `drivers/media/common/videobuf2/videobuf2-core.c` |
| F6 | [应用 DQBUF 分派](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/common/videobuf2/videobuf2-v4l2.c:1068) | `drivers/media/common/videobuf2/videobuf2-v4l2.c` |
| F7 | [取完成队列缓冲](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/common/videobuf2/videobuf2-core.c:1954) | `drivers/media/common/videobuf2/videobuf2-core.c` |
| F8 | [RKISP close 清理](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture.c:1026) | `drivers/media/platform/rockchip/isp/capture.c` |
| D1 | [板级 sensor 节点](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b-alientek.dtsi:493) | `arch/arm64/boot/dts/rockchip/rv1126b-alientek.dtsi` |
| D2 | [SoC I2C3 资源](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b.dtsi:2539) | `arch/arm64/boot/dts/rockchip/rv1126b.dtsi` |
| D3 | [I2C3 SCL/SDA 复用](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b-pinctrl.dtsi:653) | `arch/arm64/boot/dts/rockchip/rv1126b-pinctrl.dtsi` |
| D4 | [摄像头时钟引脚](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b-pinctrl.dtsi:25) | `arch/arm64/boot/dts/rockchip/rv1126b-pinctrl.dtsi` |
| D5 | [GPIO4 提供者](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b.dtsi:3982) | `arch/arm64/boot/dts/rockchip/rv1126b.dtsi` |
| D6 | [按名称解析 clocks](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/clk/clk.c:419) | `drivers/clk/clk.c` |
| D7 | [GPIO 属性解析](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/gpio/gpiolib-of.c:504) | `drivers/gpio/gpiolib-of.c` |
| D8 | [逻辑 GPIO 极性转换](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/gpio/gpiolib.c:2416) | `drivers/gpio/gpiolib.c` |
| D9 | [pinctrl 状态解析](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/pinctrl/devicetree.c:200) | `drivers/pinctrl/devicetree.c` |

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

源码阅读顺序：[ARM64 SVC 分派](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/kernel/syscall.c:201) → [内核 open 实现](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/fs/open.c:1302) → [VFS 路径打开](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/fs/namei.c:3802) → [字符设备 open](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/fs/char_dev.c:373)。先看各层输入输出，再读内部细节。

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

源码阅读顺序：[ISP 视频节点注册](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture.c:1888)注册回调 → [V4L2 open](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/v4l2-core/v4l2-dev.c:409)按回调转发 → [RKISP open](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture.c:1004)处理打开 → [管线电源引用](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/v4l2-core/v4l2-mc.c:543)管理管线电源引用。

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

源码阅读顺序：[V4L2 ioctl 通用入口](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/v4l2-core/v4l2-ioctl.c:3433) → [VB2 STREAMON 入口](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/common/videobuf2/videobuf2-v4l2.c:1078) → [VB2 核心 STREAMON](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/common/videobuf2/videobuf2-core.c:2115) → [V35 采集回调](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/capture_v35.c:1596)（版本示例）→ [RKISP 管线推流](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/platform/rockchip/isp/dev.c:385) → [sensor 推流入口](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:2530) → [写模式与启动输出](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:2487)。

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

### 4.1 帧完成源码：为何 DQBUF 有数据可取

读图 D 后依次点源码表 F1—F7。以 V35 普通完成分支为例：

1. `rkisp_mi_v35_isr()` 根据中断状态处理相应 stream，调用 `mi_frame_end()`；其他硬件版本有不同实现。
2. 帧结束处理中选择当前缓冲、填写 payload/sequence/timestamp，按模式走普通或 AI ISP/虚拟通道等分支。
3. 普通 VB2 分支会调用 `rkisp_stream_buf_done()`，把缓冲挂到完成列表并调度 tasklet；`rkisp_buf_done_task()` 再调用 `vb2_buffer_done()`。
4. `vb2_buffer_done()` 更新状态、处理内存完成操作，将 DONE/ERROR 缓冲加入完成队列，并 `wake_up(&q->done_wq)`。ERROR 缓冲不应当作正常图像。
5. `vb2_ioctl_dqbuf()` 调用 VB2 出队逻辑，把索引/有效长度/序号等交给应用。阻塞模式会等待完成条件；O_NONBLOCK 模式下暂时没有帧时可返回 EAGAIN，不能直接判定 sensor 故障。

这些是静态核对的具体分支；本次没有用 ftrace 验证帧是否恰好走了这套版本回调或每个中断。此前记录到连续 seq 和时间戳，证明用户态有完成帧可取，不能单独证明所有内部分支。

### 4.2 3A、ISP 输出与应用展示也在链路中

内核负责设备和缓冲机制，ISP 硬件执行处理；现有 RKAIQ 用户态 3A 服务则可通过统计/参数接口参与算法和控制更新。本次采帧保留了该服务，因此结论是“默认固件及现有用户态服务下可以出图”，不能简化成“只有 sensor 驱动就输出正确彩色照片”。

应用拿到 NV12 后还要知道分辨率、stride、颜色范围等，才能正确显示或转码。后续 JPEG、H.264/H.265 和文件封装属于其他处理阶段，既不由 open 完成，也不是把 NV12 扩展名改成 jpg。

### 4.3 停止和错误同样是链路的一部分

正常结束时 STREAMOFF 让队列和管线停止；sensor 的 s_stream(0) 写停止寄存器并释放运行期电源引用。具体是否立即断电取决于其他引用和 PM 策略。随后应用解除映射、close；RKISP release 中处理 VB2 文件资源并释放管线电源引用。不要关闭共享 3A 服务来代替自己的采集资源清理。

若应用异常退出，内核会关闭相关文件并执行 release，但这不是忽略正确错误处理的理由。后续应以反复启停、失败退出和资源对照验证清理，不在本篇未测试时声称“绝无泄漏”。

## 5. 设备树、probe 与引脚为什么在此之前就能对应

### 5.1 控制器和 sensor 各有自己的驱动与 probe

先对照 [I2C 控制器 probe](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/busses/i2c-rk3x.c:1923)和 [IMX415 probe](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c:3163)：它们操作的设备对象和硬件不同。然后看 [枚举 I2C 子节点](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/i2c-core-of.c:85)、[I2C 设备与驱动匹配](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/i2c-core-base.c:139)、[I2C probe 分派](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/i2c/i2c-core-base.c:489)如何把二者衔接。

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

### 5.1 补充：按 probe 函数的实际顺序读

点击源码表 P1 进入 `imx415_probe()`，按下面十步阅读，每一步问“输入在哪里、存到哪里、失败怎么办”：

| 步骤 | 读取/执行什么 | 建立的联系与失败线索 |
| --- | --- | --- |
| 1 | `devm_kzalloc()` 分配 `struct imx415` | 保存这颗 sensor 的资源、当前模式和状态；分配失败返回 ENOMEM |
| 2 | `of_property_read_u32/string()` 读取四项模组信息 | 属性保存到 module_index/facing/name/lens；缺失时报模组信息错误 |
| 3 | 读可选 HDR 设置、取得 endpoint 并解析 | 保存 bus_cfg，据 lane 数选择模式表；不是靠 compatible 自动选所有模式 |
| 4 | `devm_clk_get`、`devm_gpiod_get`、pinctrl 查找 | 由节点引用找到已注册提供者；先得到句柄，不等于已启用全部硬件 |
| 5 | `imx415_configure_regulators()` | 取得 dvdd/dovdd/avdd 的电源资源，结合实际板级供电解释 dummy regulator 日志 |
| 6 | `v4l2_i2c_subdev_init()`、controls 初始化 | 把 I2C client、subdev、sensor 操作表和控制处理关联起来 |
| 7 | `__imx415_power_on()` | 应用本驱动的 pinctrl/GPIO/时钟/电源和延时顺序，不能用属性名代替时序分析 |
| 8 | `imx415_check_sensor_id()` | 使用 client 的 adapter/address 发起 I2C 读；本次已实测读到 0xe0 |
| 9 | 建立 media entity/pad、命名、注册 subdev | 异步媒体匹配能找到 sensor；这不代表视频输出已经开始 |
| 10 | 配置 runtime PM，返回成功 | 后续管线电源引用、开始/停止推流可复用电源回调；具体状态变化还受引用与模式影响 |

这是正常路径导读。当前源码 `imx415_check_sensor_id()` 中还有 thunderboot 跳过 ID 检查的分支；不能对所有启动模式声称一定执行了硬件 ID 读取。本次默认固件存在 Detected imx415 日志，才有实际读取成功的证据。

失败时顺着 `goto err_power_off / err_free_handler / err_destroy_mutex` 等标签读清理。并非所有错误都致命：例如本实现 GPIO 获取失败会打印警告，而时钟获取失败会返回错误。把每项 API 的返回值与使用前检查连起来看，不能凭 devm 自动管理就推断上电和回退一定正确，也不据静态阅读宣称已测完所有错误分支。

### 把内核里的几个对象认清

| 对象 | 可以理解为 | 与本项目的关系 |
| --- | --- | --- |
| `device_node` | 一份硬件描述节点 | 来自展开后的设备树，供属性查询 |
| `i2c_adapter` | 一条能发 I2C 事务的控制器/总线接口 | 控制器驱动注册，持有控制器传输方法 |
| `i2c_client` | 某条 I2C 总线某个地址的设备对象 | 当前 3-001a，关联 adapter、地址和 sensor 的 device/of_node |
| `i2c_driver` | 能控制某类器件的代码与回调表 | 匹配后提供 imx415_probe、remove 等入口 |
| `struct imx415` | 这颗 sensor 的驱动私有状态 | 保存 clk/GPIO、cur_mode、controls 和内嵌 subdev |
| `v4l2_subdev` | 媒体链中的一个硬件功能组件 | sensor、ISP 等通过各自操作表参与管线 |
| `video_device` | 应用可以打开的一个视频接口 | ISP 输出、统计等节点用途不同，使用前应查询 |
| `struct file` / fd | 一次打开的内核上下文 / 用户态句柄 | open 同一设备可有多个 file；底层硬件和某些队列资源仍可能共享 |
| `vb2_queue` / buffer | 采集队列及其内存/状态 | 驱动填充图像、应用取帧的交接点，不是 I2C 设备对象 |

例如“这个 fd 对应哪个 sensor”不是简单做数字映射，而是沿 file → video_device/driver data → ISP stream/pipeline → 媒体子设备关系找到 sensor。`/dev/video23` 不等于 `imx415_23`，3-001a 的 3 也不等于 video3。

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

配置入口：[板级 sensor 节点](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b-alientek.dtsi:493)、[SoC I2C3 资源](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b.dtsi:2539)、[I2C3 SCL/SDA 复用](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b-pinctrl.dtsi:653)、[摄像头时钟引脚](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b-pinctrl.dtsi:25)、[GPIO4 提供者](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b.dtsi:3982)。解析入口：[按名称解析 clocks](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/clk/clk.c:419)、[GPIO 属性解析](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/gpio/gpiolib-of.c:504)、[逻辑 GPIO 极性转换](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/gpio/gpiolib.c:2416)、[pinctrl 状态解析](/home/lanyuana/work/rv1126b/atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/pinctrl/devicetree.c:200)。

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
