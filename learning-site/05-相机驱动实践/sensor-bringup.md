# 从一块待适配的模组，到第一条出流请求

原厂 RV1126B 已经驱动过 IMX415。把这次成功记录留作对照，假设现在收到的是一块还没有 sensor 节点的新板：第一次修改什么，怎样知道改对了，哪些结果只能等上电后验证？下面先依靠本地 SDK 与历史记录练习，不改工作中的设备。

## 5.1 遮住参考 DTS，先写自己的接线清单 {#checklist}

从模组往 SoC 画两条线。控制线从 I2C adapter 指向 sensor，像素线从 sensor 指回接收端。第三条是返回应用的路径：接收端与 ISP 把结果送到内存，驱动才有缓冲可以交给应用。这三条链的方向、依赖和证据都不同。

| 先填什么 | 第一版能写到哪里 | 应从哪里补齐 |
| --- | --- | --- |
| 板型、PCB 修订、插座与排线 | 已知开发板平台和 sensor 型号；模组料号、镜头、连接器脚号另记 | 实物丝印、该修订原理图、模组图纸 |
| 供电、复位、输入时钟 | 软件参考第一路 power 高有效、reset 低有效、CRU 输出到 GPIO4_B1 | 查模组额定电压、极性及稳定时间，量模组端电平和波形 |
| 控制总线 | I2C3、七位地址 0x1a、SCL/SDA 对应 GPIO4_A4/A5 | 检查上拉电压及同一地址是否另有实际装配器件 |
| 数据总线 | 第一颗的四条数据 lane 与远端 DPHY endpoint | 两端核对 lane 次序、极性、时钟对，以及接收器的支持模式 |
| 输出目标 | 先复现线性模式，历史应用结果为 3840×2160 NV12 | 记录传感器格式、ISP 裁切与应用 FourCC 各自的读回值 |

现在揭开参考节点，在 WSL 项目根目录执行。比较自己填的每一项；没有资料的地方保留“未知”，尤其是供电电压与连接器方向。

~~~bash
sdk=atk_dlrv1126b_linux6.1_sdk
tree="$sdk/kernel-6.1/arch/arm64/boot/dts/rockchip"
rg -A24 '^&i2c3 ' "$tree/rv1126b-alientek.dtsi"
rg -n 'imx415_out0|csi_dphy_input0' "$tree/rv1126b-alientek.dtsi"
rg '^CONFIG_VIDEO_IMX415=' "$sdk/output/kernel-baseline/normal/.config"
~~~

<Sdk id="board-dts" />

若现有驱动支持模组需要的模式，最小候选改动先落在板级 DTS：启用接线对应的 adapter、引脚与资源，把 sensor 和接收端的 endpoint 双向接好。然后核对 Kconfig 与实际编译出的 DTB。上次隔离构建的方法可直接复用：[编译内核与 DTB](../01-开发环境/build.md)、[反编译对照](../04-设备模型与驱动子系统/devicetree.md#dtb)。部署前需要知道引导器选用的配置、原镜像来源和可用的恢复路径。模组供电与插座方向尚未确认的新板应先停在接线核对，避免用反复开关流猜测电气问题。

**验收顺序。** 活动树能找到节点 → 枚举出 client → 普通模式实际读 ID → 子设备进入媒体图 → 有完成帧。为每个箭头留一个观察点。若连第一项都不能确定，先检查启动选树；若已有 ID 却无帧，优先进入像素链，保留控制链已通过的证据。

## 5.2 第一笔读 ID 能证明哪一段链路？ {#first-id}

把上电函数、I2C 事务、日志按因果顺序叠在一起。下图的等待来自本地普通分支，未测模组端的物理时刻。

~~~text
power 允许 → 等 10～20 ms → 释放 reset → 等 10～20 ms
 → 请求模式 XVCLK 并使能 → 成组使能供电 → 等 20～30 ms
 → START 0x1a(W) 0x31 0x1a → 重复 START 0x1a(R) → 返回字节 → STOP
 → 驱动比较 id 与 0xe0 → 成功后仍需注册 subdev，接通接收端
~~~

<Sdk id="power" />

软件完成这条上电路径后，普通 probe 才尝试读寄存器并比较返回的 ID。

<Sdk id="imx415-check-id" />

在 WSL 读保存的启动记录。把实例名、返回值和读回字节分栏写；缺少本地日志时可用下表先演算，板端复核仍需另行采样。

~~~bash
rg 'imx415 [34]-001a:.*(Detected imx415 id|Unexpected sensor id|skip sensor id)' output/camera-check/dmesg-before.log
~~~

| 判读情形 | 能作的判断 | 下一份证据 |
| --- | --- | --- |
| 历史 3-001a 打印 Detected imx415 id 0000e0 | 本版普通检查接受了期望 ID。这是第一条跨过软件枚举、到达器件读事务的成功证据 | 继续核对 subdev 注册、格式和接收链 |
| 历史 4-001a 打印 id(000000), ret(-5) | helper 报错，调用者的 id 初值为零。传输失败原因已被归并 | 查控制器状态、是否实际装有第二颗、供电与线上 ACK |
| 假设传输完成而收到不同字节 | 核对读宽、寄存器地址、芯片/模组型号，再判定 ID 不匹配 | 留存原始消息数、成功读回的字节及手册版本 |
| 明确打印 thunderboot 的 skip sensor id check | 此次检查直接返回成功 | 要宣称读过 ID，需要另有实际传输记录 |

线上每个地址阶段和主机接收末字节的应答见[两条 I2C 消息](../04-设备模型与驱动子系统/i2c-wire.md)。遇到“probe 成功”时先问走了哪条分支。遇到“出图失败”时把 ID 的成功时刻和 STREAMON 的时刻分开，不要从前者推出传感器已经开始发送像素。

## 5.3 几千行 imx415.c 怎样按职责读？ {#structure}

若从第一张寄存器表逐行往下看，很快会失去方向。先定位三类对象：整个驱动共享的常量和表、每颗芯片自己的状态、框架持有的回调入口。随后任选一个真实动作，从注册点走到实现。

~~~bash
f=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c
rg -n '^struct imx415(_mode)? \{|^#define to_imx415|^static const struct v4l2_subdev_.*ops|^static struct i2c_driver|imx415_(probe|remove)\(' "$f"
rg -n 'v4l2_i2c_subdev_init|MEDIA_PAD_FL_SOURCE|v4l2_async_register_subdev_sensor' "$f"
~~~

<Sdk id="sensor-instance" />

实例保存 sensor 状态，操作表保存框架可调用的函数。两者在运行时通过 subdev 相遇。

<Sdk id="sensor-video-ops" />

回调表定义行为。probe 创建具体实例并把对应 subdev 交给框架。

<Sdk id="probe" />

~~~text
i2c_driver.probe(client) → 为这一颗器件建立 struct imx415
                                ├─ client → 从地址、adapter
                                ├─ subdev → core/video/pad 操作表
                                ├─ ctrl_handler → 控制对象与范围
                                └─ cur_mode、streaming、资源句柄、mutex
框架以 subdev 调用回调 → to_imx415(sd) → 回到包含它的同一个实例
remove(client) → 从 clientdata 找到 subdev → 找回实例并撤销发布
~~~

| 区域 | 谁使用，什么时候用 | 阅读时找出的边界 |
| --- | --- | --- |
| 芯片常量、regval 与模式表 | 驱动选模式、开流写表时 | 共用静态描述，每颗器件有独立的当前选择 |
| I2C 匹配表与 probe/remove | I2C core 对一个 client 绑定或解绑时 | 识别、申请和撤销资源；应用多次 open 通常不重复 probe |
| subdev pad/video 操作表 | 媒体框架协商格式或调用 s_stream 时 | 返回实际格式、接收开停请求；像素由接收端搬入内存 |
| controls 与源 pad | controls 在设曝光等路径被调用，源 pad 描述输出接口 | 曝光范围与媒体图连接描述不同问题 |

**删减练习。** 假设漏掉曝光 control 的注册，上层枚举和标准设曝光的入口就缺失，即使模式表仍有默认曝光。若创建了 controls 却漏掉异步注册，远端 notifier 等不到期望的 subdev，已有 client 仍可能在 sysfs 可见。为 sensor 另注册私有字符设备还需自行解决格式协商、控制与接收端如何发现它；复用 V4L2 可以让现有应用和管线使用同一套约定。请从 [probe 的错误回退](../04-设备模型与驱动子系统/devicetree.md#probe) 找出“上电后 ID 失败”和“注册失败”分别从哪一个标签开始清理。

## 5.4 从一个线性模式算出曝光上限 {#mode-card}

选 supported_modes 的第一项作静态练习，再同历史 s_stream 日志对照。下面命令会打印第一项以及 link_freq_items 索引表。注意 max_fps 字段在这里给的是**帧间隔分数**。

~~~bash
f=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c
rg -n -A24 '^static const struct imx415_mode supported_modes\[\]' "$f"
rg -n -A6 '^static const s64 link_freq_items\[\]' "$f"
rg 'imx415 3-001a: s_stream:' output/camera-check/dmesg-after.log
~~~

<Sdk id="sensor-linear-mode" />

| 字段 | 本项值 | 怎样使用 |
| --- | --- | --- |
| 尺寸、总线码 | 3864×2192，SGBRG10_1X10 | sensor 输出 GBRG Bayer，每样本 10 位；应用可另从 ISP 查询 NV12 |
| 帧间隔、曝光布局 | 10000/300000 秒，NO_HDR，PAD0 的 VC 为 0 | 标称 30 fps；历史出流请求同样打印 hdr: 0、bpp: 10 |
| 频率 | mipi_freq_idx=1，菜单项 446000000 Hz；xvclk=37125000 Hz | 分别描述链路频率及输入参考时钟；表名中的 891M 不是另一项 XVCLK |
| 帧长与消隐 | vts_def=0x08ca，height=2192 | 默认帧长 2250 行，VBLANK=58 行；线性曝光上限为帧长减 8 行 |
| 开流使用的表 | global_reg_list 和 reg_list | 同一分辨率有多个模式，需同时核对位深、HDR、lane 等条件 |

手算一次控制值。固定曝光 1000 行，分别代入 VBLANK 58 行和 100 行。

两行结果的曝光上限为 2242 和 2284，SHR0 为 1250 和 1292。先变的是**允许的曝光范围**，应用是否要求改变曝光、寄存器实际写入了什么，需再核对。set_ctrl 在线性路径用 cur_vts 减去曝光行数，将 SHR0 拆为低、中、高字节写入；模拟增益走单独的增益寄存器。HDR 的曝光有另外的约束和接口，这个算式只用于上表所选线性模式。

<Sdk id="mode" />

设置格式选择模式。曝光等控制还会走下面的控制处理函数。

<Sdk id="sensor-linear-controls" />

控制值可以先保存在软件中。开流时通常先写寄存器表，再应用已有控制。

<Sdk id="stream" />

**把动作按时间排开。** set_fmt 先回填候选模式的宽、高和 code。TRY 在支持 subdev API 的构建中更新试探状态；ACTIVE 更新当前模式和相关 controls。能力检查时记下请求值与实际返回值，并从正确的 pad 读回 ACTIVE 格式。普通开流路径写全局表、模式表，调用 __v4l2_ctrl_handler_setup 应用已有控制值，最后写 CTRL_MODE 退出待机。设控制时若运行 PM 判定当前设备未在使用，回调可成功返回而未立刻访问寄存器。因此“设置调用成功”“芯片收到写入”“某一帧已经使用该曝光”是三个观察时刻。

现场若 3A 还在运行，它可能随后更新曝光或增益。排查时先保留控制请求、帧序号和 3A 日志，等有受控测试窗口再比较固定光源下的帧亮度。历史 s_stream 行位于函数入口，只记录收到请求；要证明真的送帧，还需接收器的帧状态和应用成功 DQBUF。接下来沿[D-PHY、CSI-2 和媒体图](sensor.md)找这些证据。
