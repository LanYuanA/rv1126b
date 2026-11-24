# RV1126B 驱动开发笔记

[打开八卷 84 章学习大纲](导航/学习大纲.md)，也可从[开发路线](导航/roadmap.md)进入。笔记与独立实验均按主题索引。左侧按主题导航，右侧列出当前页面的小节。已验证的本板结论以原厂固件采集记录为依据。

## 本地阅读

在 WSL 的工作区根目录运行。首次使用需要 Node.js 和 npm，依赖版本由锁文件固定。

~~~bash
cd learning-site
npm ci
npm run dev -- --host 127.0.0.1 --port 5173
~~~

打开 [本地目录](http://127.0.0.1:5173/rv1126b/导航/roadmap.html)。线上和本地均从 Markdown 渲染短源码摘录。路径和行号对应该版 SDK。如需阅读完整函数，按路径在对应版本的 SDK 中打开。[源码来源与许可](THIRD_PARTY_NOTICES.md)

## 构建静态版

~~~bash
cd learning-site
npm run build
npm run preview -- --host 127.0.0.1 --port 4173
~~~

打开 [静态预览](http://127.0.0.1:4173/rv1126b/)。静态页面包含技术笔记、可复现的示例与本地跳转命令。渲染正文和构建站点均可独立进行。站点的 GitHub Pages 工作流在仓库根目录 `.github/workflows/learning-site.yml`，沿用本项目的发布确认与访问权限约定。

正文按中文主题目录分类，正文分段解释短源码。完整实验放在 `examples/`，使用正文的下载或路径引用复现。实验数据和原始图像留在工作区 `output/`。修改时同时更新章节之间的前后关系、导航与相应主题记录。
