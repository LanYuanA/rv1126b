# 19　FrameScope 怎样定位录像卡顿

## 19.1 一个值得实现的具体问题

用户报“录像每隔几秒顿一下”。系统总 CPU 和可用内存可能都正常。工具应该能回答：**这段时间采集的 sequence 连续吗，已完成缓冲在等谁，写盘变慢是否反过来耗尽了捕获池？** 先给一次相机启动分配 session，把传感器模式、video node、时钟类型、应用 PID、输出分支附到观测上。缺少某一层的观测时，报告明确标“未知”。帧间隔的离线计算可以当第一个分析部件，完整工具仍属设计。

## 19.2 去作者仓库读哪段，回来自己补哪块

| 现有开源实现 | 具体读法 | 在本板增加的工作 |
| --- | --- | --- |
| BCC libbpf-tools 的 memleak | 对照用户端聚合和 BPF 端如何记录分配地址、大小、栈及释放 | 把分配生命周期和启流/停流对齐，跨多轮图区分预热常驻池与持续增长。[用户侧实现](https://github.com/iovisor/bcc/blob/master/libbpf-tools/memleak.c) · [BPF 侧实现](https://github.com/iovisor/bcc/blob/master/libbpf-tools/memleak.bpf.c) |
| Perfetto 的 ftrace 数据源 | 看事件如何进入已有的时间线，以及时钟/丢失如何影响解释 | 把 EOF、DQBUF、编码、写盘窗口关联，附来源、误差和不可见区间。[Perfetto 源仓库](https://github.com/google/perfetto) · [ftrace 采集](https://perfetto.dev/docs/getting-started/ftrace) |
| libbpf-bootstrap | 读 skeleton 加载、attach、事件消费和退出清理 | 独立实验内核支持时才增加 eBPF 后端，沿用相同的 session / 分析输入。[libbpf-bootstrap](https://github.com/libbpf/libbpf-bootstrap) |
| libcamera 的 pipeline handler | 看单个 request、stream 和完成 buffer 如何由应用框架关联 | 为本板实际可取得的槽位或帧序号建关联，保留一帧经分流后多个消费者的归还时间。[libcamera 的实现指南](https://github.com/libcamera-org/libcamera/blob/master/Documentation/guides/pipeline-handler.rst) |

## 19.3 设计三个可独立验证的模块

1. **能力探测与采集。** 输出 available、denied、absent、untested 等状态，来源为只读文件、应用埋点、ftrace 或选配 eBPF。统一事件字段至少要有来源、session、原始时间和时钟域、PID/TID、事件类型、序号/槽位或对象标识。高频路径写有界环形缓冲并统计丢失。内核分配可处在 IRQ 上下文，此处的 current PID 不能直接当资源所有者。
2. **关联和假设。** 同一 session 内，键取“队列+槽位+本次交付序号”，防止 index 周期复用造成串帧。分别计算 EOF→出队、出队→归还、编码提交→完成、写入→返回。只有同一时钟域或经过校准的时间才能相减；不可靠的关联只显示候选。观测到归还延迟增长且所有槽位在应用侧，能提出“下游持有过久”，仍需改一个消费者的速度复验。
3. **报告与回归。** 捕获异常前后有限窗口，导出事件和一张可重算的表。对同场景比较无工具、仅快照、开启事件三组，报告 CPU、RSS、P95/P99 帧间隔变化、事件丢失和样本量。裁剪前后复用相同定长负载；不把工具新增的开销误记为内核退化。

## 19.4 分配跟踪怎么避免一眼假的“泄漏 Top 10”

分配成功时记 `地址 → {大小、时间、调用栈标识、上下文}`，释放时查询并删除。实时维护计数、在用户态按大小区间、生命周期、栈和可归属的进程聚合。处理空地址、地址复用、已有对象先于观测窗口分配、无匹配的 free、map 满和事件缺失。把“在窗口结束仍存活”与“多轮完全停止后持续增长且可复现”分开。块分配与页分配使用不同事件/单位，不能相加而重复计数。源代码调用点使用匹配的 vmlinux 符号化。

当前固件缺 bpf syscall，不能运行要求该接口的用户态 loader。kprobes 也未开，这影响 kprobe 类挂点。已有 ftrace 和部分 kmem 事件可作基础。实验内核需逐项确认 syscall、目标 hook、权限、内存限制、所需的栈/符号能力；CO-RE 路径另查 BTF。不是每种 BPF 程序都需要 kprobe 或 BTF。若没有追到所有 free，只给出“疑似”并披露覆盖率。

## 19.5 用反例检验工具的诊断

| 隔离条件下的已知输入 | 应该看见的现象 | 误报检查 |
| --- | --- | --- |
| 日志回放人工删一行 | 报序号缺口并标记证据来自日志 | 不能指认 MIPI 出错 |
| 单支消费者受控延迟，队列有限 | 归还变慢或队列水位升，丢弃策略决定传播范围 | 只延迟备录时核对预览支是否受同一反压 |
| 重复开关流，启动时预分配后保持稳定 | 首轮高水位后平台化 | 不应判定每一轮都泄漏 |
| 模拟丢事件或跨不同时钟域 | 关联缺失或降级，统计完整度下降 | 不应生成负延迟或高置信度根因 |

**本节复盘**　说清用了哪个已存在的采集机制，自己实现的是哪段关联和诊断，拿一份能打破错误归因的数据作证。每个性能收益附测量条件；已复现的离线示例可以演示，eBPF 追踪和四路板端回归待开发。[案例答辩](defense.md)
