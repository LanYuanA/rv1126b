# 4.12 用一笔 I2C 组合读检验上电结果

现在已经知道哪两根线承载 SCL/SDA，哪一个模式决定 XVCLK，以及普通 probe 在哪里释放复位。下一步只问一个可验证的问题：总线 3 上从地址 0x1a 的器件，是否在寄存器 0x311a 返回了期望的 0xe0？

~~~text
IMX415 驱动指定寄存器 → i2c_client 提供地址与 adapter
 → 两条 i2c_msg → i2c_transfer → adapter 的 master_xfer
 → 控制器在 SCL/SDA 上传输 → IRQ 推进状态机 → 等待者取得消息数
 → imx415_read_reg 返回值和输出参数 → imx415_check_sensor_id 作判断
~~~

下面三篇依次覆盖九个步骤。开始一篇前先写预测，到源码里检验，再用该篇末的练习复盘。

| 阅读顺序 | 跟什么代码 | 最后自己交付什么 |
| --- | --- | --- |
| [① 总线波形、地址、内核对象](i2c-wire.md) | 从板级节点分清 client、adapter、driver、algorithm | 画出 START、地址+写、两个寄存器地址字节、重复 START、地址+读、返回字节、主机 NACK 和 STOP |
| [② 枚举、匹配、消息缓冲](i2c-probe.md) | 反编译候选 DTB，追 client 的来源与两条消息的缓冲布局 | 编译内存中的传输实验，预测返回 2、1 和负错误码时调用者能得到什么 |
| [③ 控制器中断、失败分层、两路记录](i2c-irq.md) | 从 rk3x_i2c_xfer 追到 IRQ、等待条件与返回值 | 给两路探测各写一条证据结论，标出第二路的第一个未知环节 |

### 先自己判读两行现场数据

在 WSL 的工作区根目录执行。先按实例拆开，避免把另一根总线的失败套在已经出图的那路上。

~~~bash
rg 'imx415 [34]-001a:.*(Detected imx415 id|Unexpected sensor id)' output/camera-check/dmesg-before.log
sensor=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c
rg -n -A8 'ret = i2c_transfer\(client->adapter|ret = imx415_read_reg\(client, IMX415_REG_CHIP_ID' "$sensor"
~~~

<Sdk id="i2c-read" />

helper 成功才给输出缓冲赋值。调用者结合读值及错误判断芯片身份。

<Sdk id="imx415-check-id" />

第一路得到 Detected imx415 id 0000e0。第二路得到 Unexpected sensor id(000000), ret(-5)。跟进 helper 可知，第一条消息用大端的两个字节选择寄存器地址，第二条以 I2C_M_RD 请求一个字节。返回值以**完成消息数**计，等于 2 才把结果写进调用者的 val。数量不符时 helper 返回 −EIO，包含负的底层错误和正的短传输两种情况。外层 id 初值为 0，所以第二行不能证明线上收到零。要再定位，需要更下层的原始传输返回值或对应电气波形。

最后回到适配目标：控制链通过可以支撑下一步的模式寄存器配置。CSI lane、接收端链接、缓冲排队以及帧完成各有单独的证据；用一条正确 ID 不能跳过其中任何一项。[模式表与第一帧](../05-相机驱动实践/sensor.md)
