# 从接插件上的五根信号读 IMX415 的上电代码

第一次读 ID 之前，CPU 要能驱动 I2C3，模组要得到电源、退出复位并取得输入时钟。按这几个条件回读第一路 DTS，可以把 pinctrl、GPIO、时钟、供电和运行时电源管理放到同一次探测里。本文所有命令在 WSL 的项目根目录执行，读的是 SDK 和历史日志。

<a id="pinmux"></a>

管脚复用、状态与电气设置见[4.6 pinctrl 子系统](pinctrl子系统.md)。

<a id="gpio"></a>

GPIO 描述符与逻辑电平见[4.7 GPIO/gpiolib 子系统](GPIO子系统.md)。

<a id="clock"></a>

时钟树与 XCLK 使能见[4.8 Common Clock Framework](clock-framework.md)。

<a id="rails"></a>

电源提供者和普通上电时序见[4.9 regulator 与供电时序](regulator.md)。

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
