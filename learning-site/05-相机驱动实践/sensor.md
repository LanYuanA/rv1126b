# 从 IMX415 输出的 RAW 追到 ISP 的输入端

读到 ID 只走了 I2C。要判断第一帧在哪一段消失，接下来分别观察承载信号的线、线上传的包、接收端的路由和内核发布的媒体图。以下以[四 lane 线性模式](sensor-bringup.md#mode-card)为起点，WSL 命令在工作区根目录执行。

## 5.5 D-PHY 的线能送下这一帧吗？ {#dphy}

本版 imx415_g_mbus_config 报告 CSI2_DPHY，并从已解析的固件配置取 num_data_lanes。D-PHY 使用差分时钟对和数据对。低功耗状态用于链路状态控制，高速状态以差分信号承载数据。发送端由低功耗转入高速时，接收端需要在规定窗口内稳定接收。I2C 的 SCL 和模组的 XVCLK 都无法代替这条高速时钟。

<Sdk id="sensor-bus-report" />

驱动从解析结果报告总线类型及 lane 数。DTS 则提供这份输入的一个来源。

<Sdk id="board-dts" />

| 模组到 SoC 接收端 | 软件能核对什么 | 电气验证还缺什么 |
| --- | --- | --- |
| 时钟差分对 CLK± | 总线类型、模式的 link frequency | 本板修订的脚号、极性、工作时的波形 |
| 数据差分对 D0± 到 D3± | 两端 data-lanes 的数量与排列，本例为 1、2、3、4 | 排线走向、两端实际映射、端接及信号质量 |
| 输入参考时钟 XVCLK | 模式表要求的频率与框架选路 | 模组端幅值和频率，属于另一条低速参考时钟线路 |

先算下界。只计算 sensor 模式有效区域，每像素一个 10 位 Bayer 样本，标称每秒 30 帧。另一侧按模式表菜单的 446 MHz 估计双边沿传输能力。

代入上面模式，像素有效载荷为 2.541 Gbit/s，每 lane 平均 635.2 Mbit/s，约占名义 892 Mbit/s 的 71.2%。

这是持续有效像素的平均量与名义传输能力的对照。包头、校验、发送窗口、嵌入行和高速状态切换都会影响可用时间，平均值不足以验证余量。ISP 输出的 3840×2160 NV12 是另一处的数据量，不能拿 NV12 字节数给 CSI 输入配速。

另一个 QCS8550 项目中的 C-PHY 用三线组编码；这里的 D-PHY 计算用了差分数据 lane 和双边沿。一项名为 swing 的设置要查提供者、单位、档位和适用模式；阻抗要分清走线阻抗、端接与寄存器编码；RAW bit 数是像素位深。T3、EPD、GNSS 等词目前缺原字段路径、芯片/模组型号、PHY 版本和上下文，不能据此推出本板寄存器值。可复用的方法是先固定模式与线缆、统计错误基线，再按硬件资料验证一个变量。

## 5.6 RAW10 的四个像素为什么占五字节？ {#packets}

接收器从 CSI-2 数据标识中辨认虚拟通道 VC 和数据类型 DT。经典短包可标记帧开始、结束等事件；长包头含有效载荷的字节数与头部 ECC，后面是载荷和 CRC。VC 用于区分逻辑流，DT 区分 RAW10 等内容类型。线性模式表的 PAD0 取 VC0；HDR 应逐项核对该模式的 VC 定义、接收路由及曝光标识，不能仅凭 VC 数量猜出长短曝光。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'MIPI_CSI2_DT_(FS|FE|RAW10)\s' "$k/include/media/mipi-csi2.h"
rg -n -m8 '\.vc\[PAD' "$k/drivers/media/i2c/imx415.c"
~~~

<Sdk id="csi-packet-types" />

DT 表示 CSI 包里的负载类型。具体 sensor 的模式还分别整理 media bus code、位深和 VC。

<Sdk id="sensor-linear-mode" />

用十六进制样本 000、155、2aa、3ff 练一次 RAW10 载荷编码。先写出每个样本的高八位，按像素顺序放四个字节。再将各自的低两位依次放在第五码字节的位 1:0、3:2、5:4、7:6。

按位手算得到 `00 55 aa ff e4`。解包时将各高位字节左移两位，再合并第 5 字节中对应低两位。

输出为 00 55 aa ff e4。一行 3864 个像素可以按这种打包得到 4830 个载荷字节。这个练习描述逻辑载荷；它既不是各条 lane 的示波器采样，也没有加 CSI 包头包尾。对同一张图要区分三种描述：

| 观察点 | 示例 | 能决定什么 |
| --- | --- | --- |
| CSI-2 包 | DT=0x2b，VC0 | 接收器按哪种载荷及通道路由；DT 本身不表示 Bayer 排列 |
| subdev pad | SGBRG10_1X10 | 媒体总线上的采样格式、Bayer 顺序与位深 |
| 应用内存 | 历史 mainpath 的 FourCC 为 NV12 | 应用按 Y 与交错 UV 解释平面；若走 RAW 捕获，须另核对 FourCC、packing 和 stride |

接收端只有包数增长时，仍要查对应 VC/DT 是否进入预期队列。若 ECC/CRC 错误随速率或线缆变化，应记录同模式的计数增量与帧错误；若校验干净却只有某 VC 无帧，则先核对包类型、路由与过滤。两种线索都需要同一采集窗口的观测。

## 5.7 DPHY、CSI 与 CIF 分别在哪一跳？ {#receiver}

沿本板第一路 endpoint 的双向引用读。以下命令在同一个文件打印各标签及其下一项。rg 搜索 remote-endpoint 的另一端时，还要确认它所属的父节点和端口方向。

~~~bash
dts=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b-alientek.dtsi
rg -n -A3 'imx415_out0:|csi_dphy_input0:|csidphy0_out:|mipi0_csi2_input:|mipi0_csi2_output:|cif_mipi_in0:|mipi_lvds_sditf:|isp_vir0:' "$dts"
rg 'vblank need' output/camera-check/dmesg-after.log
~~~

| 跳点 | 板级引用或功能 | 有实体却无帧时先查什么 |
| --- | --- | --- |
| sensor → DPHY | imx415_out0 ↔ csi_dphy_input0，收取高速信号 | 开流写表是否成功、lane 配置、接收端时钟与物理错误 |
| DPHY → CSI-2 | csidphy0_out ↔ mipi0_csi2_input，解析包 | 接收控制器是否报告期待的 DT、VC 和帧边界 |
| CSI-2 → CIF | mipi0_csi2_output ↔ cif_mipi_in0，CIF 接收和路由 | CIF 是否见到对应 stream 的帧事件，错误计数有无增加 |
| CIF → ISP | mipi_lvds_sditf ↔ isp_vir0，送 ISP 的接口 | ISP 是否取得预期 Bayer 输入和有效帧；再向输出端查缓冲 |

在线路径强调生产者与 ISP 的时序配合；若经内存写入再回读，需额外跟踪中转缓冲的写完与取用，带宽和等待区间也不同。板级图给出候选连接，运行实例可能使用虚拟 ISP、共享物理硬件及独立 MMU。一个驱动名、一个媒体实体、一个物理 IP 和一个 video 节点并不总是一一对应。[设备映射与 MMU](../03-Linux内核/dma.md#iova)

<Sdk id="board-route-csi" />

端点决定信号经过哪些接收组件。CIF 的下一段判断针对接收时序提出告警。

<Sdk id="vblank" />

历史日志出现过 cur 859 us。CIF 的判断将行时间乘以消隐行数并换算微秒，与 1000 µs 比较后打印在线处理的提示。该记录同时保留了成功出队的数据。若要解释具体影响，应对齐告警出现的模式、序号间隔和接收器状态；告警次数不能当丢帧数。[告警定位过程](../01-开发环境/board.md#source-search)

## 5.8 在运行媒体图上标出 Bayer 和 NV12 {#graph}

media_device 表示一个媒体拓扑；entity 是组件，pad 是它的输入或输出，link 连接 source 与 sink。某个组件能在内部裁切、缩放或转换像素；直接相连的 pad 则需格式相容。crop 表示从输入选择哪块区域，compose 描述结果放入输出区域的几何关系。读图时先记录 pad 和方向，再记录活动格式、选区和 link 标志。

~~~bash
rg -n 'entity .*: (rkisp-isp-subdev|rkisp_mainpath|rkcif-mipi-lvds)|fmt:|crop:|rkisp-input-params|rkisp-statistics|/dev/video23' output/camera-check/isp-before.log
rg '"width"|"height"|"format"|"bytes"' output/camera-check/result.json
~~~

| 历史观测点 | 已记录的值 | 如何连读 |
| --- | --- | --- |
| IMX415 的开流请求 | 3864×2192、10 bit、线性 | 来自 sensor 日志；需跨到 CIF 侧媒体设备继续追 |
| rkcif-mipi-lvds 的 source 0 → rkisp-isp-subdev 的 sink 0 | 两端都是 SGBRG10_1X10、3840×2160，link ENABLED | 此处尺寸已变为 3840×2160。仅凭该 ISP 快照无法定位上游是哪一级裁掉了边缘 |
| ISP source 2 → mainpath sink 0 | ISP source 报 YUYV8_2X8、3840×2160，link ENABLED；历史 mainpath 为 /dev/video23 | subdev 报 pad 格式，应用在 video 节点协商内存格式，现场结果为 NV12、12,441,600 字节 |
| ISP pad 1 和 pad 3 | 连接 params 输入与 statistics 等输出 | 参数、统计节点为算法服务，不能据其节点数估算独立录像流数 |

若需要补齐 CIF 图，在已连接且选好目标的板上可从 WSL 执行下面的只读查询。本批使用上述历史文件，没有重新查询现场。

~~~bash
adb shell 'v4l2-ctl --list-devices
for m in /dev/media*; do
    echo "$m"
    media-ctl -d "$m" -p
done'
~~~

**读图练习。** 从当前 mainpath 的实体名反查节点，追到 ISP 输入，逐个抄两端 format 与 crop。若相邻 source/sink 尺寸冲突，先核对各自 pad、stream、ACTIVE 状态及 link；若某组件输入与输出尺寸不同，再查其选区。设备编号随探测顺序可能变化，复现实验时用实体和节点能力重定位。

## 5.9 sensor 和接收端怎样在不同时间接好？ {#async}

I2C 的 probe 用 v4l2_i2c_subdev_init 把 client 与 subdev 联系起来，并装入操作表。core ops 提供设备控制入口，video ops 可承接开停流，pad ops 描述格式、选区等接口。注册 sensor 子设备后，接收端要通过异步 notifier 找到所依赖的远端对象。

<Sdk id="sensor-subdev-init" />

subdev 有了控制对象和操作表后，接收端还要识别图里期待的远端。

<Sdk id="notifier" />

登记依赖后，遇到匹配对象会调用 bound 把它记入框架。

<Sdk id="cif-notify-bound" />

单个对象匹配后继续等待其他依赖。complete 在依赖满足后再查询总线信息。

<Sdk id="cif-notify-complete" />

~~~text
sensor 先注册 → 尚无对应接收端 → 接收端解析 endpoint、登记 notifier → 匹配
接收端先注册 → 等待远端对象   → sensor 注册 subdev                  → 匹配
匹配一个对象 → bound 保存 subdev、lanes、mbus
预期依赖满足 → complete 查询总线配置等信息 → 后续才能使用媒体管线
~~~

本版 cif_subdev_notifier 先初始化 notifier，用 v4l2_async_nf_parse_fwnode_endpoints 解析固件端点，设置 ops，再注册到自己的 v4l2_device。bound 把匹配的 subdev 记入数组；complete 再调用 get_mbus_config 获取总线类型与 lane 等信息。时序图为通用顺序，CIF 等待的是它的远端对象；中间 DPHY/CSI 的存在意味着不能将所有 bound 日志都解读成 CIF 直接绑定 IMX415。值得留意的是，成功 bound 分支用 v4l2_err 打印 Async registered subdev，随后返回 0。读日志时应对照控制流。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'subdev_notifier_(bound|complete)|parse_fwnode_endpoints|Async registered subdev' "$k/drivers/media/platform/rockchip/cif/dev.c"
rg -n 'v4l2_set_subdevdata|i2c_set_clientdata' "$k/drivers/media/v4l2-core/v4l2-i2c.c"
~~~

**缺一个 remote-endpoint 会怎样？** 第一步在活动树核对两端 phandle。如果远端引用缺失或指错，解析可能报错，也可能未建立预期的等待项；第二步查具体 notifier 的解析与绑定记录；第三步到对应 media_device 看预期实体、link 和活动格式。不要从“没看见 complete”直接推算电气故障。图已完整后，还要看 STREAMON 返回、接收器帧状态和成功出队，才算有像素到达应用。[应用与 VB2](capture.md)
