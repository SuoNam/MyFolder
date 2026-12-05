# 本机 Office 预览

`.doc`、`.docx`、`.ppt`、`.pptx` 预览使用同一台服务器上的 Gotenberg（内部使用 LibreOffice）。普通 PDF、图片和文本的浏览器预览不依赖此服务。

部署时运行独立的 Gotenberg 工作容器，使用仍受维护、支持下列配置项的版本（Gotenberg 8.38 或后续兼容版本）。只将端口发布到服务器回环地址（例如 `127.0.0.1:18791`），不要经 Nginx 暴露转换服务。容器不要挂载 MyFolder 的文件库或任何凭据；设置内存、CPU 和临时存储上限，并阻止其访问外部网络。最低配置：

```dotenv
API_TIMEOUT=20s
API_BODY_LIMIT=18MB
CHROMIUM_DISABLE_ROUTES=true
LIBREOFFICE_ENABLE_MACROS=false
LIBREOFFICE_DENY_LIST=.*
LIBREOFFICE_MAX_QUEUE_SIZE=2
```

在 MyFolder 后端设置 `MYFOLDER_OFFICE_PREVIEW_PORT=18791`（与上面的本机端口一致）。默认 `0` 表示不启用；不需要改数据库。后端只把已验权的单个文件发往 `127.0.0.1`，不转发 JWT 或源文件路径。单次输入上限 16 MiB、转换 PDF 上限 32 MiB，MyFolder 每进程最多并发两个转换。

验证时分别打开真实的 `.doc`、`.docx`、含两页以上内容的 `.ppt` 和 `.pptx`，确认 PDF 页面可滚动、仍可下载原件。转换服务不可用时，Office 预览会提示下载原件，不影响下载或普通 PDF 预览。

参见 [转换路由](https://gotenberg.dev/docs/getting-started/routes)和 [Gotenberg 8 配置项](https://gotenberg.dev/docs/8.x/configuration)。

Web 和桌面客户端走同一个本机转换接口，分别用 PDF.js 和 PDFium 显示静态页面，均保留下载原件按钮。
