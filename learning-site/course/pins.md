# 09　从一根引脚串起 pinctrl、GPIO、clock 和 regulator

## 9.1 先在图上标五根线

~~~text
I2C3 SCL/SDA → GPIO4_A4/A5 的功能 6 → 模组控制总线
CRU MIPI0 输出 → GPIO4_B1 的功能 3 → sensor XVCLK
GPIO4_A0  → reset（低有效）     GPIO4_A2 → power（高有效）
电源提供者 → dvdd / dovdd / avdd → 器件内部数字、I/O、模拟电路
~~~

这是本 SDK 板级引脚组和驱动供电名的对应。模组插座针脚编号、每轨电压和电源开关电路仍需实际板修订的原理图。遇到 `RK_PA0`，拆成 bank 4 的 A 组第 0 位，不能把它当排线第 0 脚。pinctrl 选引脚在 GPIO 与外设之间复用，并能配置上下拉等电气属性。GPIO 控制器提供输入/输出或中断能力。时钟框架控制时钟树的父子关系、频率和 enable 计数。regulator 框架协调同一电源被多个消费者使用。

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n -A6 'i2c3m1_pins:|cam_clk0_pins:' arch/arm64/boot/dts/rockchip/rv1126b-pinctrl.dtsi
rg -n 'devm_(gpiod|clk|pinctrl)_get|gpiod_direction_output|clk_prepare_enable|regulator_bulk_enable' drivers/media/i2c/imx415.c
~~~

## 9.2 从 phandle 到一次真实的电平变化

源码在 probe 中用 `devm_gpiod_get(dev, "reset", GPIOD_ASIS)`。consumer 名和 `-gpios` 后缀让 gpiolib 找到 reset 属性，引用的 gpiochip 将 bank 内偏移转为 descriptor。ASIS 表示取得时保留现状。在正常上电分支 `gpiod_direction_output(imx415->reset_gpio, 0)` 的 0 是逻辑不激活；对这一低有效描述而言，期望物理高。若板上有额外反相器，芯片引脚还要重新推导。

| 操作 | 起点 → 终点 | 本节能验证到的边界 |
| --- | --- | --- |
| `devm_clk_get` → `clk_set_rate` → `clk_prepare_enable` | 名称、CRU specifier → 对应 clock → 按当前 mode 开启 | debugfs 的 clock summary 是框架视图，接插件波形需要测量 |
| `pinctrl-0` → pinctrl core 应用 default | 固件组 → pinmux 寄存器 → 输出被路由到某个 pad | 另一个设备抢同一 pin group 时检查 pin owner 和设备日志 |
| `regulator_bulk_get/enable` | supplies 名称 → 电源 provider → 多轨启用 | dummy regulator 日志不能证明实际电压错误或正确 |
| `power_gpio` 逻辑 1 → `reset_gpio` 逻辑 0 | 按此分支控制电源允许和复位释放 | 对照延时、时钟和可用分支，量实际先后 |

<Sdk id="power" />

## 9.3 有一句警告，却仍能出图

本板节点写 `pinctrl-names = "default"`；驱动私有查找名是 `rockchip,camera_default` 和 sleep 对应名。设备核心的 `pinctrl_bind_pins` 也能在 probe 前应用标准状态。因此“驱动找不到自己的默认状态”和“时钟管脚实际没有复用”是两个待分别验证的命题。先列出状态名称，看 core 与 driver 各自用哪个，再查看 pinmux owner、时钟和 ID/出图记录。本书把名字不一致记为源码发现，未做波形测量或宣称已修复。

## 9.4 为什么运行时电源管理不能随意加一次 put

probe 正常路径上启用资源供 ID 读取和注册，之后交给 runtime PM。`imx415_s_stream` 在开流前增加使用引用，失败时按路径回退，停流归还引用。跨多 consumer 时一次 close 未必意味着所有时钟都关。`devm_` 自动管理取得的资源句柄，其作用也不能替代对已经 enable 的硬件做成对 disable。

**验收**　从节点选任一资源，说出提供者、消费者、什么时候只取得句柄、什么时候真正改变硬件、如何测量。带着“线已经准备好，谁发出第一个字节”进入下一课。[I2C 与 probe](i2c.md)
