# RV1126B 驱动开发笔记

[按章节打开开发路线](course/roadmap.md)。目录按分章计划的八卷组织，已完成的笔记与实验可从各卷直接打开。左侧按主题导航，右侧列出当前页面的小节。已验证的本板结论以原厂固件采集记录为依据。

## 本地阅读与 SDK 源码跳转

在 WSL 的工作区根目录运行。首次使用需要 Node.js 和 npm，依赖版本由锁文件固定。

~~~bash
cd learning-site
npm ci
npm run dev -- --host 127.0.0.1 --port 5173
~~~

打开 [本地目录](http://127.0.0.1:5173/rv1126b/course/roadmap.html)。在 I2C、probe、IRQ、VB2 等正文里展开「跟读源码」，点击即可在新标签打开本机 SDK 的带行号片段。旁边的 `code -g` 命令适用于工作区根目录中的 VS Code / WSL。源码阅读器按固定条目读取相邻 SDK；页面与代码基线不同步时应重新核对行号。

## 构建静态版

~~~bash
cd learning-site
npm run build
npm run preview -- --host 127.0.0.1 --port 4173
~~~

打开 [静态预览](http://127.0.0.1:4173/rv1126b/)。静态页面包含技术笔记、可复现的示例与本地跳转命令。本地 SDK 阅读服务仅由开发服务器提供。站点的 GitHub Pages 工作流在仓库根目录 `.github/workflows/learning-site.yml`，沿用本项目的发布确认与访问权限约定。

正文在 `course/`，示例在 `examples/`，通过 VitePress 的源码引用直接展示到正文。实验数据和原始图像留在工作区 `output/`。修改时同时更新章节之间的前后关系、导航与相应主题记录。
