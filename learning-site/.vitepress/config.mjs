import { defineConfig } from 'vitepress'
import { localSourceReader } from './local-source.mjs'

const chapters = [
  ['起点与课程地图', [
    ['课程树与实验状态', 'roadmap'],
    ['参考资料与题目出处', 'references'],
  ]],
  ['第一篇　接手一块新板', [
    ['01　新板、串口与运行基线', 'board'],
    ['02　交叉编译与启动产物', 'build'],
  ]],
  ['第二篇　Linux 内核与字符驱动', [
    ['基础讲义　从函数指针到 file_operations', 'function-pointers'],
    ['03　fd、系统调用与 VFS', 'first-lesson'],
    ['04　写出第一个字符驱动', 'char-driver'],
    ['05　GIC、中断与并发锁', 'interrupts'],
    ['实作　poll、进程与调度', 'process'],
    ['06　页表、分配器与 DMA', 'memory'],
    ['07　文件系统与录像写回', 'storage'],
  ]],
  ['第三篇　板级适配', [
    ['08　DTS、DTB 与设备模型', 'devicetree'],
    ['09　引脚、时钟、电源与 PM', 'pins'],
    ['10　I2C 两类驱动与 probe', 'i2c'],
    ['I2C 上篇　两根线与三种地址', 'i2c-wire'],
    ['I2C 中篇　从设备树到寄存器读', 'i2c-probe'],
    ['I2C 下篇　中断、等待与故障定位', 'i2c-irq'],
  ]],
  ['第四篇　从像素到应用', [
    ['11　模式表、CSI-2 与媒体图', 'sensor'],
    ['12　open 到 VB2 取帧', 'capture'],
    ['实作　写单帧采集程序', 'capture-client'],
    ['13　GStreamer 与 appsink', 'gstreamer'],
  ]],
  ['第五篇　成像与并发产品功能', [
    ['14　ISP、IQ 与 3A', 'isp'],
    ['15　HDR、AI ISP 与变焦', 'advanced'],
    ['16　四路分流与动态照片', 'multistream'],
  ]],
  ['第六篇　内核工程与答辩', [
    ['17　调试工具与告警排查', 'diagnostics'],
    ['18　裁剪、依赖与回归', 'trimming'],
    ['19　FrameScope 项目实作设计', 'framescope'],
    ['20　项目答辩与面试追问', 'defense'],
  ]],
].map(([text, lessons], index) => ({
  text,
  collapsed: index > 1,
  items: lessons.map(([label, page]) => ({ text: label, link: '/course/' + page })),
}))

export default defineConfig({
  lang: 'zh-CN',
  title: 'RV1126B 驱动开发教材',
  description: '从字符设备和内核机制到 IMX415 成像、调试与工程实作',
  base: '/rv1126b/',
  srcExclude: ['README.md'],
  vite: { plugins: [localSourceReader()] },
  themeConfig: {
    nav: [
      { text: '课程树', link: '/course/roadmap' },
      { text: 'Linux 底软', link: '/course/kernel' },
      { text: '相机链路', link: '/course/camera' },
      { text: '调试与裁剪', link: '/course/observability' },
      { text: '答辩', link: '/course/defense' },
    ],
    sidebar: chapters,
    search: { provider: 'local' },
    outline: { level: [2, 3], label: '本章目录' },
    docFooter: { prev: '上一节', next: '下一节' },
    sidebarMenuLabel: '课程目录',
    returnToTopLabel: '返回顶部',
  },
})
