# 08　新板从哪里改 DTS，内核又怎样创建 device

## 8.1 还没有 IMX415 时，先找对要修改的文件

在 WSL 的工作区根目录执行。先验证 include 关系，再观察基线的编译产物。DTS 是板级源码，DTSI 复用公共描述，DTB 是编译后的扁平设备树。启动时由引导器选择 DTB，内核展开后才有活动设备树。

~~~bash
sdk="$PWD/atk_dlrv1126b_linux6.1_sdk"
tree="$sdk/kernel-6.1/arch/arm64/boot/dts/rockchip"
rg -n '#include|imx415_0|&i2c3|csi_dphy_input0' "$tree/rv1126b-alientek-mipi720x1280.dts" "$tree/rv1126b-alientek.dtsi"
out="$sdk/output/kernel-baseline/normal"
dtb="$out/arch/arm64/boot/dts/rockchip/rv1126b-alientek-mipi720x1280.dtb"
"$out/scripts/dtc/dtc" -q -I dtb -O dts "$dtb" | grep -A15 'imx415_0@1a' | head -16
adb shell 'readlink -f /sys/bus/i2c/devices/3-001a/of_node'
~~~

SoC 文件 `rv1126b.dtsi` 描述 I2C3 寄存器区间 `0x21120000`、大小 `0x1000`、IRQ、时钟和默认关闭状态。板级 `rv1126b-alientek.dtsi` 重新打开 `&i2c3` 并选择实际的管脚组。候选顶层 `rv1126b-alientek-mipi720x1280.dts` 引入板级公共描述。同地址候选 sensor 在厂商文件中并存时，必须检查继承、最终 status 和活动树；移植新产品应只启用实际装配的同总线同地址器件。

## 8.2 把原理图翻译成一段节点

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

## 8.3 谁在什么时候调用 probe

~~~text
DTB 展开 → 创建 I2C 控制器 platform_device
             ↕ platform 总线匹配 rk3x 驱动
rk3x_i2c_probe → 注册 i2c_adapter → 枚举可用子节点 → 建立 i2c_client
                                                      ↕ I2C 总线 match
sensor_mod_init → i2c_add_driver → imx415_i2c_driver → imx415_probe(client, id)
~~~

device 和 driver 可以以任意先后注册。总线把能匹配的一对交给设备核心做 probe，依赖提供者未就绪可能返回 `-EPROBE_DEFER` 等待重试。具体驱动若把底层错误改写成 `-EINVAL`，表现就不同，要回到实际返回语句。`probe` 的职责是为这一个 client 建起可用实例。应用随后 open 视频节点走已注册的操作表。

### 从传感器另一端把图接完整

本板 `&csi2_dphy0` 的 `ports/port@0` 中，接收端 `csi_dphy_input0` 写 `remote-endpoint = <&imx415_out0>` 与 `data-lanes = <1 2 3 4>`。同一 DPHY 的 `port@1` 是输出。接新模组时把物理接线与**两边**的端点核对，以本 SDK 的第一路为例逐段填写：

~~~text
sensor.imx415_out0              ↔ DPHY.csi_dphy_input0
DPHY.csidphy0_out               ↔ CSI.mipi0_csi2_input
CSI.mipi0_csi2_output           ↔ CIF.cif_mipi_in0
CIF 输出接口.mipi_lvds_sditf     ↔ ISP 虚拟输入.isp_vir0
~~~

endpoint 下的 `reg=<1>` 由其父节点的地址规则解释，是端点编号。I2C 子节点的 `reg=<0x1a>` 则是从地址。两处都叫 reg，要先问“父总线是谁”。相机连线有误时，sensor 仍可能成功 probe，接收端的异步 notifier 却无法完成配对；先比较固件图和运行 media graph，再决定需改哪一端。

## 8.4 离线练习与新板的修改次序

先改**临时 DTB 副本**，观察 status 怎样进入产物。以下是纯文件实验，依赖本目录已有的候选 DTB。不动源码、不部署。第一个 `rg` 若找不到目标先停，核对反编译树路径。

~~~bash
(
set -eu
base="$PWD/atk_dlrv1126b_linux6.1_sdk/output/kernel-baseline/normal"
tools="$base/scripts/dtc"
src="$base/arch/arm64/boot/dts/rockchip/rv1126b-alientek-mipi720x1280.dtb"
lab=$(mktemp -d)
"$tools/dtc" -q -I dtb -O dts "$src" > "$lab/before.dts"
rg -n 'i2c@21120000|imx415_0@1a' "$lab/before.dts"
cat > "$lab/lesson.dts" <<'DTS'
/dts-v1/;
/plugin/;
/ {
    fragment@0 {
        target-path = "/i2c@21120000/imx415_0@1a";
        __overlay__ { status = "disabled"; };
    };
};
DTS
"$tools/dtc" -@ -I dts -O dtb -o "$lab/lesson.dtbo" "$lab/lesson.dts"
"$tools/fdtoverlay" -i "$src" -o "$lab/after.dtb" "$lab/lesson.dtbo"
"$tools/dtc" -q -I dtb -O dts "$lab/after.dtb" > "$lab/after.dts"
diff -u "$lab/before.dts" "$lab/after.dts" || test $? -eq 1
echo "$lab"
)
~~~

本机用候选 DTB 实跑，反编译前后的差异仅在 `/i2c@21120000/imx415_0@1a` 增加 `status = "disabled"`。这验证了路径与离线 overlay 生效，活动设备树继续由当次引导使用的 DTB 决定。

真正适配时，先选与板修订一致的顶层 DTS → 在板级文件下启用实际总线和管脚组 → 添加 sensor 及资源 → 从 sensor、DPHY、CSI、CIF 到 ISP 接通所有 endpoints → 打开配套驱动 Kconfig → 编译并反编译候选 → 核对备份和恢复入口后才讨论部署。每一阶段保留能回退的一份，验证次序是活动树、client、读 ID、媒体图、首帧。dtc 主要检查描述能被编码；它测不到供电电压、排线方向或实际启动选择。

**追问**　若有 client 却无 driver 链接，可能在哪些阶段？检查驱动是否内建或已载入、compatible、探测错误与依赖。三根控制线各有自己的提供者和使用者。[引脚和电源](pins.md)
