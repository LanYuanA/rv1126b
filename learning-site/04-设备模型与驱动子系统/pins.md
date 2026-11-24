# 从接插件上的五根信号读 IMX415 的上电代码

第一次读 ID 之前，CPU 要能驱动 I2C3，模组要得到电源、退出复位并取得输入时钟。按这几个条件回读第一路 DTS，可以把 pinctrl、GPIO、时钟、供电和运行时电源管理放到同一次探测里。本文所有命令在 WSL 的项目根目录执行，读的是 SDK 和历史日志。

## 4.6 引脚究竟被谁选成摄像头时钟？ {#pinmux}

先找每一组由哪一个节点引用，再看组内的四格数值。pin 是一个物理 pad，group 把若干 pad 组合起来，function 选择它们连接到哪个内部外设。pinconf 另行描述上下拉、输入特性等电气设置。两个 pinctrl-0 位于不同设备节点，状态归各自设备管理。

~~~bash
tree=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip
rg -A23 '^&i2c3 ' "$tree/rv1126b-alientek.dtsi"
rg -A7 'i2c3m1_pins:|cam_clk0_pins:' "$tree/rv1126b-pinctrl.dtsi"
~~~

| pad | 功能与复用号 | 谁选、何时选 | pinconf 引用 |
| --- | --- | --- | --- |
| GPIO4_A4 | I2C3 SCL，功能 6 | I2C3 控制器的 default 状态，控制器探测时准备 | pcfg_pull_none_smt |
| GPIO4_A5 | I2C3 SDA，功能 6 | 与 SCL 同组 | pcfg_pull_none_smt |
| GPIO4_B1 | cam_clk0_out，功能 3 | sensor 节点的 default 状态，将时钟输出接到 pad | pcfg_pull_none |

<Sdk id="board-i2c-pins" />

这里把 A4/A5 交给 I2C3。XCLK 则有自己的一条输出路径，继续读 B1 的复用项。

<Sdk id="board-xclk-pin" />

组描述的是 pad 的配置。真正选择哪个状态由设备核心的初始化路径决定。

<Sdk id="core-pinctrl-bind" />

设备核心在 probe 前进入 pinctrl_bind_pins。找到 default 后，若还找到 init，会先选 init；缺 init 时直接选 default。再看 IMX415 自己查找的名字：rockchip,camera_default 和 rockchip,camera_sleep。驱动找不到私有名字时会打印提示，上电函数只在句柄有效时显式切换。二者是两次独立的查找。

~~~bash
rg 'imx415 3-001a:.*(pinstate|Detected imx415 id)' output/camera-check/dmesg-before.log
~~~

同一次启动先出现 default/sleep pinstate 提示，后来第一路仍读到 e0。这能否证明输出频率正确？不能。要验证当前 pinmux，可在有相应 debugfs 和读取权限的板上核对 pinctrl 的 pinmux-pins、pinconf-pins 与 owner，再结合时钟框架状态和模组端波形。原理图确认连线，示波器确认当时有无输出；当前只核对了软件与历史 ID。

## 4.7 给 reset 写 0，SoC 输出高还是低？ {#gpio}

看第一路 reset-gpios 的三个部分：gpio4 选择 gpiochip；RK_PA0 是 bank 内偏移 0；GPIO_ACTIVE_LOW 描述逻辑有效时输出低。power-gpios 使用同一个 bank 的 RK_PA2（偏移 2），GPIO_ACTIVE_HIGH。用描述符接口，驱动以 consumer 名 reset 或 power 取线，gpiolib 根据固件解析提供者、偏移与标志，驱动不必假设一个全局整数 GPIO 号。

<Sdk id="sensor-probe-resources" />

拿到并准备资源后才有条件执行普通读 ID。

<Sdk id="gpio-output-logical" />

probe 传入 GPIOD_ASIS，申请句柄时保持原方向和电平。普通上电分支后续才调用 gpiod_direction_output，设置方向与初始**逻辑**值。对照框架函数片段，找到 FLAG_ACTIVE_LOW 的取反。以下电平按描述符及推挽正常输出推导，观察点为 SoC 侧。

| consumer | 输入逻辑值 | SoC 侧预期电平 | 对该功能的含义 |
| --- | ---: | --- | --- |
| reset，低有效 | 1 | 低 | 请求复位 |
| reset，低有效 | 0 | 高 | 释放复位 |
| power，高有效 | 1 | 高 | 请求允许供电 |
| power，高有效 | 0 | 低 | 撤销允许 |

**纸面改动。** 保持代码的 0 不变，只把 reset 属性改成 ACTIVE_HIGH，释放操作预期会输出低。若模组复位输入实际低有效且线路直连，芯片就可能一直处于复位；若板上有反相器，需从 SoC 到模组再推导一次。两种结论依赖同一版原理图。驱动代码中这些方向设置的返回值没有逐个检查，执行过该行也不能证明引脚方向设置成功。若访问的是挂在慢速总线上的 GPIO 扩展器，还要确认访问器是否可能睡眠，选择合适的上下文及可睡眠接口。

## 4.8 xvclk 从哪里来，何时才会运行？ {#clock}

clocks 的 phandle 指向 CRU，后面的 CLK_MIPI0_OUT2IO 选它提供的一路输出；clock-names 给这个输入命名为 xvclk。驱动用 devm_clk_get(dev, "xvclk") 得到 consumer 句柄，再根据当前模式的 xvclk 请求频率。源码中至少有 37,125,000 Hz 和 27,000,000 Hz 两种值，不能从宏名 37M 直接填成 37 MHz。

~~~bash
sensor=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c
rg -n '#define IMX415_XVCLK_FREQ_|\.xvclk =|clk_set_rate\(|clk_get_rate\(|clk_prepare_enable\(|clk_disable_unprepare\(' "$sensor"
~~~

<Sdk id="ccf-set-rate" />

框架提供设频接口。IMX415 在上电时根据选定模式请求它并检查结果。

<Sdk id="power" />

CCF 把 consumer 请求交给时钟树与提供者，父时钟、可用分频和其他约束共同决定可实现的速率。驱动先 clk_set_rate，再比较 clk_get_rate 与所求值，随后 clk_prepare_enable。设频失败或读回不符仅警告，enable 失败才进入本函数的错误回退。prepare 阶段可执行需要睡眠的准备，enable 控制实际使能；对应退出用 clk_disable_unprepare。多个消费者共享父时钟时，尚存的引用会影响是否真的关断。

**证据分三档。** 取得句柄说明查到了 provider 输出；框架读回频率以及可用时的 clk_summary 说明软件认为什么速率、谁已开启；在正确开流或上电时间窗口量 GPIO4_B1 和连接器 XCLK，才知道模组端是否获得所需波形。若仅 ID 读失败，先保留 mode、时钟日志和 pinmux，再考虑是控制器 SCL 没有动作还是模组缺 XVCLK。SCL 与 XVCLK 各有自己的线路和来源。

## 4.9 三个 supply 与一个 power GPIO 如何配合？ {#rails}

IMX415 把 dvdd、dovdd、avdd 三个名字填入 regulator_bulk_data，再成组取得 consumer。通常由 dvdd-supply 等属性引用供电 provider；provider 可以是固定电源或可调电源。power GPIO 描述的则是一根控制线，要根据原理图确定它允许的是模组总电源、某一级开关还是其他电路。

~~~bash
sensor=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c
rg -n -A5 'imx415_supply_names\[\]|static int imx415_configure_regulators' "$sensor"
rg 'imx415 3-001a:.*(supply|Detected imx415 id)' output/camera-check/dmesg-before.log
~~~

<Sdk id="power" />

软件完成这条上电路径后，普通 probe 才尝试读寄存器并比较返回的 ID。

<Sdk id="regulator-bulk-on" />

沿本版普通分支读下面这条时间线。标在箭头上的数值来自 usleep_range 的微秒参数；这是代码请求的等待区间。任务可能晚于上界才重新得到 CPU，物理电源上升时间也需要另测。

~~~text
选择可用的私有引脚状态 → power GPIO 逻辑 1
 → 等待 10～20 ms → reset GPIO 逻辑 0
 → 等待 10～20 ms → 设定 XVCLK 频率并 prepare/enable
 → 成组 regulator_bulk_enable → 等待 20～30 ms
 → 返回上层 → 普通 probe 尝试读取 0x311a
~~~

复盘时将代码中的注释与实际参数分开。最后一段注释写“至少 20 µs”，调用传入 20000～30000 µs。按代码复现实验应记为 20～30 ms。这里的先后只针对普通分支，thunderboot 会跳过部分动作。bulk 使能也不能证明三条轨分别按某个固定斜率依次上升。

历史日志里三项都是 supply not found, using dummy regulator，后来仍读到 ID。可能模组由固定电源供电，也可能固件省略了真实的可控供电描述。区别两种情况要沿原理图找稳压器和使能线，把测点、轨名、额定电压、上升时间与第一次 I2C START 放在同一时间轴。当前轨电压与插座测点未知。驱动若在 bulk enable 报错后进入 err_pinctrl，会关时钟，再走 err_clk 拉回复位；该标签没有显式把 power_gpio 置 0。判断失败后的电源状态，应逐条核对实际走过的标签。

## 4.10 reset controller 和复位 GPIO 怎么选？ {#reset}

先在同一 SoC 树中找两个消费者。SAI0 的 resets 属性引用 CRU 的复位 ID，reset-names 给不同复位线命名。IMX415 的 reset-gpios 引用的是 GPIO4。二者的提供者、编号空间和上层接口不同。

~~~bash
tree=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/arch/arm64/boot/dts/rockchip
rg -n -A1 'resets = <&cru SRST_MRESETN_SAI0' "$tree/rv1126b.dtsi"
rg -n -A1 'reset-gpios = <&gpio4 RK_PA0' "$tree/rv1126b-alientek.dtsi"
~~~

<Sdk id="reset-framework" />

SoC reset 控制器接受 reset_control 句柄。sensor 则通过外部 GPIO 在断电顺序中请求复位。

<Sdk id="sensor-power-down" />

复位控制器 API 以 reset_control 句柄为对象，按 consumer 协议 assert 或 deassert；共享复位线还需遵循框架的共享语义。具体提供者负责把操作转换成寄存器行为。外部 sensor 使用 GPIO 描述符，驱动的复位释放走前述逻辑值转换；SoC 侧电平之后还要经过板上线路才能到达 XCLR。把 GPIO 编号填进 CRU 的复位 ID 会选到另一类资源。

**沿失败时刻倒推。** 若 XCLR 刚释放后首次读就 NACK，记录 power、XCLR、XVCLK、SCL/SDA 的观察点和首次 START 时间，核对模组手册规定的供电稳定、复位脉宽和通信准备时间。代码上已 sleep 只能证明有软件等待。反向读 power_off，普通分支先请求复位，关时钟、选可用 sleep 状态，再撤销 power 允许并 disable regulators。若实际电源轨由其他消费者共享，该次 disable 后仍可能有电压。

## 4.11 已经打开视频节点，sensor 一定在出流吗？ {#pm}

把“设备是否可访问”和“是否正在发送像素”画成两行。probe 为读 ID 和注册主动上电，成功后 set_active、enable、idle 把当前设备纳入 runtime PM。runtime_resume/suspend 分别转入前面的 power_on/off。系统整体挂起另有条件编译的 late system sleep 回调，恢复时可能需要重写寄存器和控制值。

<Sdk id="sensor-stream-pm" />

开流前取得运行电源引用。若设备原本休眠，下面的 runtime 回调负责恢复。

<Sdk id="sensor-runtime-pm" />

运行时开关资源和探测失败的回退是两条路径。下一段看首次注册及清理标签。

<Sdk id="sensor-probe-cleanup" />

在 WSL 复核调用顺序。按普通模式、无其他使用者记账；表中数字只计本次 s_stream 持有的那一份引用。

~~~bash
sensor=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c
rg -A40 '^static int imx415_s_stream\(' "$sensor"
rg -n 'SET_RUNTIME_PM_OPS|SET_LATE_SYSTEM_SLEEP_PM_OPS|pm_runtime_(set_active|enable|idle)\(' "$sensor"
~~~

| 路径 | 这份引用的变化 | 下一项应查什么 |
| --- | --- | --- |
| 只 open，尚无开流请求 | 打开 fd 本身无法推出这份引用 +1 | 查具体节点 fops、媒体管线是否另持引用 |
| 第一次正常开流 | get_sync，成功启动后保留 1 | 再查 start_stream 写模式表和 standby 控制寄存器，最后验证接收端有帧 |
| 重复请求同一状态 | 开头比较 streaming，直接返回，增量 0 | 观察调用参数及当前状态 |
| 停流，再开流，再停流 | 第一次 put 回 0，第二轮再 0→1→0 | 本版停流分支没有传播 stop_stream 的写寄存器返回值；软件标志不足以证明器件真的停了 |
| get_sync 为负或 start_stream 失败 | 前者 put_noidle 配平计数，后者 put 释放刚获取的引用 | 记录恢复失败与写寄存器失败两个不同位置 |

usage count 降低后，由框架状态和策略决定何时进入 suspend。autosuspend 还能在使用者退出后延迟挂起，本段代码中的 put 不能直接当作设置了某个固定延迟。s_power、其他管线使用者和快速启动路径也会影响判断。回归可分别设计为“同次启动反复停开后首帧”和“整机 suspend/resume 后首帧”，逐轮保存 ID/模式、开停返回值、首帧时间与序号。系统休眠会影响其他服务，本文仅提供设计。本章完成的证据是源码顺序和历史日志。

**接下来。** 即使电源、复位和时钟都满足条件，也还要证明 I2C 控制器实际完成了两条消息。把 0x1a、0x311a、0xe0 各自填到从地址、寄存器地址与读回字节三栏，再去读[4.12 第一笔传输](i2c.md)。
