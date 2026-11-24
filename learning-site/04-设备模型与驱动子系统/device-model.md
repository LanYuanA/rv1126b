# 从一颗 IMX415 认清 device、driver 与 bus

新板上焊着 I2C 控制器，插座上接着 IMX415。Linux 刚启动时，哪一行代码能证明摄像头存在？要回答这个问题，先把“板上接了什么”“固件描述了什么”“内核创建了什么”“实际应答了什么”分开。下面一直跟第一路 I2C3。

<a id="objects"></a>

设备、总线和驱动的注册与绑定见[4.1 device、driver、bus 与 sysfs](device-bus.md)。

## 4.2 控制器的寄存器与芯片的寄存器隔了什么？ {#platform}

在 SoC 内，I2C3 本身也是个外设。CPU 写它的控制寄存器，它再负责总线上时钟、地址和数据的发送。DTS 给控制器的 reg 和给 sensor 的 reg 格式不同。先在 WSL 从工作区根目录把这两处和控制器取资源的位置并排打印。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
tree="$k/arch/arm64/boot/dts/rockchip"
rg -A7 'i2c3: i2c@' "$tree/rv1126b.dtsi"
rg -A4 'imx415_0: imx415_0@1a' "$tree/rv1126b-alientek.dtsi"
rg -n 'devm_platform_ioremap_resource|platform_get_irq\(|devm_request_irq|return readl\(' "$k/drivers/i2c/busses/i2c-rk3x.c"
rg -n 'CHIP_ID|REG_CHIP_ID' "$k/drivers/media/i2c/imx415.c" | head
~~~

| 哪个地址空间 | 本板例子 | 谁解释它 |
| --- | --- | --- |
| 控制器 MMIO 资源 | 基址 0x21120000、长度 0x1000，最后有效字节 0x21120fff | platform 资源经地址翻译和映射后供 CPU 访问 |
| I2C 总线从地址 | 0x1a | I2C client 和 adapter 用来选择参加事务的器件 |
| 芯片内部寄存器编号 | 0x311a（IMX415_REG_CHIP_ID） | 由传感器解释，经 I2C 消息发送；同一个编号在不同器件上可以有不同含义 |

<Sdk id="platform-rk-map" />

映射取得寄存器基址。实际读写还要加寄存器偏移并使用 I/O 访问器。

<Sdk id="platform-rk-access" />

控制器寄存器属于 SoC。本板的 sensor ID 寄存器则由总线事务访问。

<Sdk id="imx415-id-defs" />

rk3x 在 probe 中调用 devm_platform_ioremap_resource(pdev, 0)。索引 0 选择第一个内存资源，helper 请求对应区间并建立内核 I/O 映射，返回可供访问器使用的 __iomem 指针；驱动用 IS_ERR/PTR_ERR 检查失败。devm 资源与设备寿命绑定。后续 `readl(i2c->regs + offset)` 从指定寄存器读 32 位值，writel 写入。它们处理 I/O 访问语义，寄存器还可能有读清除、写一清除等硬件行为。这里只通过源码核对区间和访问器，不需要在运行中的控制器上读写寄存器。

接着读 platform_get_irq(pdev, 0)。这里的 0 又是资源索引，只在 IRQ 这类资源中计数。中断说明符经控制器域映射成 Linux IRQ，再配处理函数。时钟提供者还负责总线时钟和功能时钟；即使地址正确，访问仍要满足硬件的时钟、电源状态。控制器资源取得失败时先查 platform 一侧；adapter 已可传输但芯片 ID 读失败时，才查供电、接线、I2C 地址和事务返回值。[本板 IRQ 编号翻译](../03-Linux内核/irq.md)

**复盘。** 把 0x1a 当物理地址做 ioremap 会绕开哪一整段链？它绕开了 adapter、消息和总线事务，CPU 的物理地址空间并没有因此多出这颗 sensor 的内部寄存器。下一节看设备树之前板级代码怎样描述相同的“某条总线上有某颗芯片”。

## 4.3 没有设备树时，板型差异写在哪里？ {#board-data}

在同一份 SDK 里找一个真实的旧 ARM 板作对照。DNS-323 的 A/B 与 C 修订用了两张不同的器件表；这里只读取源码，例子属于另一块板。先看表中有哪些器件，再看初始化代码为何传入不同的数组。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
old="$k/arch/arm/mach-orion5x/dns323-setup.c"
rg -n 'I2C_BOARD_INFO|dev.platform_data =|i2c_register_board_info|platform_device_register\(&dns323_gpio_leds' "$old"
rg -n 'i2c_register_board_info\(|i2c_scan_static_board_info\(' "$k/drivers/i2c/"{i2c-boardinfo,i2c-core-base}.c
~~~

<Sdk id="legacy-board-chips" />

这张表描述可能存在的器件。板级初始化函数按硬件修订选择要登记的表。

<Sdk id="legacy-board-select" />

调用方选择表和编号。i2c_register_board_info 把这些信息留给后续 adapter 注册。

<Sdk id="legacy-info-register" />

A/B 表有 `I2C_BOARD_INFO("g760a", 0x3e)`，C 表仍有 0x48、0x68 两项。板文件在启动时按 system_rev 选择表，i2c_register_board_info 的第一个参数 0 是目标适配器编号。登记的是实例信息。对应的编号适配器注册后，I2C 核心扫描已登记的信息并创建 client。旁边的 GPIO LED 和按键则展示另一条路径：板代码可先给 platform_device.dev.platform_data 一个指向板型参数结构的指针，再注册 platform_device，驱动从这份约定的 C 数据结构取参数。i2c_board_info 和 platform_data 承担不同职责，不能互换。

| 换板时要改什么 | 旧式板文件 | 本板 DTS 和驱动的对应关系 |
| --- | --- | --- |
| 装在哪条总线、用哪个地址 | 适配器编号、board_info 的 type/addr | 将 sensor 放到正确的 I2C 父节点，填 compatible 与 reg |
| 某条线接哪个引脚、是否低有效 | 板型私有结构传编号、active_low 等字段，具体含义由驱动约定 | GPIO 描述符引用提供者，并在 GPIO specifier 编码极性；使用者按逻辑有效/无效操作 |
| 复位与时钟的动作顺序 | 板文件可能传函数指针，驱动也可自行实现时序 | binding 规定允许描述的资源或约束；申请资源、等待及错误回退仍由驱动实现 |
| 如何向应用提供图像 | 由驱动接入媒体框架 | 仍需 V4L2、媒体链和缓冲队列；改变板级描述不会自动产生一帧 |

**迁移练习。** 新版 PCB 仅将 RESET 换接到另一 GPIO，电平极性也反了。先在图纸标出提供者、bank 内偏移、板级反相和模组端有效电平，再改板级属性；检查驱动是否按描述符的逻辑值操作。若改的是 sensor 芯片型号，除了板级实例，还需核对驱动匹配表、ID、模式表、时序与接收端能力。这样能把“一块板的接线差异”和“一个驱动支持的新芯片”分别验证。接下来把板级描述编译进候选 DTB，观察它怎样进入内核。[DTS、DTB 与探测流程](devicetree.md)
