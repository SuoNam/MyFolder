# 桌面文件预览

个人文件区和群组文件区对支持的文件显示一个「预览」按钮；读取沿用当前账号和空间权限。关闭预览不保留本地副本，「下载原件」仍走已有下载流程。

- 文本、源码及可识别的无后缀文本：上限 2 MiB，不执行 HTML、脚本或 SVG。
- 图片：上限 32 MiB，解码格式还取决于安装包中的 Qt 图片插件。
- PDF：上限 64 MiB，客户端通过 PDFium 渲染并逐页查看。
- Word 和 PowerPoint（DOC、DOCX、PPT、PPTX）：上限 16 MiB；需要服务端启用本机 Office 转换，静态渲染不保留动画。

Windows x64、Linux x64 / ARM64 默认构建会下载并校验固定版本的非 V8 PDFium。离线可预先准备同一版本的运行库和头文件，用 `-DFETCHCONTENT_SOURCE_DIR_MYFOLDER_PDFIUM=<解包目录>` 指定；`-DMYFOLDER_PDF_PREVIEW=OFF` 仅用于不需要 PDF 或 Office 预览的构建。打包时需保留可执行文件旁的 PDFium 运行库及许可证。

Office 配置见[后端部署说明](../../server/docs/OFFICE_PREVIEW.md)。
