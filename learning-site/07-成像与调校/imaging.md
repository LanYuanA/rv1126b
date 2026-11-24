# 从单路图像到相机功能

先完成 [V4L2 单帧](../05-相机驱动实践/capture.md)，能解释 NV12 的两个颜色分量区域与一个 memory plane，再做图像与产品功能。每章都给出可以先在 WSL 完成的部分和上板需要的证据。

| 正文 | 要动手的部分 | 板端验收 |
| --- | --- | --- |
| [GStreamer 管线](../06-相机应用与分流/gstreamer.md) | 合成源、caps、tee、appsink 三个样本 | 在空闲 mainpath 验证 v4l2src 协商和 EOS |
| [7.1 光学、曝光、噪声与 Bayer 采样](optics-exposure.md) | 比较同亮度的曝光/增益模型和 Bayer 相位 | 同场景实测读回、噪声与拖影 |
| [7.2 像素布局](pixel-layout.md) · [7.3 ISP 流程](isp-pipeline.md) | 用 4×4 NV12 反例和 ISP 小信号模型区分布局与处理 | 固定元数据、图像、统计与参数，再找变化层 |
| [7.4 RKAIQ 控制路径](rkaiq-control.md) · [7.5 自动曝光](auto-exposure.md) | 用历史拓扑核对三个数据方向，用离线反馈模型观察过冲与稳定 | 固定场景逐帧记录曝光、增益、统计及图像 |
| [7.6 自动白平衡](auto-white-balance.md) · [7.7 自动对焦](auto-focus.md) | 比对灰卡通道比例、峰值和迟滞 | 固定光源并检查实际镜头执行器与光学响应 |
| [7.8 多曝光 HDR](hdr-exposure.md) · [7.9 AI ISP](ai-isp.md) | 复算 HDR 行值与 AI ISP 层级证据 | 验证曝光合成、运动伪影、模型开销 |
| [光学变焦与数字变焦](advanced.md) | 计算数字变焦 ROI | 镜头能力、裁剪与跟踪 |
| [四路输出](../06-相机应用与分流/multistream.md) · [动态照片](../06-相机应用与分流/motion-photo.md) | 合成预览、主备文件与 JPEG；核对容器、内容及解码 | 同 sensor 的并发矩阵、快门时间对齐、目标相册识别 |

历史记录只建立了线性 RAW10 到 4K NV12 的短时出图基线。阅读模式表、跑通合成分流和板上完整业务分别需要不同证据。
