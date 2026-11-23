# 10　I2C 控制器、总线和 IMX415 如何合成一次读 ID

初次学习可按三篇正式讲义顺读，本页也可用作查找调用链的索引。

| 从哪个问题开始 | 正式讲义与实验 |
| --- | --- |
| 读一个字节，为什么先向总线写两个字节？ | [上篇 · 第 1～3 讲，手解波形、区分地址、辨认四个内核对象](i2c-wire.md) |
| DTS 中的 `reg` 怎样变成 `client->addr`？ | [中篇 · 第 4～6 讲，反编译 DTB、跟读 probe、编译消息实验](i2c-probe.md) |
| 硬件结束后，哪一个线程拿走结果？ | [下篇 · 第 7～9 讲，跟读中断、按证据分诊、复盘两路真实日志](i2c-irq.md) |

## 10.1 先找两类驱动

~~~bash
cd atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'rk3x_i2c_probe|i2c_add_adapter|i2c_add_numbered_adapter|master_xfer' drivers/i2c/busses/i2c-rk3x.c
rg -n 'of_i2c_register_devices|i2c_new_client_device' drivers/i2c/i2c-core-of.c
rg -n 'imx415_of_match|imx415_i2c_driver|i2c_add_driver|imx415_probe' drivers/media/i2c/imx415.c
adb shell 'ls -ld /sys/class/i2c-adapter/i2c-3; ls -l /sys/bus/i2c/devices/3-001a/driver'
~~~

`platform_driver` 控制 SoC 的 I2C 外设，知道寄存器、IRQ、时钟以及如何产生 SCL。`i2c_adapter` 代表能发起传输的一条总线；`i2c_client` 表示总线上一个特定地址；`i2c_driver` 知道这个型号的寄存器协议。换个主控仍可沿用传感器的寄存器访问逻辑。芯片的 7 位从地址 `0x1a`、芯片内部寄存器地址 `0x311a`、读回的芯片 ID 字节 `0xe0` 是三种数值。

## 10.2 按线上的时间读两条消息

IMX415 的寄存器地址宽 16 位。取 `imx415_read_reg` 中最关键的字段读，省略缓冲初始化与长度校验。

~~~c
msgs[0].addr = client->addr;
msgs[0].len = 2;
msgs[0].buf = (u8 *)&reg_addr_be;
msgs[1].addr = client->addr;
msgs[1].flags = I2C_M_RD;
msgs[1].len = len;
ret = i2c_transfer(client->adapter, msgs, ARRAY_SIZE(msgs));
~~~

<Sdk id="i2c-read" />

读 ID 的正常组合事务：START → 从地址+W → `31 1a` → repeated START → 从地址+R → 读一个字节 → 主机结束本次读 → STOP。上面 `reg_addr_be` 保证高字节先发，第二条消息的缓冲接收返回值。`i2c_transfer` 成功时返回已完成的**消息数**，这里期望 2。单条写使用 `i2c_master_send` 时判断的是**字节数**。这份 sensor helper 将不完整传输归成 `-EIO`，上层只打印一个 errno 时可能已经丢失更细的控制器原因。[Linux 6.1 I2C 协议](https://docs.kernel.org/6.1/i2c/i2c-protocol.html)

### 再往下一层，谁碰控制器寄存器

`imx415_read_reg` 提交消息之后，I2C core 依据 adapter 的 algorithm 把工作交给 `rk3x_i2c_xfer`。这块控制器在自己的 platform probe 中用 `devm_platform_ioremap_resource(pdev, 0)` 映射 SoC 直连寄存器区，用 `platform_get_irq` 取得 Linux IRQ，再用 `devm_request_irq` 注册 `rk3x_i2c_irq`。外设寄存器映射的地址要通过驱动 I/O 访问器使用；IMX415 的内部寄存器需要走总线事务，二者访问方式不同。

在 `rk3x_i2c_xfer_common` 查 `rk3x_i2c_start` 及 `wait_event_timeout(i2c->wait, !i2c->busy, ...)`。普通中断驱动路径启动硬件后由中断处理推进控制器状态、结束后唤醒等待者；代码还有轮询入口。这样，上一卷的“中断、条件和唤醒”在第一笔读 ID 时就实际用上了。确认控制器超时应从这条链取证，接收帧完成用的是另外的中断和等待队列。

<Sdk id="i2c-controller" />

## 10.3 probe 从匹配到可见实体的十步

<Sdk id="probe" />

1. 核心把匹配到的 `client` 传入。驱动分配 `struct imx415`，包含每颗的模式、资源和 `subdev`。
2. 读取模组信息及可选 HDR 初值。缺必须字段走 `-EINVAL`。
3. 解析 endpoint，按 lane 数选 supported_modes，按 HDR 选择当前模式。
4. 获取时钟、GPIO、pinctrl、regulators。看每个错误到底是直接返回、延后重试还是只打印警告。
5. `v4l2_i2c_subdev_init` 把 client、subdev 和回调表联系起来；初始化 controls。
6. `__imx415_power_on` 设置物理运行条件。根据正常模式和 thunderboot 分支分别阅读。
7. `imx415_check_sensor_id` 验证读回值。thunderboot 可以跳过检查，所以“probe 返回 0”能证明的范围依运行模式而定。
8. 初始化 media entity 与源 pad，生成带模组索引、朝向及总线地址的名称。
9. `v4l2_async_register_subdev_sensor` 发布 sensor，允许其他媒体组件随后匹配。
10. 激活 runtime PM。读失败沿 `err_power_off → err_free_handler → err_destroy_mutex` 回退，避免半初始化的实例对外可用。

## 10.4 两路日志为何只能得出一个有限结论

在 WSL 执行 `adb shell 'dmesg | grep -Ei "imx415|3-001a|4-001a" | tail -50'`。历史记录第一路有 `Detected imx415 id 0000e0`，说明这一次控制链到达了能返回该值的器件。第二路探测未成功。先分别看控制器存在性、client 的 of_node、模组是否实际装配、复位、XVCLK、电源和 SCL/SDA 上的 ACK。只凭第二路一行错误无法判断排线损坏。已有 driver 绑定时盲扫地址会和现场访问交错，读 sysfs 与已有日志已足够完成这节。

**追问**　正常 ID 与不存在的 CSI 线路能否共存？完全可以，两个物理接口承担不同职责。用能匹配的 ID 建立控制链基线后再看成像数据。[模式表与 CSI 媒体图](sensor.md)
