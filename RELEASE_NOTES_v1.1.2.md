# MyFolder v1.1.2

Server、Web、Windows 客户端和 Linux 客户端统一为 v1.1.2。

- 桌面新增图片、文本、源码、PDF 和 Office 预览。Office 静态预览需要服务器启用 LibreOffice 转换。
- Web 的 Word 和 PowerPoint 统一使用静态 PDF 预览；下载仍返回原文件。
- Web 单文件和目录下载不再受 Axios 的 30 秒总时限限制。
- 客户端支持查询和下载经过 SHA-256 校验的完整更新包。

Windows 11 如未配置现代右键扩展，可从「显示更多选项」进入 MyFolder。此安装包不导入本机根证书。

下载文件的校验值见 `SHA256SUMS`。
