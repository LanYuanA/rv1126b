import { defineConfig } from 'vitepress'

const chapters = [
  { text: '从这里开始', items: [
    { text: '课程树与学习顺序', link: '/course/roadmap' },
    { text: 'GitHub 资料与面试题', link: '/course/references' },
  ] },
  { text: 'Linux 底软', items: [
    { text: '第一课 · fd 与字符设备', link: '/course/first-lesson' },
    { text: '内核与驱动基础', link: '/course/kernel' },
  ] },
  { text: 'IMX415 相机', items: [
    { text: '设备树到应用取帧', link: '/course/camera' },
    { text: 'ISP、HDR 与多路分流', link: '/course/imaging' },
  ] },
  { text: '调试与优化', items: [
    { text: 'FrameScope 与内核实验', link: '/course/observability' },
  ] },
]

export default defineConfig({
  lang: 'zh-CN',
  title: 'RV1126B 学习手册',
  description: '从 Linux 底软到 IMX415 出图的学习路线',
  base: '/rv1126b/',
  srcExclude: ['README.md'],
  themeConfig: {
    nav: [
      { text: '课程目录', link: '/course/roadmap' },
      { text: 'Linux 底软', link: '/course/kernel' },
      { text: '相机链路', link: '/course/camera' },
      { text: '面试与资料', link: '/course/references' },
    ],
    sidebar: chapters,
    search: { provider: 'local' },
    outline: { level: [2, 3], label: '本章目录' },
    docFooter: { prev: '上一章', next: '下一章' },
    sidebarMenuLabel: '课程目录',
    returnToTopLabel: '返回顶部',
  },
})
