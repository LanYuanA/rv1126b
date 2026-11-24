# pinctrl 子系统

一块芯片的同一个 pad 可能接到 UART、时钟或 GPIO。驱动的时钟控制器已打开输出时，信号仍要经过正确的 pad 路由才会到达板上。pinctrl 将这层路由及电气属性组织成消费者可以按名字选择的状态。

## 1. 从物理 pin 到状态

| 名词 | 描述什么 | 示例 |
| --- | --- | --- |
| pin | 控制器编号体系中的一个 pad | 一条数据线的单个 pad |
| group | 由 provider 定义的一组 pin | UART 的 TX/RX |
| function | 选择该组可连接的芯片内部功能 | UART 复用或 GPIO 功能 |
| pinconf | 与电气行为相关的设置 | 上拉、输入施密特、驱动能力 |
| state | consumer 一次要应用的一组设置 | default 或低功耗 sleep |

provider 用 pinctrl_desc 注册能力。pctlops 负责组及 DT 映射等描述，pmxops 负责功能选择，confops 应用电气参数。consumer 通过 pinctrl 句柄拥有一组按名查找的状态，核心将每项状态表示成可以逐项应用的 settings。这与板级节点引用哪个 group 是两个方向，先看 provider 支持什么，再看 consumer 选了什么。

<Sdk id="pinctrl-register-provider" />

## 2. 沿 DTS 查到实际寄存器回调

~~~text
consumer 的 pinctrl-names[i] / pinctrl-i → 配置节点 phandle
 → pinctrl_dt_to_map → provider 的 dt_node_to_map
 → core 汇入命名 state 的 settings
 → pinctrl_select_state → pinctrl_commit_state
 → mux: pinmux_enable_setting → provider set_mux
 → config: pinconf_apply_setting → provider pinconf 回调
~~~

<Sdk id="pinctrl-parse-state" />

DT 解析生成映射。选择具名 state 后，commit 路径才逐项提交。

<Sdk id="pinctrl-apply-state" />

遇到复用设置时走 pinmux 分支，其他电气配置由 pinconf 处理。

<Sdk id="pinctrl-apply-mux" />

通用层传递组和功能编号。具体厂商回调负责写入 SoC 所需设置。

<Sdk id="rockchip-pinctrl-mux" />

逐层找传进去的 selector。消费者选择状态名。框架解析映射后才得到 group 和 function 选择值，硬件驱动再从组选出各 pin 的 mux 配置。看 commit_state 的先后和失败路径，注意返回失败意味着状态切换未能完整成功，排查要回到报错的具体 setting。脚位交给两个设备时，还要回读 GPIO 或 mux 申请路径与 provider 的约束，解释冲突发生在哪一步。

## 3. default 为什么经常没有显式 select？

device core 在 probe 前绑定 pinctrl，通常先选 init（若提供），否则选 default。成功 probe 后可在完成阶段切换 init 到 default。其他命名状态通常由框架的 PM 路径或驱动按需要使用，定义了 sleep 并不代表每个驱动都会在某个时刻自动应用它。先查是谁调用，再查选的是哪个名字。

<Sdk id="core-pinctrl-bind" />

## 4. 本节复盘

- **为什么设备树要有 pinctrl-0 和 pinctrl-names？** 索引将状态名称与一组 phandle 对应。一个状态可以组合多项配置，供框架一起应用。
- **pinctrl、GPIO 与 clock 分工是什么？** 复用与电气参数由 pinctrl 管理，GPIO 控制方向和电平，时钟框架选择频率并使能输出。实际 pad 波形取决于资源是否都满足。
- **为什么状态查找失败后设备仍然能用？** 先区分私有名称和 core 的标准 default 查找。历史 IMX415 日志有私有名称提示，第一路随后成功读到 ID。可分别查看 pinmux owner、时钟框架状态和引脚测量。见[板级引脚选择](pins.md#pinmux)。

在 WSL 把下列四个函数画成箭头。查看各段源码，为每条箭头写出实际传递的对象。

~~~bash
k=atk_dlrv1126b_linux6.1_sdk/kernel-6.1
rg -n 'pinctrl_dt_to_map\(|pinctrl_commit_state\(' "$k/drivers/pinctrl/"{devicetree,core}.c
rg -n 'pinmux_enable_setting\(|rockchip_pmx_set\(' "$k/drivers/pinctrl/"{pinmux,pinctrl-rockchip}.c
~~~
