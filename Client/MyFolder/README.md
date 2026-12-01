# MyFolder PC Client v2.0.0

Qt 6 / QML 桌面客户端。保留 v1.1.2 文件传输接口，新增 v2 本机感知与执行；感知报告与远程任务需匹配的 v2 Server，不能把旧公网服务当作已部署新版本。

## 服务端地址

- 在登录页的「登录环境」选择正常环境（默认，`https://api.myfolder.com.cn`）或测试环境（`https://test.myfolder.com.cn`），客户端会记住选择。已登录时先退出再切换。
- 两个环境独立保存会话；旧版会话没有服务器归属信息，升级后需要重新登录一次。
- 开发时仍可通过 `MYFOLDER_BASE_URL` 固定连接地址，此时登录页禁用环境切换。登录环境与「设置 → 软件更新」中的版本更新通道相互独立。
- `Authorization` 直接传 JWT，不添加 `Bearer` 前缀。

## 已接入功能

- `/user/login`、`/user/signup`：登录与注册。
- `/api/v1/devices`：PC 设备注册、设备令牌、设备列表和心跳。
- `/api/v1/transfers/tasks/*`：4 MiB 分片上传、逐块 SHA-256、整文件 SHA-256、断点续传、文件完成和任务完成。
- `/api/v1/forwards/*`：创建、接受、开始、进度、P2P 信令、完成、失败和取消转发。
- `/device`：WSS 实时设备列表、心跳和转发事件。
- `/api/v1/forwards/{id}/files/content`：接收端 Range 分段下载、续传和 SHA-256 校验。
- `/file/downloadfile`：服务器文件下载。
- `/api/v1/updates/desktop`：稳定/测试通道更新检查、灰度与撤回状态、安装包元数据。

客户端支持后台定时检查、断点下载、大小与 SHA-256 校验、暂停/继续/取消、Windows Inno Setup 安装和 Linux DEB 提权安装。更新设置与失败恢复提示位于“设置 → 软件更新”。

“发送给设备”按 `LAN → P2P → RELAY` 选择真实通道。LAN 使用客户端 TCP V2 协议；P2P 使用 libdatachannel 的 ICE/STUN 与 DTLS/SCTP DataChannel；直连失败时自动取消原任务并转入 RELAY。

## 构建

需要 Qt 6.8 或更高版本、CMake、C++17、vcpkg 与 `libdatachannel`，以及以下 Qt 模块：

- Quick
- QuickControls2
- Core
- Network
- WebSockets
- Widgets
- Sql
- Concurrent

不再依赖 CURL；旧的 `ftp.cpp`、`ftp.h` 仅作为历史文件保留，不参与构建。

```bash
vcpkg install libdatachannel:x64-mingw-static
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=G:/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_TARGET_TRIPLET=x64-mingw-static
cmake --build build --config Release
```

`vcpkg.json` 已锁定原生 P2P 依赖。普通 CTest 不运行依赖本机 UDP/防火墙条件的 ICE 网络测试；允许本机 UDP 回环后可加 `-DMYFOLDER_ENABLE_P2P_NETWORK_TESTS=ON` 显式启用。

QML 模块 URI 为 `MyTest`，入口为 `engine.loadFromModule("MyTest", "Main")`。

## 感知与 AI Worker

左侧「本机感知」提供系统清单、软件发现、AI 与能力、资源/网络及报告共享。所有工具仍通过 Qt 执行层，Python Worker 仅编排和调用模型。普通 Worker 拒绝继承管理员/root 运行；管理员操作通过已授权的独立执行器。

客户端登录后自动采集系统、安装清单、资源和网络，并按设备的共享设置上报；新设备默认上报，不含安装路径、扫描根或文件正文。在「AI 与能力」保存有效模型配置和 API Key 后，客户端自动使用「软件发现」中保存的自定义范围，逐条识别软件并生成能力表。没有 Key 时不执行自定义扫描或 AI 调用，已保存范围不会丢失。

每款软件单独规划与探索。模型先选择环境、插件、模型、命令行接口等相关的调查方向，Worker 用软件身份和公开主题查找方法，不把本机目录或文件名传给搜索接口。AI 可在软件安装目录、可用共享软件目录和「软件发现」中已配置的扫描目录里进行目录观察、核对文件和读取 JSON、XML、.manifest 中的包名、版本、构建、架构等元数据。比如 Conda 环境或扩展位于安装路径之外时，可把实际环境或扩展目录加入扫描范围。目录用别名和相对路径标识，应用保留排除目录，不发送清单原文、脚本或凭据。结果按自然段保存，并区分本机证据和公开资料。联网搜索失败会记录到日志；有本机证据时仍可完成报告，缺少证据时保留清单事实。保存探索结果不等于软件功能通过测试。

自动探索使用 `FIND` 在单个授权范围内按文件名片段或后缀逐层定位组件，并用 `CHECK` 或 `READ_METADATA` 核实匹配项。`LIST` 和 `FIND` 的分页游标只能用于原任务、原查询；遇到扫描上限时可收窄条件继续。搜索跳过链接和受保护条目，空匹配或不完整的结果不代表组件不存在。

资料过于宽泛时，自动流程可按用途、具体任务、使用条件和组件结构定向补查；公开查询仍只使用经过筛选的软件身份和预设调查主题。若可信安装目录的观察结果里已有明确组件或清单，自动流程会沿实际找到的线索继续核对，不把根目录列表当成完成。补查失败时保留已经形成的报告。

报告分别展示有依据的软件用途、功能场景、具体用法、必要条件和本机发现；没有内容的段落不显示。通用运行库、缓存、目录清单和「资料未说明」之类的占位文字不作为软件能力。没有可信本机位置且没有可用自定义扫描范围的软件只做识别和用法总结；这不代表软件未安装。

本机发现必须匹配本轮实际返回的名称或相对路径，关键文件路径只来自成功的本机 `CHECK`。依赖声明不证明依赖已安装，文件存在也不证明程序可用。详细组件记录保存在本地供后续状态检测使用。重复查询不会再次执行；模型无法继续时可保留已确认信息，坏的公开资料引用不阻止保存。

调整扫描范围后，自动报告按新范围逐条重新生成。原结果不预先清空，新结果成功保存后才替换该软件的旧描述。

能力表保存完后，再让 AI 根据上下文核实当前软件的完整性和可用性，不预选检测模式、不为指定产品分流。Agent 可以组合目录观察、文件元数据检查和无交互诊断；Windows 另提供共享系统目录的只读证据及文件的架构、版本元数据。Qt 不经 Shell、不提权，不自动启动桌面软件或插件，超时回收进程树。历史记录、共享文件和模型文字不能替代本轮证据。最近结果默认复用 12 小时，软件事实或检测策略变化后重新检测。

软件目录与软件能力的上报不再按模块体积截断。旧服务端仍接收小报告；超过 192 KiB 的完整快照需要测试后端支持 `device.report.chunks.v1`，每包最多 96 KiB 原始数据，最后一包经服务端重组校验并存储后才确认整份报告。本机 JSON 检视器只展示样例，不影响实际共享条目数。

能力状态检测把同一软件、同一软件指纹的最近一份探索描述、能力项、匹配项与关键文件的相对结构和元数据摘要作为历史上下文。摘要单独保存，不依赖长期保留原始工具输出；旧记录仍可使用已存描述和尚未清理的目录证据。历史发现不是本轮通过证据，原始文件正文和本地绝对路径不作为历史上下文发送。

开发环境使用独立 Python 3.11 venv 安装 `../ai-worker/requirements-lock-py311.txt`。打包时安装 `requirements-build.txt`，在 `Client/ai-worker` 运行 `python -m PyInstaller --noconfirm MyFolderAiWorker.spec`；把 `dist/MyFolderAiWorker` 整体作为客户端 `ai-runtime`，保留相邻的 `ai-worker/worker.py`。不要只拷贝 exe，也不要把开发机配置或 API key 放入包。

自动流程最多同时探索 3 款软件。每款完成独立提交到本地能力表，重启后跳过已保存且未变化的项；新版探索规则会逐步更新老报告，不预先清空。自动调查环境、插件、模型或命令行组件时，工具步数可达基础设置的两倍，最高 32；手动任务仍用基础步数。描述用自然语言，由 Worker 转成内部存储字段，无需模型按 JSON 输出。空白或截断的回复会重试一次，单项输出失败不会停止整个队列。更新 Worker 源码后需要重新冻结再打包。

主窗口的关闭按钮只缩到托盘；托盘菜单的「退出」会停止本次客户端会话的 Agent Service、Desktop Agent 和 AI Worker，不清空已保存的感知结果。Windows 会在客户端异常退出时回收这棵会话进程树。通过系统服务管理器独立部署的机器级服务不属于这个会话。

Windows `packaging/windows/build-release.ps1` 同时部署 UI、Agent Service、Desktop Agent、UIA Probe、SQLite 插件和冻结 Worker；使用现有签名证书，不默认新建证书。构建安装包不等于已安装或上线。

Linux 使用 Qt 6.8+、X11/XTest/Xrandr 开发库（Ubuntu 对应 `libx11-dev libxtst-dev libxrandr-dev`）、patchelf、dpkg-deb，先本机编译 Worker 与三个客户端二进制，再运行 `packaging/linux/stage-myfolder.sh`。可通过 `QT_ROOT`、`MYFOLDER_BUILD_DIR`、`MYFOLDER_DEB_OUTPUT` 设置路径；默认构建目录 `build-linux-v2`。此 Windows 主机没有可用 Linux/WSL，不能产出已验证的 Linux ELF/DEB。
