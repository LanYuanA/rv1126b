# 学习手册站点维护

本站采用 VitePress，章节内容在 `course/`，导航在 `.vitepress/config.mjs`。主页入口在 `index.md`。网站讲义使用经过整理的公开内容，板端日志、私密图像、SDK 全量文件与本机源码路径保留在本地实验记录。站点内核链接以公开版本为例，Rockchip 分支的实际函数行号仍在仓库的本地笔记中维护。

在 WSL 的项目根目录执行：

```bash
cd learning-site
npm ci
npm run build
npm run preview -- --host 127.0.0.1
```

浏览器打开终端显示的 URL。站点路径为 `/rv1126b/`。编辑时可用 `npm run dev`，它会在保存后重新加载页面。

GitHub Pages 的工作流放在仓库根目录 `.github/workflows/learning-site.yml`，在仓库 Settings → Pages 选择 GitHub Actions 后手动触发。当前仓库的提交边界要求远端操作单独确认，发布页和公开范围确认后再同步。占用端口或仓库路径不同，可按实际修改预览端口与 VitePress 的 base。 [VitePress 部署文档](https://vitepress.dev/guide/deploy)
