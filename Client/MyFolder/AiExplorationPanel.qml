pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

Rectangle {
    id: root
    implicitHeight: content.implicitHeight + 28
    radius: Theme.radius; color: Theme.surface; border.color: Theme.line
    readonly property var status: AgentServiceClient.aiStatus
    readonly property var config: status.modelConfiguration || ({})
    readonly property var page: AgentServiceClient.capabilityPage
    readonly property var softwareRows: AgentServiceClient.softwarePage.rows || []
    readonly property var capabilityRows: page.rows || []
    readonly property bool busy: status.busy === true
    readonly property bool controlsBusy: status.controlsBusy === true
    readonly property var initialization: status.automatic || ({})
    readonly property var failureLog: status.failureLog || ({})
    readonly property var failureEntries: failureLog.entries || []
    readonly property string selectedId: softwareChoice.currentValue || ""
    property bool applying: false
    property bool modelDirty: false
    property string appliedConfig: ""
    property string feedback: ""
    property bool feedbackOk: true
    property bool refreshPending: false
    property string refreshFeedback: ""
    property string visiblePageKey: ""
    ListModel { id: stableCapabilities; dynamicRoles: true }
    Timer { id: feedbackTimer; interval: 5000; onTriggered: root.feedback = "" }
    Timer { id: refreshFeedbackTimer; interval: 3500; onTriggered: root.refreshFeedback = "" }
    function showFeedback(message, ok) { feedback = message; feedbackOk = ok; feedbackTimer.restart() }
    function syncCapabilityRows() {
        const key = String(page.offset || 0) + ":" + (page.softwareId || "")
        if (visiblePageKey !== key) { stableCapabilities.clear(); visiblePageKey = key }
        const incoming = new Map(capabilityRows.map(value => [String(value.id), value]))
        for (let index = stableCapabilities.count - 1; index >= 0; --index) {
            const current = stableCapabilities.get(index).entry
            const row = incoming.get(String(current.id))
            if (!row) stableCapabilities.remove(index)
            else {
                incoming.delete(String(current.id))
                if (JSON.stringify(current) !== JSON.stringify(row)) stableCapabilities.setProperty(index, "entry", row)
            }
        }
        for (const row of incoming.values()) stableCapabilities.append({ entry: row })
    }
    onCapabilityRowsChanged: syncCapabilityRows()
    function syncConfiguration() {
        if (status.state === "LOADING" || status.state === "UNCONFIGURED") {
            applying = true; apiKey.text = ""; endpoint.text = ""; modelName.text = ""; python.text = ""; applying = false
            appliedConfig = ""; modelDirty = false; return
        }
        const signature = JSON.stringify(config)
        if (status.ready && !modelDirty && signature !== appliedConfig) {
            applying = true
            endpoint.text = config.baseUrl || ""; modelName.text = config.model || ""; python.text = config.pythonExecutable || ""
            apiKey.text = ""; storeKey.checked = config.storeKey === true
            steps.value = config.maxSteps || 8
            applying = false; appliedConfig = signature
        }
    }
    function dirty() { if (!applying) modelDirty = true }
    function withoutSources(value) { return (value || "").replace(/[ \t]*\[[we]\d+\]/g, "") }
    function withoutReportFiller(value) {
        // Also clean legacy reports that were already saved before the Worker started filtering them.
        return value.replace(/(^|[；;。，,])\s*(?:(?:公开|官方|现有|当前)?(?:资料|文档|信息|搜索结果)(?:中)?(?:未|没有|缺少|无|不足以)|(?:目前|尚|还|仍)?(?:无法确认|无法确定|未能确认|未找到|未查到|暂无|没有更多信息))[^；;。，,]*/g, "$1")
            .replace(/^[；;。，,\s]+|[；;，,\s]+$/g, "")
    }
    function reportSections(value) {
        const sections = { description: [], tasks: [], usage: [], requirements: [], local: [] }
        const headings = { "软件用途": "description", "通用用途": "description", "软件描述": "description", "功能与场景": "tasks",
            "可做任务": "tasks", "使用方式": "usage", "使用方法": "usage", "通用用法": "usage", "使用条件": "requirements", "本机发现": "local" }
        for (const rawLine of withoutSources(value).split(/\r?\n/)) {
            const line = rawLine.trim()
            if (!line || line === "软件清单中存在该软件记录。") continue
            const part = /^([^：:]+)\s*[:：]\s*(.*)$/.exec(line)
            const label = part && part[1].trim()
            const key = label && Object.prototype.hasOwnProperty.call(headings, label) ? headings[label] : ""
            const content = withoutReportFiller(key ? part[2] : line)
            if (content) sections[key || "description"].push(content)
        }
        for (const key in sections) sections[key] = sections[key].join("\n")
        return sections
    }
    function displayTime(value) { return value ? Qt.formatDateTime(new Date(value), "yyyy-MM-dd HH:mm:ss") : "" }
    function stateLabel(value) { return ({UNCONFIGURED: qsTr("未配置设备"), LOADING: qsTr("正在恢复"), IDLE: qsTr("就绪"),
        RUNNING: qsTr("正在分析/探索"), SAVING_CONFIGURATION: qsTr("正在保存模型设置"), VALIDATING_AND_SAVING: qsTr("正在校验并保存描述"),
        CHECKING: qsTr("正在独立复查"), SAVING_CHECK: qsTr("正在保存复查结果"), LOADING_EVIDENCE: qsTr("正在读取观察证据"), LOADING_HISTORY: qsTr("正在读取能力历史"),
        CANCELLING: qsTr("正在取消"), CANCELLED: qsTr("已取消"), FAILED: qsTr("失败")})[value] || value || qsTr("等待连接") }
    Component.onCompleted: {
        syncConfiguration()
        syncCapabilityRows()
        if (softwareChoice.currentIndex >= 0 && softwareChoice.currentIndex < softwareRows.length)
            explorationRoot.text = softwareRows[softwareChoice.currentIndex].installLocation || ""
    }
    Connections {
        target: AgentServiceClient
        function onAiStatusChanged() { root.syncConfiguration() }
        function onAiActionFeedback(message, ok) {
            root.showFeedback(message, ok)
            if (root.refreshPending) {
                root.refreshPending = false
                root.refreshFeedback = ok ? qsTr("已刷新") : qsTr("刷新失败")
                refreshFeedbackTimer.restart()
            }
        }
    }
    FolderDialog {
        id: pickRoot; title: qsTr("选择本次探索可读取的目录")
        onAccepted: {
            let path = decodeURIComponent(selectedFolder.toString().replace(/^file:\/\//, ""))
            if (Qt.platform.os === "windows" && path.startsWith("/")) path = path.substring(1)
            explorationRoot.text = path
        }
    }
    component CapabilityDialog: Dialog {
        palette.window: Theme.surface
        palette.base: Theme.sunken
        palette.button: Theme.surface
        palette.windowText: Theme.ink
        palette.buttonText: Theme.ink
        background: Rectangle { radius: Theme.radius; color: Theme.surface; border.color: Theme.line }
        Overlay.modal: Rectangle { color: "#520E211A" }
    }
    CapabilityDialog {
        id: failuresDialog
        objectName: "capabilityFailuresDialog"
        parent: Overlay.overlay; anchors.centerIn: parent; modal: true
        width: Math.min(740, parent ? parent.width - 40 : 740)
        height: Math.min(540, parent ? parent.height - 40 : 540)
        header: Label { text: qsTr("能力初始化 · 失败详情"); padding: 18; color: Theme.ink; font.pixelSize: 16; font.bold: true }
        footer: Item {
            implicitHeight: 54
            UiButton { anchors.right: parent.right; anchors.rightMargin: 16; anchors.verticalCenter: parent.verticalCenter; text: qsTr("关闭"); onClicked: failuresDialog.close() }
        }
        contentItem: ColumnLayout {
            spacing: 9
            Text { Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 12; color: Theme.muted
                text: qsTr("显示本机最近的失败，最新在前。历史失败不会被后续成功覆盖。") }
            TextArea { Layout.fillWidth: true; readOnly: true; selectByMouse: true; textFormat: TextEdit.PlainText; wrapMode: TextEdit.WrapAnywhere
                color: Theme.ink2; font.pixelSize: 11; background: Rectangle { color: Theme.sunken; radius: Theme.radiusSm }
                text: root.failureLog.path ? qsTr("日志：%1").arg(root.failureLog.path) : ""; visible: text.length > 0 }
            Text { Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText; color: Theme.alert
                text: root.failureLog.writeError || ""; visible: text.length > 0 }
            Text { Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 12; color: Theme.muted
                text: qsTr("暂无已记录的失败。旧版本未保存的失败无法补查。"); visible: root.failureEntries.length === 0 }
            ListView {
                id: failureList
                objectName: "capabilityFailureEntries"
                Layout.fillWidth: true; Layout.fillHeight: true; clip: true; spacing: 8
                model: root.failureEntries.slice().reverse()
                ScrollBar.vertical: ScrollBar {}
                delegate: Rectangle {
                    required property var modelData
                    width: failureList.width - 12; height: failureContent.implicitHeight + 20
                    radius: Theme.radiusSm; color: Theme.sunken; border.color: Theme.line
                    ColumnLayout {
                        id: failureContent
                        x: 10; y: 10; width: parent.width - 20; spacing: 5
                        Text { Layout.fillWidth: true; text: modelData.softwareName || modelData.softwareId || qsTr("未识别软件"); textFormat: Text.PlainText; wrapMode: Text.Wrap; color: Theme.ink; font.bold: true }
                        Text { Layout.fillWidth: true; text: qsTr("%1 · %2 · %3").arg(root.displayTime(modelData.finishedAt))
                                .arg(modelData.kind === "CHECK_AVAILABILITY" ? qsTr("可用性检测") : qsTr("能力报告"))
                                .arg(modelData.phase || ""); textFormat: Text.PlainText; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 11 }
                        Text { Layout.fillWidth: true; text: modelData.message || ""; textFormat: Text.PlainText; wrapMode: Text.Wrap; color: Theme.ink2; font.pixelSize: 12 }
                        Text { Layout.fillWidth: true; text: modelData.code || ""; textFormat: Text.PlainText; wrapMode: Text.WrapAnywhere; color: Theme.alert; font.pixelSize: 11 }
                    }
                }
            }
        }
    }
    CapabilityDialog {
        id: batchDialog; property string kind: "IDENTIFY"
        parent: Overlay.overlay; anchors.centerIn: parent; width: Math.min(680, parent ? parent.width - 40 : 680); modal: true
        height: Math.min(360, parent ? parent.height - 40 : 360)
        title: qsTr("确认批量 AI 任务"); standardButtons: Dialog.Ok | Dialog.Cancel
        contentItem: Text {
            wrapMode: Text.Wrap; textFormat: Text.PlainText; color: Theme.ink
            text: qsTr("将对软件目录当前页前 %1 条记录依次%2，每项无总时限，模型调用可能产生费用。单项失败会继续，取消停止剩余项。探索使用各软件自己的安装目录（无记录时用入口所在目录），不使用上面的单项目录。程序执行授权：%3；工具正文共享：%4。")
                .arg(Math.min(10, root.softwareRows.length)).arg(batchDialog.kind === "EXPLORE" ? qsTr("探索") : qsTr("识别"))
                .arg(allowExecution.checked ? qsTr("允许，仍需 Full Access") : qsTr("不允许")).arg(shareOutput.checked ? qsTr("允许") : qsTr("不允许"))
        }
        onAccepted: AgentServiceClient.startAiBatch(kind, root.softwareRows.slice(0, 10).map(row => row.softwareId),
            {allowExecution: allowExecution.checked, shareToolOutput: shareOutput.checked})
    }
    CapabilityDialog {
        id: checkDialog; property var value: ({})
        parent: Overlay.overlay; anchors.centerIn: parent; width: Math.min(680, parent ? parent.width - 40 : 680); modal: true
        height: Math.min(440, parent ? parent.height - 40 : 440)
        title: qsTr("确认本次能力复查"); standardButtons: Dialog.Ok | Dialog.Cancel
        ColumnLayout {
            width: parent.width
            Text { Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.ink; text: qsTr("将重放下面的本机工具请求，不调用模型 API。运行程序可能有副作用；成功也只代表这个探测入口通过。") }
            TextArea { Layout.fillWidth: true; Layout.preferredHeight: 160; readOnly: true; textFormat: TextEdit.PlainText; text: JSON.stringify(checkDialog.value.probeSpec || {}, null, 2); wrapMode: TextEdit.Wrap }
            UiCheckBox { id: checkRun; text: qsTr("本次允许运行程序（还需已激活 Full Access）") }
        }
        onOpened: checkRun.checked = false
        onAccepted: AgentServiceClient.checkCapability(value.id, checkRun.checked)
    }
    CapabilityDialog {
        id: details; property var value: ({})
        objectName: "softwareCapabilityDetailsDialog"
        readonly property var sections: root.reportSections(value.description)
        readonly property string verifiedPaths: (value.keyFilePaths || []).join("\n")
        parent: Overlay.overlay; anchors.centerIn: parent; width: Math.min(760, parent ? parent.width - 40 : 760)
        height: Math.min(650, parent ? parent.height - 40 : 650); modal: true; title: qsTr("软件能力详情")
        header: Label {
            text: qsTr("软件能力详情")
            padding: 18; color: Theme.ink; font.pixelSize: 16; font.bold: true
        }
        footer: Item {
            implicitHeight: 54
            UiButton { anchors.right: parent.right; anchors.rightMargin: 16; anchors.verticalCenter: parent.verticalCenter; text: qsTr("关闭"); onClicked: details.close() }
        }
        contentItem: ScrollView { id: detailsScroll; contentWidth: availableWidth; ColumnLayout {
            width: detailsScroll.availableWidth
            spacing: 12
            Text { Layout.fillWidth: true; text: details.value.softwareName || details.value.name || ""; textFormat: Text.PlainText; color: Theme.ink; font.pixelSize: 16; font.bold: true; wrapMode: Text.Wrap }
            Text { visible: details.sections.description.length > 0; Layout.fillWidth: true; text: qsTr("软件描述"); color: Theme.ink; font.bold: true; font.pixelSize: 12 }
            Text { objectName: "softwareDetailDescription"; visible: text.length > 0; Layout.fillWidth: true; text: details.sections.description; textFormat: Text.PlainText; color: Theme.ink2; wrapMode: Text.Wrap; font.pixelSize: 13 }
            Text { visible: details.sections.tasks.length > 0; Layout.fillWidth: true; text: qsTr("功能与场景"); color: Theme.ink; font.bold: true; font.pixelSize: 12 }
            Text { objectName: "softwareDetailTasks"; visible: text.length > 0; Layout.fillWidth: true; text: details.sections.tasks; textFormat: Text.PlainText; color: Theme.ink2; wrapMode: Text.Wrap; font.pixelSize: 13 }
            Text { visible: details.sections.usage.length > 0; Layout.fillWidth: true; text: qsTr("使用方法"); color: Theme.ink; font.bold: true; font.pixelSize: 12 }
            Text { objectName: "softwareDetailUsage"; visible: text.length > 0; Layout.fillWidth: true; text: details.sections.usage; textFormat: Text.PlainText; color: Theme.ink2; wrapMode: Text.Wrap; font.pixelSize: 13 }
            Text { visible: details.sections.requirements.length > 0; Layout.fillWidth: true; text: qsTr("使用条件"); color: Theme.ink; font.bold: true; font.pixelSize: 12 }
            Text { objectName: "softwareDetailRequirements"; visible: text.length > 0; Layout.fillWidth: true; text: details.sections.requirements; textFormat: Text.PlainText; color: Theme.ink2; wrapMode: Text.Wrap; font.pixelSize: 13 }
            Text { visible: details.sections.local.length > 0; Layout.fillWidth: true; text: qsTr("本机发现"); color: Theme.ink; font.bold: true; font.pixelSize: 12 }
            Text { objectName: "softwareDetailLocal"; visible: text.length > 0; Layout.fillWidth: true; text: details.sections.local; textFormat: Text.PlainText; color: Theme.ink2; wrapMode: Text.Wrap; font.pixelSize: 13 }
            Text { visible: details.verifiedPaths.length > 0; Layout.fillWidth: true; text: qsTr("关键文件路径"); color: Theme.ink; font.bold: true; font.pixelSize: 12 }
            TextArea { objectName: "softwareDetailPaths"
                visible: text.length > 0; Layout.fillWidth: true; readOnly: true; selectByMouse: true
                text: details.verifiedPaths; textFormat: Text.PlainText; wrapMode: TextEdit.WrapAnywhere
                color: Theme.ink2; font.pixelSize: 12; background: Rectangle { color: Theme.sunken; radius: Theme.radiusSm }
            }
        } }
    }
    ColumnLayout {
        id: content; x: 14; y: 14; width: parent.width - 28; spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("AI 软件识别与探索"); font.pixelSize: 14; font.bold: true; color: Theme.ink }
            Item { Layout.fillWidth: true }
            UiButton { text: qsTr("取消当前任务"); visible: root.busy; enabled: AgentServiceClient.connected; onClicked: AgentServiceClient.cancelAi() }
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 11
            text: qsTr("AI 可在安装目录和已配置的扫描范围内，按名称或后缀逐层定位组件，核对文件和清单，并根据线索继续调查。探索只读，不启动程序，也不会向模型发送凭据或清单原文。联网搜索不可用时仍保留本机观察。模型调用可能产生费用；本机绝对路径只在此设备显示。")
        }
        Text { text: qsTr("兼容 Chat Completions 的 API 根地址"); color: Theme.ink2; font.pixelSize: 12 }
        UiInput { id: endpoint; objectName: "aiModelEndpoint"; Layout.fillWidth: true; enabled: !root.controlsBusy; placeholderText: "https://example.com/v1 或 http://127.0.0.1:port/v1"; onTextChanged: root.dirty() }
        RowLayout {
            Layout.fillWidth: true
            UiInput { id: modelName; objectName: "aiModelName"; Layout.fillWidth: true; enabled: !root.controlsBusy; placeholderText: qsTr("模型名称"); onTextChanged: root.dirty() }
            UiInput { id: apiKey; objectName: "aiModelKey"; Layout.fillWidth: true; enabled: !root.controlsBusy; echoMode: TextInput.Password; placeholderText: root.config.hasKey ? qsTr("已配置密钥，留空保留；不会回填") : qsTr("输入 API Key"); onTextChanged: root.dirty(); onAccepted: { if (saveConfiguration.enabled) saveConfiguration.clicked() } }
        }
        UiCheckBox {
            id: storeKey; enabled: !root.controlsBusy; onClicked: root.dirty()
            text: root.config.encryptedStorage ? qsTr("保存密钥（由当前 Windows 用户的 DPAPI 保护）") : qsTr("保存密钥到本机权限文件（未加密；默认仅本次会话）")
        }
        Rectangle {
            Layout.fillWidth: true; implicitHeight: progressContent.implicitHeight + 24
            color: Theme.sunken; radius: Theme.radiusSm; border.color: Theme.line
            visible: root.config.hasKey === true || root.status.state === "SAVING_CONFIGURATION" || root.failureEntries.length > 0
            ColumnLayout {
                id: progressContent
                x: 12; y: 12; width: parent.width - 24; spacing: 8
                RowLayout {
                    Layout.fillWidth: true
                    Text { text: qsTr("设备能力表初始化"); color: Theme.ink; font.pixelSize: 14; font.bold: true }
                    Item { Layout.fillWidth: true }
                    UiButton { objectName: "viewCapabilityFailures"; text: qsTr("失败详情"); onClicked: failuresDialog.open() }
                }
                UiProgress {
                    objectName: "capabilityInitializationProgress"
                    Layout.fillWidth: true; implicitHeight: 6
                    value: root.initialization.total > 0 ? ((root.initialization.completed || 0) + (root.initialization.failed || 0)) / root.initialization.total : 0
                }
                Text {
                    Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 11
                    text: {
                const s = root.initialization
                const label = ({DISCOVERING: qsTr("正在采集软件清单"), WAITING_MODEL: qsTr("基础采集模式（未配置模型密钥）"),
                    DISCOVERY_FAILED: qsTr("清单采集未完成，可从软件发现重试"), WAITING_RUNTIME: qsTr("等待 AI Worker"), IDENTIFYING: qsTr("正在识别"),
                    EXPLORING: qsTr("第 1 步：按软件分别联网、探索并保存"), CHECKING_AVAILABILITY: qsTr("第 2 步：核实完整性与可用性"),
                    CURRENT: qsTr("能力表已更新，可用性检测已结束"), PARTIAL: qsTr("部分软件未完成"),
                    PAUSED: qsTr("自动流程已暂停，重新保存设置可恢复"), LIMIT_REACHED: qsTr("已达到本地能力表容量上限")})[s.state]
                return (label || qsTr("准备中")) + (s.total > 0 ? " · " + qsTr("已保存 %1/%2 · 失败 %3").arg(s.completed || 0).arg(s.total).arg(s.failed || 0) : "") + (s.active > 0 ? " · " + qsTr("%1 项处理中").arg(s.active) : "")
                    }
                }
                Text { Layout.fillWidth: true; Layout.preferredHeight: 16; text: root.status.lastError || ""; textFormat: Text.PlainText; elide: Text.ElideRight; color: Theme.alert; font.pixelSize: 11 }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            UiButton {
                id: saveConfiguration
                objectName: "saveAiConfiguration"; text: qsTr("保存并初始化"); kind: "primary"
                enabled: AgentServiceClient.connected && root.status.ready === true && !root.controlsBusy
                onClicked: {
                    root.showFeedback(qsTr("正在提交模型设置…"), true)
                    const value = {baseUrl: endpoint.text.trim(), model: modelName.text.trim(), pythonExecutable: python.text.trim(), storeKey: storeKey.checked,
                        maxSteps: steps.value}
                    if (apiKey.text.trim().length > 0) value.apiKey = apiKey.text.trim()
                    root.modelDirty = false; AgentServiceClient.configureAi(value)
                }
            }
            UiButton { text: qsTr("测试模型连接"); enabled: AgentServiceClient.connected && root.status.ready === true && !root.controlsBusy && !!root.config.baseUrl; onClicked: { root.showFeedback(qsTr("测试已请求，正在等待正在运行的任务完成…"), true); AgentServiceClient.startAi("TEST_MODEL", "", {}) } }
            UiButton { text: qsTr("使用 DeepSeek"); enabled: !root.controlsBusy; onClicked: { endpoint.text = "https://api.deepseek.com"; modelName.text = "deepseek-flash" } }
            UiButton { text: qsTr("清除已配置密钥"); enabled: AgentServiceClient.connected && !root.controlsBusy && root.config.hasKey === true; onClicked: { apiKey.text = ""; AgentServiceClient.configureAi({clearKey: true}) } }
            Item { Layout.fillWidth: true }
        }
        Text {
            objectName: "capabilityActionFeedback"
            Layout.fillWidth: true; Layout.preferredHeight: 18
            text: root.feedback; textFormat: Text.PlainText; elide: Text.ElideRight
            color: root.feedbackOk ? Theme.signalDeep : Theme.alert; font.pixelSize: 11
        }
        UiCheckBox { id: advanced; text: qsTr("运行时选项") }
        ColumnLayout {
            Layout.fillWidth: true; visible: advanced.checked
            UiInput { id: python; Layout.fillWidth: true; enabled: !root.busy; placeholderText: qsTr("留空使用内置 Worker；开发模式也可填写可信 Python 的绝对路径"); onTextChanged: root.dirty() }
            RowLayout {
                Layout.fillWidth: true
                Text { text: qsTr("基础工具步数"); color: Theme.ink2; font.pixelSize: 11 }
                SpinBox { id: steps; from: 1; to: 16; value: 8; enabled: !root.busy; onValueModified: root.dirty() }
                Item { Layout.fillWidth: true }
            }
            Text {
                Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.ink2; font.pixelSize: 11
                text: qsTr("自动调查环境、插件、模型或命令行组件时，可使用最多两倍的工具步数（上限 32）。手动探索仍使用基础步数。")
            }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.lineSoft }
        RowLayout {
            Layout.fillWidth: true
            Text { Layout.fillWidth: true; text: qsTr("设备能力表"); font.pixelSize: 14; font.bold: true; color: Theme.ink }
            UiButton { Layout.preferredWidth: 76; text: root.refreshPending ? qsTr("刷新中…") : root.refreshFeedback || qsTr("刷新")
                enabled: AgentServiceClient.connected && !root.refreshPending; onClicked: {
                root.refreshPending = true
                root.showFeedback(qsTr("正在刷新当前页…"), true); AgentServiceClient.refreshCapabilityPage()
            } }
            UiButton { text: manualOptions.visible ? qsTr("收起手动工具") : qsTr("手动工具"); onClicked: manualOptions.visible = !manualOptions.visible }
        }
        ColumnLayout {
        id: manualOptions
        Layout.fillWidth: true
        visible: false
        spacing: 8
        Text { text: qsTr("选择要分析的软件（来自软件目录当前页）"); color: Theme.ink2; font.pixelSize: 12 }
        UiComboBox {
            id: softwareChoice; objectName: "aiSoftwareChoice"; Layout.fillWidth: true
            model: root.softwareRows; textRole: "name"; valueRole: "softwareId"; enabled: !root.busy
            onCurrentIndexChanged: {
                if (explorationRoot && currentIndex >= 0 && currentIndex < root.softwareRows.length) explorationRoot.text = root.softwareRows[currentIndex].installLocation || ""
            }
        }
        RowLayout {
            Layout.fillWidth: true
            UiInput { id: explorationRoot; objectName: "aiExplorationRoot"; Layout.fillWidth: true; enabled: !root.busy; placeholderText: qsTr("探索目录：每次读文件/运行入口均重新验证范围") }
            UiButton { text: qsTr("选择目录"); enabled: !root.busy; onClicked: pickRoot.open() }
        }
        UiCheckBox { id: allowExecution; enabled: !root.busy; text: qsTr("本次允许运行程序探测（还需实际激活 Full Access；不是只读沙箱，可能产生副作用）") }
        UiCheckBox { id: shareOutput; enabled: !root.busy; text: qsTr("本次允许把探测结果发送到模型（可能包含目录、包名和文档信息，请确认范围无敏感数据）") }
        RowLayout {
            Layout.fillWidth: true
            UiButton { objectName: "identifySoftwareButton"; text: qsTr("仅 AI 识别"); enabled: AgentServiceClient.connected && root.status.ready === true && !root.busy && !!root.selectedId; onClicked: AgentServiceClient.startAi("IDENTIFY", root.selectedId, {}) }
            UiButton { objectName: "exploreSoftwareButton"; text: qsTr("探索内部能力"); kind: "primary"; enabled: AgentServiceClient.connected && root.status.ready === true && !root.busy && !!root.selectedId; onClicked: AgentServiceClient.startAi("EXPLORE", root.selectedId, {rootPath: explorationRoot.text.trim(), allowExecution: allowExecution.checked, shareToolOutput: shareOutput.checked}) }
            Item { Layout.fillWidth: true }
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText; font.pixelSize: 12
            color: root.status.lastError ? Theme.alert : Theme.ink2
            text: root.status.lastError || root.stateLabel(root.status.state) + qsTr(" · 软件分析 %1 份 · 能力描述 %2 条 · 工具步骤 %3")
                .arg(root.status.analysisCount || 0).arg(root.status.recordCount || 0).arg((root.status.gateway || {}).toolCount || 0)
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText; font.pixelSize: 11; color: Theme.muted
            text: (root.status.lastJob || {}).message || qsTr("未知、推断、有证据的描述与可用性分别保存。文件/帮助文本可能有恶意指令，模型不能绕过本地执行器；原始证据只保留在本机缓存。")
        }
        RowLayout {
            Layout.fillWidth: true
            UiButton { text: qsTr("批量识别当前页前 10 项"); enabled: !root.busy && root.status.ready === true && root.softwareRows.length > 0;
                onClicked: { batchDialog.kind = "IDENTIFY"; batchDialog.open() } }
            UiButton { text: qsTr("批量探索当前页前 10 项"); enabled: !root.busy && root.status.ready === true && root.softwareRows.length > 0;
                onClicked: { batchDialog.kind = "EXPLORE"; batchDialog.open() } }
        }
        Text { Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.muted; textFormat: Text.PlainText;
            text: root.status.batch && root.status.batch.total ? qsTr("批量任务：%1 · 已完成 %2/%3 · 失败 %4").arg(root.status.batch.state).arg(root.status.batch.completed).arg(root.status.batch.total).arg(root.status.batch.failed) : "" }
        UiCheckBox { id: filterSelected; text: qsTr("只显示当前软件的能力"); onClicked: AgentServiceClient.loadCapabilities(0, checked ? root.selectedId : "") }
        }
        Text {
            Layout.fillWidth: true; visible: !root.capabilityRows.length
            text: qsTr("还没有能力描述。初始化完成一项，这里就会出现一项。")
            color: Theme.muted; font.pixelSize: 12; wrapMode: Text.Wrap
        }
        ListView {
            id: list; objectName: "softwareCapabilities"; Layout.fillWidth: true
            Layout.preferredHeight: 360; clip: true; model: stableCapabilities
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            delegate: Rectangle {
                id: capability
                required property var entry
                readonly property var modelData: entry
                width: list.width; height: Math.max(102, description.implicitHeight + 18); color: Theme.surface
                ColumnLayout {
                    id: description; x: 0; y: 6; width: parent.width - 12; spacing: 5
                    RowLayout {
                        Layout.fillWidth: true
                        Text { Layout.fillWidth: true; text: capability.modelData.name; textFormat: Text.PlainText; color: Theme.ink; font.pixelSize: 13; elide: Text.ElideRight }
                        UiButton { text: qsTr("详情"); onClicked: { details.value = capability.modelData; details.open() } }
                        UiButton { text: qsTr("复查"); enabled: !root.busy && !!capability.modelData.probeSpec;
                            onClicked: { checkDialog.value = capability.modelData; checkDialog.open() } }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: capability.modelData.researchWarning
                            ? ((capability.modelData.evidenceRefs || []).length > 0 ? qsTr("未取得联网资料，已保留本机观察") : qsTr("未取得联网资料，已保留清单与核对结果"))
                            : (capability.modelData.evidenceRefs || []).length > 0 ? qsTr("有本机观察")
                            : (capability.modelData.researchSources || []).length > 0 ? qsTr("有公开资料，未验证本机能力") : qsTr("依据软件清单推断")
                        textFormat: Text.PlainText; color: Theme.muted; font.pixelSize: 11; wrapMode: Text.Wrap
                    }
                    Text { Layout.fillWidth: true; text: root.withoutSources(capability.modelData.description); textFormat: Text.PlainText; color: Theme.ink2; font.pixelSize: 12; wrapMode: Text.Wrap; maximumLineCount: 4; elide: Text.ElideRight }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.lineSoft }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("匹配 %1 条").arg(root.page.total || 0); color: Theme.muted; font.pixelSize: 11 }
            Item { Layout.fillWidth: true }
            UiButton { text: qsTr("上一页"); enabled: (root.page.offset || 0) > 0; onClicked: AgentServiceClient.loadCapabilities(Math.max(0, root.page.offset - 50), filterSelected.checked ? root.selectedId : "") }
            UiButton { text: qsTr("下一页"); enabled: (root.page.nextOffset || 0) < (root.page.total || 0); onClicked: AgentServiceClient.loadCapabilities(root.page.nextOffset, filterSelected.checked ? root.selectedId : "") }
        }
    }
}
