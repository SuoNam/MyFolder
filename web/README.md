# MyFolder Web · Signal Desk

当前 Web 基线为 v1.1.2，包含手机导航抽屉、触屏文件操作、群组、历史记录及设置页适配。

## 页面

- `/login`
- `/files`
- `/devices`
- `/groups`
- `/transfers`
- `/history`
- `/settings`

## 运行

使用 Node.js 22.13+（22.x）或 24+。

```bash
npm install
npm run dev
npm run build
```

接口无法连接时显示真实错误，不注入演示数据。自动化布局测试单独使用 API fixture，不接触生产账号或文件。

## 文件预览

在「文件」或「群组 → 打开文件区」里点击支持的文件名，或选择行内的「预览」。图片可缩放，PDF 用 PDF.js 连续阅读，`.docx` 在浏览器里用 Mammoth.js 读取内容并用 DOMPurify 清理结构。文本预览增加 `.c`、`.cpp`、`.h` 及可识别的无后缀文本；无后缀二进制不当作文本显示。

`.doc`、`.ppt` 和 `.pptx` 通过 MyFolder 后端的[本机 Office 转换服务](../server/docs/OFFICE_PREVIEW.md)生成静态 PDF，原文件不变。部署未启用转换服务、转换失败或超出大小限制时，仍可下载原文件。群组预览沿用对应的读取权限。

## 移动端回归

安装可选的 Python Playwright 和 Chromium。构建后执行 `npm run preview -- --host 127.0.0.1 --port 4179`，再运行 `python tests/check_responsive.py --chrome <Chromium路径>`。覆盖 320、375、390、667、768、1280px 六种宽度。截图保存在已忽略的 `.test-artifacts/responsive/`。

同一预览服务下，安装 Pillow 后运行 `python tests/check_file_preview.py --chrome <Chromium路径>`，验证桌面和移动浏览器的个人／群组预览、读取权限和下载。

部署与回滚信息见上一层的 `部署记录.md`。桌面安装包 stable 通道独立于 Web 版本发布。
