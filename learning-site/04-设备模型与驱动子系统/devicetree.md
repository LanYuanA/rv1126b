# 一处板级修改怎样走到 probe

<script setup>
import exampleFile from '../examples/disable-imx415-overlay.dts?url'
</script>

## 4.4 DTS、DTSI 与最后启动的那份 DTB {#dtb}

在 WSL 的工作区根目录执行。先验证 include 关系，再观察基线的编译产物。DTS 是板级源码，DTSI 复用公共描述，DTB 是编译后的扁平设备树。启动时由引导器选择 DTB，内核展开后才有活动设备树。

~~~bash
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
tree="$sdk/kernel-6.1/arch/arm64/boot/dts/rockchip"
rg -n '#include|imx415_0|&i2c3|csi_dphy_input0' "$tree/rv1126b-alientek-mipi720x1280.dts" "$tree/rv1126b-alientek.dtsi"
out="$sdk/output/kernel-baseline/normal"
dtb="$out/arch/arm64/boot/dts/rockchip/rv1126b-alientek-mipi720x1280.dtb"
"$out/scripts/dtc/dtc" -q -I dtb -O dts "$dtb" | rg -A15 'imx415_0@1a'

~~~

SoC 文件 `rv1126b.dtsi` 描述 I2C3 寄存器区间 `0x21120000`、大小 `0x1000`、IRQ、时钟和默认关闭状态。板级 `rv1126b-alientek.dtsi` 重新打开 `&i2c3` 并选择实际的管脚组。候选顶层 `rv1126b-alientek-mipi720x1280.dts` 引入板级公共描述。同地址候选 sensor 在厂商文件中并存时，必须检查继承、最终 status 和活动树；移植新产品应只启用实际装配的同总线同地址器件。

**先学会按父节点读 cell。** 本版 SoC 根节点使用一格地址和一格长度，所以控制器的 reg 有两格。I2C3 自己规定一格地址、零格长度，sensor 的 reg 只有从地址一格。ports 下的 port@1 则按图结构使用编号。尖括号中的一格通常是 32 位，含义取决于父总线或提供者的 binding。label 用于源码引用，编译时 &引用 可编码成 phandle；反编译后可能只见数字，仍能经目标节点的 phandle 找回关系。status 未写或为 okay 的节点按可用处理，父总线也必须可用才能枚举子设备。

~~~bash
tree=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n -A5 'data-lanes:|link-frequencies:' "$tree/Documentation/devicetree/bindings/media/video-interfaces.yaml"
rg -n '#include' "$tree/arch/arm64/boot/dts/rockchip/rv1126b-alientek-mipi720x1280.dts"
~~~

binding 给属性的类型、含义和顺序提供约定。例如 data-lanes 的数组位置表示逻辑 lane，值表示物理 lane；link-frequencies 表达允许的链路频率，单位 Hz。schema 能约束能用哪些字段和类型；判断本版驱动究竟消费了哪个字段还需看 parser 和驱动。编译 DTB 的完整 Kbuild 命令、ARCH、CROSS_COMPILE 和 O= 沿用[本地构建基线](../01-开发环境/build.md)。

### 把原理图翻译成一段节点

先从原理图抄出插座到 SoC 的 SCL/SDA、XCLK、RESET、POWER、供电和 CSI 差分对。有模组手册才能填写电平、上电时序和可用输入时钟。下面是本板第一颗的关键片段，用它学习写法。实际工程还需配套 DPHY/CIF/ISP 节点，后文解释每一项。

~~~text
&i2c3 {
    status = "okay";
    pinctrl-0 = <&i2c3m1_pins>;
    imx415_0: imx415_0@1a {
        compatible = "sony,imx415";
        reg = <0x1a>;
        clocks = <&cru CLK_MIPI0_OUT2IO>;
        clock-names = "xvclk";
        reset-gpios = <&gpio4 RK_PA0 GPIO_ACTIVE_LOW>;
        power-gpios = <&gpio4 RK_PA2 GPIO_ACTIVE_HIGH>;
        pinctrl-names = "default";
        pinctrl-0 = <&cam_clk0_pins>;
        rockchip,camera-module-index = <0>;
        rockchip,camera-module-facing = "back";
        rockchip,camera-module-name = "default";
        rockchip,camera-module-lens-name = "default";
        port {
            imx415_out0: endpoint {
                remote-endpoint = <&csi_dphy_input0>;
                data-lanes = <1 2 3 4>;
            };
        };
    };
};
~~~

| 输入与编码 | 谁取、存到哪里 | 怎样证实生效 / 写错会看到什么 |
| --- | --- | --- |
| `imx415_0:`、`@1a`、`reg=<0x1a>` | label 给源码引用；unit-address 方便识别；I2C core 从 reg 建立 `client->addr`。父节点规定一格地址、零格长度 | 运行路径 `3-001a`。把 8 位读写地址照填为 reg 会发到别的地址 |
| `compatible` | OF 与驱动的 match table 比对，设备模型据此选择候选 driver | 比较活动树字符串与匹配表，再看 driver 符号链接和日志 |
| `clocks`、`clock-names` | phandle 指 CRU、后面一格选 CRU 输出；consumer 以名字 `xvclk` 取句柄 | probe 得句柄，上电时才设频率与 enable；示波器测插座时钟才是引脚波形证据 |
| `reset-gpios / power-gpios` | GPIO bank、bank 内偏移、极性标志由 gpiolib 解析为 descriptor | 对照 `reset_gpio / power_gpio` 和上电代码的逻辑值，再核实板上电平 |
| `pinctrl-names / pinctrl-0` | 状态列表索引 0 对应 default，phandle 指 pin group | 控制器的组用于 SCL/SDA，sensor 的组用于 XCLK。错组时控制器可注册而引脚无波形 |
| 四个 `rockchip,camera-module-*` | `imx415_probe` 读 index、facing、name、lens-name，保存到这颗 sensor 的私有结构 | index、facing 参与 subdev 命名；模组/镜头字符串供信息查询。缺字段走模组信息错误分支 |
| `port/endpoint/remote-endpoint` | graph 描述本端口和远端端点，接收端异步匹配使用固件节点关系 | 沿两端引用检查互指、端口编号和最终 media link |
| `data-lanes` | V4L2 fwnode parser 填到 `bus_cfg.bus.mipi_csi2`。数值是物理 lane 的索引序列 | 驱动依据数量选择模式表。顺序还需匹配模组和接收器，四个数不能证明信号完整性 |

<Sdk id="board-dts" />

### 从传感器另一端把图接完整

本板 `&csi2_dphy0` 的 `ports/port@0` 中，接收端 `csi_dphy_input0` 写 `remote-endpoint = <&imx415_out0>` 与 `data-lanes = <1 2 3 4>`。同一 DPHY 的 `port@1` 是输出。接新模组时把物理接线与**两边**的端点核对，以本 SDK 的第一路为例逐段填写：

~~~text
sensor.imx415_out0              ↔ DPHY.csi_dphy_input0
DPHY.csidphy0_out               ↔ CSI.mipi0_csi2_input
CSI.mipi0_csi2_output           ↔ CIF.cif_mipi_in0
CIF 输出接口.mipi_lvds_sditf     ↔ ISP 虚拟输入.isp_vir0
~~~

endpoint 下的 `reg=<1>` 由其父节点的地址规则解释，是端点编号。I2C 子节点的 `reg=<0x1a>` 则是从地址。两处都叫 reg，要先问“父总线是谁”。相机连线有误时，sensor 仍可能成功 probe，接收端的异步 notifier 却无法完成配对；先比较固件图和运行 media graph，再决定需改哪一端。

### 用离线 overlay 隔离一个变量

先改**临时 DTB 副本**，观察 status 怎样进入产物。以下是纯文件实验，依赖本目录已有的候选 DTB。不动源码、不部署。第一个 `rg` 若找不到目标先停，核对反编译树路径。

<a :href="exampleFile" download="disable-imx415-overlay.dts">完整离线设备树 overlay</a>，仓库路径为 `learning-site/examples/disable-imx415-overlay.dts`。

~~~bash
(
set -eu
base="$PWD/atk_dlrv1126b_linux6.1_sdk/output/kernel-baseline/normal"
tools="$base/scripts/dtc"
src="$base/arch/arm64/boot/dts/rockchip/rv1126b-alientek-mipi720x1280.dtb"
lab=$(mktemp -d)
trap 'rm -rf -- "$lab"' EXIT
"$tools/dtc" -q -I dtb -O dts "$src" > "$lab/before.dts"
rg -n 'i2c@21120000|imx415_0@1a' "$lab/before.dts"
"$tools/dtc" -@ -I dts -O dtb -o "$lab/lesson.dtbo" learning-site/examples/disable-imx415-overlay.dts
"$tools/fdtoverlay" -i "$src" -o "$lab/after.dtb" "$lab/lesson.dtbo"
"$tools/dtc" -q -I dtb -O dts "$lab/after.dtb" > "$lab/after.dts"
diff -u "$lab/before.dts" "$lab/after.dts" || test $? -eq 1

)
~~~

本机用候选 DTB 实跑，反编译前后的差异仅在 `/i2c@21120000/imx415_0@1a` 增加 `status = "disabled"`。这验证了路径与离线 overlay 生效，活动设备树继续由当次引导使用的 DTB 决定。

真正适配时，先选与板修订一致的顶层 DTS → 在板级文件下启用实际总线和管脚组 → 添加 sensor 及资源 → 从 sensor、DPHY、CSI、CIF 到 ISP 接通所有 endpoints → 打开配套驱动 Kconfig → 编译并反编译候选 → 核对备份和恢复入口后才讨论部署。每一阶段保留能回退的一份，验证次序是活动树、client、读 ID、媒体图、首帧。dtc 主要检查描述能被编码；它测不到供电电压、排线方向或实际启动选择。

## 4.5 match 选中以后，probe 还可能在哪里失败？ {#probe}

把设备和驱动看成两份独立登记。若设备先出现，稍后驱动注册时，总线遍历已有设备查找匹配者。若驱动先出现，device_add 后的探测流程遍历候选驱动。两种先后最终都要由总线 match 选择，再由驱动核心协调 probe。查看 I2C 的匹配函数，找到 OF、ACPI、传统 ID 表各自的判断；在本板上重点对照活动 compatible 与 imx415_i2c_driver.driver.of_match_table。

<Sdk id="device-attach-match" />

匹配成功后，驱动核心才准备实际 probe。

<Sdk id="device-really-probe" />

通用探测路径在准备资源后交给总线或驱动回调。I2C 的匹配依据见下段。

<Sdk id="i2c-match" />

总线比对固件描述和 ID 后，最终使用实际驱动登记的探测函数。

<Sdk id="imx415-driver" />

~~~text
client 已建立 + driver 已登记 → match → 准备资源 → 上电 → 普通模式读 ID
 → 注册 V4L2 subdev → 启用 runtime PM → 返回成功，绑定稳定
                                    ↓ 运行中另一路径
应用 open 视频节点 → VFS / V4L2 / 采集端 → 配置、排队、STREAMON
~~~

**亲自跟一个错误码。** 在 WSL 执行，先遮住 return 行，预测资源提供者尚未就绪时上层会得到什么。沿本版代码对照结果，再判断是否能等到 deferred probe 重试。

~~~bash
sensor=atk_dlrv1126b_linux6.1_sdk/kernel-6.1/drivers/media/i2c/imx415.c
rg -n -A5 'xvclk = devm_clk_get|ret = imx415_configure_regulators|ret = imx415_check_sensor_id|ret = v4l2_async_register_subdev_sensor' "$sensor"
rg -n -A11 'if \(imx415->is_thunderboot\)' "$sensor" | rg 'skip sensor id|imx415_read_reg|id != CHIP_ID'
~~~

<Sdk id="sensor-probe-resources" />

拿到并准备资源后才有条件执行普通读 ID。

<Sdk id="imx415-check-id" />

读到 ID 只验证控制链。向媒体框架发布子设备还有独立的成功和错误分支。

<Sdk id="sensor-probe-cleanup" />

这个时钟分支遇到错误指针统一返回 −EINVAL。如果底层原本返回 −EPROBE_DEFER，驱动核心在这里收不到该返回值，不能据此推断此分支会自动延迟重试。相比之下，configure_regulators 的失败分支原样 return ret；只有实际传播到核心的延迟错误，或核心的供应者依赖检查等相应路径，才能解释延迟状态。reset GPIO 申请失败则先警告。读懂“返回、警告后继续、进入错误标签”三种控制流，比只摘错误字符串更能缩小范围。

| 观察到的现象 | 该查哪一步 | 仍缺哪项证据 |
| --- | --- | --- |
| client 存在，未见 probe 内的版本日志 | 查候选驱动配置、注册状态、匹配表和日志窗口 | 无日志可能因日志范围不全；尚不能断言不匹配 |
| 核心报告等待供应者或延迟探测 | 查依赖者与供应者实际状态，有权限时对照 debugfs 的 devices_deferred | 需要区分尚未进入回调与回调显式返回延迟 |
| 出现 Unexpected sensor id | 已进入读 ID 分支，保留 client 名称、打印的 id 与 ret | ret 若表明传输失败，打印的零可能只是初值。仅有此行不足以判断实际芯片型号 |
| 成功读 ID，后续异步注册失败 | 找 err_clean_entity、err_power_off、err_free_handler 的逆序收尾 | 确认日志来自同一实例与同次启动。已读到 ID 并不保证媒体链已就绪 |

同一驱动还有 thunderboot 跳过 ID 检查的分支；只有明确执行读事务的证据才能写“实读芯片 ID”。remove 通常针对已成功绑定的实例，撤销 subdev、控制项及运行 PM 等；probe 中途失败则从相应标签回退。两条退出路径的起始状态不同。应用反复 open 针对的是已经发布的文件操作表，通常不会因此重新匹配总线设备。

**复盘。** 先口述从板文件或 DTB 到 client 的过程，再从 client 说到 ID 成功、子设备注册和首帧。每一步都给出可以检查的一个文件、符号或日志。下一节拿本板的 SCL、SDA、XCLK 分别核对管脚复用与资源提供者。[引脚与供电](pins.md)
