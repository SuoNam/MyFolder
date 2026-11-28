pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

Rectangle {
    id: root
    implicitHeight: content.implicitHeight + 28
    radius: Theme.radius; color: Theme.surface; border.color: Theme.line
    readonly property var status: AgentServiceClient.discoveryStatus
    readonly property var metadata: status.metadata || ({})
    readonly property var page: AgentServiceClient.softwarePage
    readonly property var rows: page.rows || []
    readonly property bool busy: status.busy === true
    readonly property var maintenance: AgentServiceClient.maintenanceStatus
    property double loadedRevision: -1
    function paths(text) { return text.split(/\r?\n/).map(value => value.trim()).filter(value => value.length > 0) }
    function stateText(state) {
        return ({UNCONFIGURED: qsTr("未配置设备"), LOADING: qsTr("正在恢复软件表"), IDLE: qsTr("尚未发现"),
            COLLECTING: qsTr("正在发现软件"), CANCELLING: qsTr("正在取消"), CANCELLED: qsTr("已取消，原结果保留"),
            READY: qsTr("发现完成"), PARTIAL: qsTr("部分结果，请检查扫描限制"), FAILED: qsTr("发现失败")})[state] || state
    }
    function configureFields() {
        if (status.state === "LOADING" || status.state === "UNCONFIGURED") {
            rootsInput.text = ""; exclusionsInput.text = ""; loadedRevision = -1; return
        }
        if (metadata.configuration && loadedRevision !== status.revision) {
            const config = metadata.configuration
            rootsInput.text = (config.roots || []).join("\n")
            exclusionsInput.text = (config.exclusions || []).join("\n")
            pathTools.checked = config.includePathTools === true
            entriesBudget.value = config.maxEntries || 20000
            durationBudget.value = Math.round((config.maxDurationMs || 30000) / 1000)
            loadedRevision = status.revision
        }
    }
    Component.onCompleted: configureFields()
    Connections { target: AgentServiceClient; function onDiscoveryStatusChanged() { root.configureFields() } }
    FolderDialog {
        id: chooseRoot
        title: qsTr("选择允许扫描的软件目录")
        onAccepted: {
            let path = decodeURIComponent(selectedFolder.toString().replace(/^file:\/\//, ""))
            if (Qt.platform.os === "windows" && path.startsWith("/")) path = path.substring(1)
            rootsInput.text += (rootsInput.text.trim().length ? "\n" : "") + path
        }
    }
    Timer { id: searchDelay; interval: 250; onTriggered: AgentServiceClient.loadSoftwarePage(0, search.text) }
    ColumnLayout {
        id: content; x: 14; y: 14; width: parent.width - 28; spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("软件发现与目录"); color: Theme.ink; font.pixelSize: 14; font.bold: true }
            Item { Layout.fillWidth: true }
            UiButton {
                objectName: "startDiscoveryButton"
                text: qsTr("保存扫描范围")
                enabled: AgentServiceClient.connected && !root.busy && root.status.state !== "UNCONFIGURED"
                onClicked: AgentServiceClient.refreshDiscovery({roots: root.paths(rootsInput.text), exclusions: root.paths(exclusionsInput.text),
                    maxEntries: entriesBudget.value, maxDurationMs: durationBudget.value * 1000, maxCandidates: 500,
                    maxDepth: 24, includePathTools: pathTools.checked})
            }
            UiButton { text: qsTr("取消"); visible: root.busy; enabled: root.status.state === "COLLECTING"; onClicked: AgentServiceClient.cancelDiscovery() }
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 11
            text: qsTr("安装记录会自动采集。保存自定义目录后，配置了模型密钥时才会扫描这些目录。留空不会扫盘。发现阶段不读取文件正文或执行候选程序。")
        }
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("允许目录"); color: Theme.ink2; font.pixelSize: 12 }
            Item { Layout.fillWidth: true }
            UiButton { text: qsTr("添加目录"); enabled: !root.busy; onClicked: chooseRoot.open() }
        }
        ScrollView {
            Layout.fillWidth: true; Layout.preferredHeight: 76
            TextArea {
                id: rootsInput; objectName: "discoveryRoots"; enabled: !root.busy
                placeholderText: qsTr("例如 C:/Tools 或 /opt/tools；每行一个目录")
                font.pixelSize: 12; color: Theme.ink; selectByMouse: true; wrapMode: TextEdit.Wrap
                background: Rectangle { radius: Theme.radiusSm; color: Theme.surface; border.color: Theme.line }
            }
        }
        Text { text: qsTr("排除目录（可选，每行一个绝对路径）"); color: Theme.ink2; font.pixelSize: 12 }
        ScrollView {
            Layout.fillWidth: true; Layout.preferredHeight: 60
            TextArea {
                id: exclusionsInput; enabled: !root.busy
                font.pixelSize: 12; color: Theme.ink; selectByMouse: true; wrapMode: TextEdit.Wrap
                background: Rectangle { radius: Theme.radiusSm; color: Theme.surface; border.color: Theme.line }
            }
        }
        UiCheckBox { id: pathTools; enabled: !root.busy; text: qsTr("同时枚举 PATH 中各绝对目录的直接工具入口（不递归、不执行）") }
        RowLayout {
            Layout.fillWidth: true
            UiCheckBox { id: autoScan; checked: (root.maintenance.policy || {}).discoveryEnabled === true; text: qsTr("定时重新发现（使用上次成功扫描的范围，不调用模型）") }
            SpinBox { id: autoMinutes; from: 5; to: 1440; value: Math.round(((root.maintenance.policy || {}).discoveryIntervalMs || 900000) / 60000) }
            Text { text: qsTr("分钟"); color: Theme.muted }
            UiButton { text: qsTr("保存自动发现设置"); enabled: AgentServiceClient.connected && root.maintenance.ready === true && root.maintenance.busy !== true;
                onClicked: AgentServiceClient.configureMaintenance({discoveryEnabled: autoScan.checked, discoveryIntervalMs: autoMinutes.value * 60000}) }
        }
        Text { Layout.fillWidth: true; text: root.maintenance.lastError || ""; visible: text.length > 0; color: Theme.alert; wrapMode: Text.Wrap; textFormat: Text.PlainText }
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("条目上限"); color: Theme.ink2; font.pixelSize: 12 }
            SpinBox { id: entriesBudget; from: 1; to: 100000; value: 20000; editable: true; enabled: !root.busy }
            Text { text: qsTr("时间上限（秒）"); color: Theme.ink2; font.pixelSize: 12 }
            SpinBox { id: durationBudget; from: 1; to: 120; value: 30; editable: true; enabled: !root.busy }
            Item { Layout.fillWidth: true }
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 12
            color: root.status.lastError ? Theme.alert : Theme.ink2
            text: !AgentServiceClient.connected ? qsTr("Agent Service 未连接") : root.status.lastError ||
                root.stateText(root.status.state) + qsTr(" · 软件记录 %1 条 · 修订 %2").arg(root.status.recordCount || 0).arg(root.status.revision || 0)
        }
        Text {
            Layout.fillWidth: true; visible: root.busy; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 11
            text: (root.status.progress || {}).stage === "INSTALLED" ? qsTr("正在读取系统安装记录…") :
                qsTr("已访问 %1 项，候选 %2 项").arg((root.status.progress || {}).entriesVisited || 0).arg((root.status.progress || {}).candidatesFound || 0)
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 11
            text: qsTr("扫描范围按服务器和设备保存在本机。配置模型密钥后，新的清单会自动进入 AI 识别和探索。")
        }
        UiInput {
            id: search; objectName: "softwareSearch"; Layout.fillWidth: true
            placeholderText: qsTr("筛选名称、版本、发布者或目录")
            onTextChanged: searchDelay.restart()
        }
        ListView {
            id: list; objectName: "softwareCatalogList"; Layout.fillWidth: true
            Layout.preferredHeight: Math.min(340, root.rows.length * 84); clip: true; model: root.rows
            ScrollBar.vertical: ScrollBar {}
            delegate: Rectangle {
                id: entry
                required property var modelData
                width: list.width; height: 84; color: "transparent"
                Column {
                    x: 0; y: 5; width: parent.width - 12; spacing: 4
                    Text { width: parent.width; text: entry.modelData.name + "  " + (entry.modelData.version || qsTr("版本未知")); textFormat: Text.PlainText; color: Theme.ink; font.pixelSize: 12; elide: Text.ElideRight }
                    Text {
                        width: parent.width; textFormat: Text.PlainText; color: Theme.muted; font.pixelSize: 11; elide: Text.ElideRight
                        text: (entry.modelData.discoveryState === "REGISTERED" ? qsTr("安装记录") : qsTr("待识别候选")) + " · " +
                            ({OBSERVED: qsTr("本轮已观察"), STALE: qsTr("历史记录待复查"), MISSING: qsTr("已缺失")})[entry.modelData.presence] + " · " + qsTr("未验证可用性")
                    }
                    Text { width: parent.width; text: entry.modelData.entryPath || entry.modelData.installLocation || qsTr("目录未知"); textFormat: Text.PlainText; color: Theme.muted; font.pixelSize: 10; elide: Text.ElideMiddle }
                    Text {
                        width: parent.width; textFormat: Text.PlainText; color: Theme.muted; font.pixelSize: 10; elide: Text.ElideRight
                        text: (entry.modelData.aiIdentity || {}).name
                            ? qsTr("AI 识别：%1").arg(entry.modelData.aiIdentity.name)
                                + (entry.modelData.aiIdentity.purpose ? " · " + entry.modelData.aiIdentity.purpose : "")
                            : (entry.modelData.sourceEvidence || []).map(value => value.source).join(" / ")
                    }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.lineSoft }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("匹配 %1 条，当前从 %2 开始").arg(root.page.total || 0).arg((root.page.offset || 0) + (root.rows.length ? 1 : 0)); color: Theme.muted; font.pixelSize: 11 }
            Item { Layout.fillWidth: true }
            UiButton { text: qsTr("上一页"); enabled: (root.page.offset || 0) > 0; onClicked: AgentServiceClient.loadSoftwarePage(Math.max(0, root.page.offset - 50), search.text) }
            UiButton { text: qsTr("下一页"); enabled: (root.page.nextOffset || 0) < (root.page.total || 0); onClicked: AgentServiceClient.loadSoftwarePage(root.page.nextOffset, search.text) }
        }
    }
}
