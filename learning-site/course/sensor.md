# 11　第一次让 sensor 送出正确的 RAW

## 11.1 先填一张模式卡

以历史运行基线填写：四条 D-PHY 数据 lane，线性 HDR0，RAW10；sensor 媒体总线格式尺寸 3864×2192，接收/裁切链路有 3840×2160，ISP 输出为 NV12。分辨率至少对应三个位置。把 Bayer 次序、位深、宽高、裁切、lane 数、link frequency 和帧间隔分别记下来。只写“4K 模式”，后面无法判断哪一层错了。

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'supported_modes|imx415_(find_best_fit|set_fmt|set_ctrl)|__imx415_start_stream' drivers/media/i2c/imx415.c
rg -n 'link_freq_items|hts_def|vts_def|hdr_mode' drivers/media/i2c/imx415.c | head -45
~~~

## 11.2 把 set_fmt、controls、s_stream 读成三段

<Sdk id="mode" />

`imx415_set_fmt` 在 mutex 内从支持模式中找匹配，回填实际 width/height/code。TRY 的结果用于探索；ACTIVE 分支更新当前模式和 HBLANK、VBLANK、link frequency、pixel rate 等 controls。应用请求了某个尺寸，实际得到什么要读回。`imx415_set_ctrl` 把曝光、模拟增益等控制翻译成此芯片的约束和寄存器写入。VBLANK 改变帧长度时，可用曝光行数上界也会变化。注意该 SDK 的 HDR 分支使用专门的曝光接口。

<Sdk id="stream" />

普通开流分支先写 `global_reg_list` 和 `cur_mode->reg_list`，用 `__v4l2_ctrl_handler_setup` 应用缓存控制，再写 `IMX415_REG_CTRL_MODE` 退出待机。任一写入失败要沿返回路径查 PM 引用和 streaming 标志，不能只看应用说“已启动”。模式表里有寄存器地址、值、表结束与延时记号；从数据手册核对单位和允许组合，避免凭相邻模式推断任意 FPS 都可设。

## 11.3 D-PHY、CSI-2、CIF 和 ISP 分别干什么

~~~text
IMX415 Bayer 像素 → D-PHY 差分线传送 → CSI-2 接收器按数据类型及虚拟通道收包
  → CIF 接收 / 按管线送往 ISP → ISP 处理与裁切 → 内存中的 NV12
控制支路：用户态算法或 controls → subdev → I2C → 曝光 / 增益 / 模式
~~~

D-PHY 定义电气传输，CSI-2 定义分包等协议，Bayer RAW10 指每个像素位置的颜色采样与有效位深。CSI 上的数据类型与 media bus code、内存的 FourCC 属于不同层。以 3840×2160×30×10 估算**有效像素**约 2.49 Gbit/s；物理链路还要看实际发送区域、包开销、lane、时钟和 sensor 模式。NV12 帧存储大小不能直接代入算 CSI 的链路速率。

## 11.4 从媒体图上找第一处不一致

~~~bash
adb shell 'v4l2-ctl --list-devices; for m in /dev/media*; do echo "$m"; media-ctl -d "$m" -p; done'
~~~

entity 是组件，pad 表示方向明确的接口，link 连接源和 sink。对每个启用链接记两端格式与裁切；处理块允许转换输入输出，直接相连两端则要相容。历史图中 `m00_b_imx415 3-001a → csi2-dphy0 → mipi0-csi2 → rkcif-mipi-lvds → rkisp-vir0 → rkisp_mainpath` 跨媒体设备阅读。若只有 statistics、params 节点，先确认所看 media device 及其 pad，避免把统计当图像。

### 媒体设备究竟有几个“设备”

| 内核对象 | 为谁服务 | 与本板的联系 |
| --- | --- | --- |
| `media_device` / entity / pad / link | 描述媒体图中有哪些组件、端口与连接 | `/dev/mediaN` 上查询拓扑，不在该 fd 上 DQBUF 主图像 |
| `v4l2_device` | 核心用于组织一组 V4L2 对象，接收侧可挂异步 notifier | 同一个系统可以有多个独立的媒体设备 |
| `v4l2_subdev` | sensor、接收模块和 ISP 子块报告格式、选择区和开关流等能力 | 传感器的 `imx415_subdev_ops` 分成 core、video、pad 三组 |
| `video_device` 与 `vb2_queue` | 面向用户的节点接口与相应缓冲队列 | mainpath 的 video node 接受像素采集；另有 stats、params 等不同队列 |

### probe 已成功，为什么图还缺一段

在 `drivers/media/platform/rockchip/cif/dev.c` 的 `cif_subdev_notifier`，按顺序找 `v4l2_async_nf_init`、`v4l2_async_nf_parse_fwnode_endpoints`、设置 `ntf->ops`、`v4l2_async_nf_register`。解析出来的是接收端等候的远端描述。另一个组件可以早些或晚些注册；`bound` 表示有一个期望的对象到位，`complete` 表示该 notifier 所需对象已满足，可以继续搭建媒体管线。两者都还不表示硬件上已经出现帧。实际追故障时，先画出最早缺失的实体或链接，回到拥有这个 notifier 的设备检查对应 endpoint，再看各子设备的开流回调。

<Sdk id="notifier" />

**复盘**　ID 对且始终超时，应先验证哪项？先查上游是否真的 s_stream 成功、CSI 是否到包或报错、CIF/ISP 有没有帧事件、捕获端有没有可写入的 buffer。这些状态可以用一个最小 V4L2 客户端检查。[应用与 VB2](capture.md)
