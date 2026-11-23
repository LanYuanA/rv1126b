# 课程树与学习顺序

主线用同一块 RV1126B 贯穿。已知参考基线是原厂 Linux 6.1.141、IMX415 四 lane D-PHY、经 ISP 短时取得 3840×2160 NV12。各章的实验目标和已有实测单独标注。

```text
RV1126B 课程
├─ 1. 准备
│  ├─ C 结构体、函数指针、位运算、errno
│  └─ 交叉编译、Kconfig、Image / 模块 / DTB、串口与恢复
├─ 2. Linux 底软
│  ├─ 系统调用、fd、VFS 与字符设备
│  ├─ ARM64 异常、GIC、IRQ、等待队列与调度
│  ├─ 进程地址空间、页表与缺页、伙伴系统与 SLUB
│  ├─ DMA、CMA、IOMMU、DMA-BUF
│  └─ VFS、页缓存、写回、fsync 与录像落盘
├─ 3. 驱动框架与板级适配
│  ├─ 设备、总线、驱动、match、probe、remove
│  ├─ DTS / OF、I2C adapter 与 client
│  └─ pinctrl、GPIO、时钟、regulator、runtime PM
├─ 4. 相机出图
│  ├─ IMX415 上电读 ID、模式表、曝光与增益
│  ├─ CSI-2 / D-PHY、CIF、ISP、Media Controller
│  └─ V4L2 subdev 与 video node、VB2、DMA 完成与 DQBUF
├─ 5. 图像与产品功能
│  ├─ RAW / Bayer、ISP、RKAIQ、3A 与 IQ
│  ├─ 线性模式、HDR、AI ISP 支持验证
│  └─ 单传感器分流、录像写盘、并发拍照、动态照片
└─ 6. 系统调试与复盘
   ├─ /proc、ftrace、Tracepoint、选修 eBPF
   ├─ FrameScope、首帧/丢帧/内存/写盘问题
   └─ 配置裁剪、回归、项目证据与面试案例
```

## 每课怎么学

先跑最小实验，预测输出，记录实际现象，再点开源码串起数据流。碰到错误时保留首条具体错误，写明假设、验证、改动和回归。每轮聚焦一小节，确认理解后再进入下一节。面试题从章节和实测案例派生，答案附条件和证据。

| 从哪里开始 | 学到什么算完成 |
| --- | --- |
| [第一课：fd 与字符设备](first-lesson.md) | 能分清设备节点、设备号、一次 open 的 fd 和驱动回调 |
| [内核与驱动基础](kernel.md) | 能从一次摄像头操作举例解释 VFS、IRQ、内存、调度及驱动绑定 |
| [设备树到应用取帧](camera.md) | 能用日志和拓扑定位失败发生在 probe、链路、采集还是显示 |
| [ISP、HDR 与多路分流](imaging.md) | 能解释功能的硬件边界，给出每增加一路的量化结果 |
| [FrameScope 与内核实验](observability.md) | 能从内核调用点解释观测数据的含义、采样误差与开销 |

首版包含课程树、分册导读、第一课复现实验和资料索引。后续章节的待做实验会在实测后扩展成完整讲义。
