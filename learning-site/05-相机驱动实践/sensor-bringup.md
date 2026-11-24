# 从一块待适配的模组，到第一条出流请求

原厂 RV1126B 已经驱动过 IMX415。把这次成功记录留作对照，假设现在收到的是一块还没有 sensor 节点的新板：第一次修改什么，怎样知道改对了，哪些结果只能等上电后验证？下面先依靠本地 SDK 与历史记录练习，不改工作中的设备。

<a id="checklist"></a>

新板、模组与出图基线的准备见[5.1 接手未适配模组，先写移植清单](module-checklist.md)。

<a id="first-id"></a>

普通上电和芯片 ID 的证据见[5.2 第一次上电、复位、XCLK 与读 ID](first-power-id.md)。

<a id="structure"></a>

实例、回调与资源收尾见[5.3 拆开一个完整 sensor 驱动](sensor-driver.md)。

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
