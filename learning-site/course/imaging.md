# 从单路图像到相机功能

先完成 [V4L2 单帧](capture.md)，能解释 NV12 的两个颜色分量区域与一个 memory plane，再做图像与产品功能。每章都给出可以先在 WSL 完成的部分和上板需要的证据。

| 正文 | 要动手的部分 | 板端验收 |
| --- | --- | --- |
| [GStreamer 管线](gstreamer.md) | 合成源、caps、tee、appsink 三个样本 | 在空闲 mainpath 验证 v4l2src 协商和 EOS |
| [ISP、IQ 与 3A](isp.md) | 用已保存的 NV12 求 Y 直方图，读 RKAIQ 服务 | 固定场景逐帧记录曝光、增益、颜色或噪声 |
| [HDR、AI ISP、镜头控制](advanced.md) | 对照两套 mode 表和 VC，计算数字变焦 ROI | 实际曝光合成、运动伪影、模型开销及镜头能力 |
| [四路输出与动态照片](multistream.md) | 合成预览、主备文件与 JPEG；核对容器、内容及解码 | 同 sensor 的并发矩阵、快门时间对齐、目标相册识别 |

历史记录只建立了线性 RAW10 到 4K NV12 的短时出图基线。阅读模式表、跑通合成分流和板上完整业务分别需要不同证据。
