# 从 IMX415 输出的 RAW 追到 ISP 的输入端

读到 ID 只走了 I2C。要判断第一帧在哪一段消失，接下来分别观察承载信号的线、线上传的包、接收端的路由和内核发布的媒体图。以下以[四 lane 线性模式](sensor-mode.md)为起点，WSL 命令在工作区根目录执行。

<a id="dphy"></a>

物理线路和带宽估算见[5.5 MIPI D-PHY 的物理链路](dphy.md)。

<a id="packets"></a>

包头、虚拟通道和 RAW10 载荷见[5.6 CSI-2 的包、数据类型与虚拟通道](csi2-packets.md)。

<a id="receiver"></a>

接收路径和帧证据见[5.7 Rockchip DPHY、CSI 接收器与 CIF](rockchip-receiver.md)。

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
