# 14　RAW 为什么还不能直接当作彩色照片

## 14.1 用已经采到的图理解 ISP 的输入输出

板上 sensor 每个 Bayer 位置主要测一个颜色分量。黑电平补偿给传感器暗信号找零点，去马赛克重建彩色分量，白平衡调整通道比例，颜色矩阵把 sensor 响应映射到目标色彩空间，降噪、锐化、色调处理也影响最终观感。实际硬件处理顺序及模块开关依 ISP 与 IQ 配置。本板短时实测的终点是 ISP 输出 NV12。若把 RAW10 当 NV12 打开，得到彩块不能直接定性为传感器损坏。

在 WSL 从已有 `output/camera-check/frame.nv12` 计算亮度码值统计，不需要再次占用摄像头。适用前提是基线的宽高、stride 和紧排布局，且没有额外 header。

~~~python
from pathlib import Path
from collections import Counter
w, h = 3840, 2160
data = Path("output/camera-check/frame.nv12").read_bytes()
assert len(data) == w*h*3//2
hist = Counter(data[:w*h])
print("Y 范围", min(hist), max(hist))
print("暗亮端占比", sum(hist[i] for i in range(9))/(w*h),
      sum(hist[i] for i in range(247, 256))/(w*h))
~~~

对整帧计算的比例只描述 Y 码值分布。没有固定场景、色卡、曝光和色彩范围信息时，不能单靠这个数说调参有提升。若 UV 顺序错，会出现明显偏色而 Y 的直方图几乎不变。

## 14.2 3A 是跨帧的反馈系统

~~~text
第 n 帧 RAW → ISP 统计节点（亮度、色彩、必要时对焦统计）
     → RKAIQ 根据场景和 IQ 标定求解 → ISP 参数队列 / sensor 曝光与增益 / 可用镜头执行器
     → 指定或后续帧应用 → 继续测量
~~~

AE 估计目标亮度，权衡曝光时间、模拟/数字增益、帧周期和运动模糊。AWB 估计光源，协调通道以得到可接受的中性灰。AF 若有对焦机构，按对焦指标改变合焦位置。读 ISP statistics 的 fd 和写入 ISP params 的 fd 服务于闭环。SDK 示例 `rkaiq_3A_server.cpp` 先用 sensor entity 名和 IQ_PATH 建立上下文，再 `prepare`，随后 `start`；这一份代码可见 NORMAL 模式参数。板上已有服务运行，不能把另一份应用中的 prepare 参数当作在板服务的实时配置。

<Sdk id="rkaiq" />

~~~bash
adb shell 'ps | grep -i rkaiq; media-ctl -p -d /dev/media3'
rg -n 'sysctl_(init|prepare|start)' atk_dlrv1126b_linux6.1_sdk/external/camera_engine_rkaiq/rkaiq_3A_server
~~~

## 14.3 设计一次能解释的画质实验

固定光源、构图、曝光模式和稳定时间，让灰卡、亮部与暗部同时入画。先连续保存多帧及实际曝光/增益，统计同一区域的平均亮度与帧间标准差。再只改变一个控制变量，如在支持的手动曝光条件下缩短积分时间，比较亮度、噪声与运动拖影。若结果偶尔回跳，核对 AE 是否仍持有控制权、控制更新实际在哪一帧生效。对比 IQ 文件时保留模组、镜头、模式与文件版本，避免把换灯造成的差异归给算法。

**复盘**　提高模拟增益能把过曝高光细节找回来吗？饱和采样已损失信息。要覆盖高光和暗部，需要从采样曝光策略开始，下节分析 HDR、AI ISP 及镜头控制的门槛。[HDR 与变焦](advanced.md)
