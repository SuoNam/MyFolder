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

在「文件」或「群组 → 打开文件区」里点击支持的文件名，或选择行内的「预览」。支持常见图片、PDF、Word `.docx` 和纯文本；图片可缩放，PDF 可连续滚动到末页，也保留翻页和页码跳转，Word 以内容预览为主。旧版 `.doc` 和超出预览大小限制的文件可正常下载。预览沿用该文件的读取权限，并在浏览器本地处理，不调用外部预览服务。

## 移动端回归

安装可选的 Python Playwright 和 Chromium。构建后执行 `npm run preview -- --host 127.0.0.1 --port 4179`，再运行 `python tests/check_responsive.py --chrome <Chromium路径>`。覆盖 320、375、390、667、768、1280px 六种宽度。截图保存在已忽略的 `.test-artifacts/responsive/`。

同一预览服务下，安装 Pillow 后运行 `python tests/check_file_preview.py --chrome <Chromium路径>`，验证桌面和移动浏览器的个人／群组预览、读取权限和下载。

部署与回滚信息见上一层的 `部署记录.md`。桌面安装包 stable 通道独立于 Web 版本发布。
