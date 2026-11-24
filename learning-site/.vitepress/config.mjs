import { defineConfig } from 'vitepress'
import { localSourceReader } from './local-source.mjs'

const sections = [
  ['从哪里开始', [
    ['完整学习大纲', '导航/学习大纲'],
    ['开发路线与实验状态', '导航/roadmap'],
    ['参考资料与题目出处', '导航/references'],
  ]],
  ['卷1　接手 RV1126B 与开发环境', [
    ['1.1　认识 RV1126B、摄像头模组与原理图', '01-开发环境/board#hardware'],
    ['1.2　分清 WSL、串口、ADB 与目标机', '01-开发环境/board#terminals'],
    ['1.3　Linux 命令、文件权限、进程与日志', '01-开发环境/board#files'],
    ['1.4　Git、SDK 目录与源码检索', '01-开发环境/board#source-search'],
    ['1.5　用 C 表达驱动里的数据和回调', '01-开发环境/function-pointers'],
    ['1.6　编译、链接、ELF、符号与交叉工具链', '01-开发环境/build'],
    ['1.7　从上电读到 PID 1', '01-开发环境/boot'],
  ]],
  ['卷2　从应用接口到第一个字符驱动', [
    ['2.1　应用文件 I/O 与 errno', '02-应用与字符驱动/file-io'],
    ['2.2　ARM64 同步异常与系统调用', '02-应用与字符驱动/arm64-syscall'],
    ['2.3　VFS 中的路径、设备号与一次打开', '02-应用与字符驱动/first-lesson#vfs'],
    ['2.4　模块、内建驱动与 Kbuild', '02-应用与字符驱动/kbuild'],
    ['2.5　字符设备号与 file_operations', '02-应用与字符驱动/char-fops'],
    ['2.6　传统 register_chrdev 注册法', '02-应用与字符驱动/register-chrdev'],
    ['2.7　显式 cdev、设备类与设备节点', '02-应用与字符驱动/cdev'],
    ['2.8　miscdevice 与每次打开的私有状态', '02-应用与字符驱动/miscdevice'],
    ['2.9　设计 read、write、ioctl、poll 和 mmap', '02-应用与字符驱动/io-contract'],
    ['2.10　多实例、错误回退与卸载', '02-应用与字符驱动/driver-lifetime'],
  ]],
  ['卷3　Linux 内核核心子系统', [
    ['3.1　进程、线程与资源共享', '03-Linux内核/process#tasks'],
    ['3.2　调度器与唤醒延迟', '03-Linux内核/调度器实现'],
    ['内存管理实现', '03-Linux内核/内存管理实现'],
    ['文件管理与 VFS', '03-Linux内核/文件管理'],
    ['3.3　ARM64 中断与通用 IRQ 子系统', '03-Linux内核/irq'],
    ['3.4　延后处理、等待队列与 completion', '03-Linux内核/deferred-work'],
    ['3.5　锁、原子操作与对象寿命', '03-Linux内核/locking'],
    ['3.6　时间、超时与跨层时间戳', '03-Linux内核/kernel-time'],
    ['3.7–3.9　缺页、伙伴系统与 SLUB', '03-Linux内核/memory'],
    ['3.10–3.12　挂载、写回与块层', '03-Linux内核/storage'],
    ['3.13–3.15　DMA、IOMMU 与共享缓冲', '03-Linux内核/dma'],
  ]],
  ['卷4　Linux 设备模型与板级资源', [
    ['4.1–4.3　设备模型、MMIO 与板文件', '04-设备模型与驱动子系统/device-model'],
    ['4.4–4.5　设备树与驱动绑定', '04-设备模型与驱动子系统/devicetree'],
    ['pinctrl 子系统', '04-设备模型与驱动子系统/pinctrl子系统'],
    ['GPIO 子系统', '04-设备模型与驱动子系统/GPIO子系统'],
    ['4.6–4.11　引脚、时钟、复位与电源', '04-设备模型与驱动子系统/pins'],
    ['4.12　I2C 与第一笔组合读', '04-设备模型与驱动子系统/i2c'],
    ['I2C 上篇 · 两根线与三种地址', '04-设备模型与驱动子系统/i2c-wire'],
    ['I2C 中篇 · 从设备树到寄存器读', '04-设备模型与驱动子系统/i2c-probe'],
    ['I2C 下篇 · 中断、等待与故障定位', '04-设备模型与驱动子系统/i2c-irq'],
  ]],
  ['卷5　从空白适配到 IMX415 第一帧', [
    ['5.1–5.4　模组适配与线性模式', '05-相机驱动实践/sensor-bringup'],
    ['5.5–5.9　D-PHY、CSI-2 与媒体绑定', '05-相机驱动实践/sensor'],
    ['从 open 到 VB2 取帧', '05-相机驱动实践/capture'],
    ['编写 V4L2 单帧采集程序', '05-相机驱动实践/capture-client'],
  ]],
  ['卷6　相机应用、编码与多路分流', [
    ['GStreamer 与 appsink', '06-相机应用与分流/gstreamer'],
    ['四路分流与动态照片', '06-相机应用与分流/multistream'],
  ]],
  ['卷7　成像、ISP 与高级控制', [
    ['ISP、IQ 与 3A', '07-成像与调校/isp'],
    ['HDR、AI ISP 与变焦', '07-成像与调校/advanced'],
  ]],
  ['卷8　内核诊断、裁剪、FrameScope 与答辩', [
    ['调试工具与告警排查', '08-诊断裁剪与面试/diagnostics'],
    ['内核裁剪、依赖与回归', '08-诊断裁剪与面试/trimming'],
    ['FrameScope 设计与验证', '08-诊断裁剪与面试/framescope'],
    ['项目答辩与面试追问', '08-诊断裁剪与面试/defense'],
  ]],
].map(([text, pages], index) => ({
  text,
  collapsed: index > 1,
  items: pages.map(([label, page]) => ({ text: label, link: '/' + page })),
}))

export default defineConfig({
  lang: 'zh-CN',
  title: 'RV1126B 驱动开发笔记',
  description: '从字符设备和内核机制到 IMX415 成像、调试与工程实作',
  base: '/rv1126b/',
  srcExclude: ['README.md'],
  vite: { plugins: [localSourceReader()] },
  themeConfig: {
    nav: [
      { text: '开发路线', link: '/导航/roadmap' },
      { text: 'Linux 底软', link: '/导航/kernel' },
      { text: '相机链路', link: '/导航/camera' },
      { text: '调试与裁剪', link: '/导航/observability' },
      { text: '答辩', link: '/08-诊断裁剪与面试/defense' },
    ],
    sidebar: sections,
    search: { provider: 'local' },
    outline: { level: [2, 3], label: '本章目录' },
    docFooter: { prev: '上一节', next: '下一节' },
    sidebarMenuLabel: '目录',
    returnToTopLabel: '返回顶部',
  },
})
