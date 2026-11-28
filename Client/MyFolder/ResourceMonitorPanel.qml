pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: root
    implicitHeight: content.implicitHeight + 28
    radius: Theme.radius; color: Theme.surface; border.color: Theme.line
    readonly property var status: AgentServiceClient.resourceStatus
    readonly property var sample: status.snapshot || ({})
    readonly property var interfaces: sample.interfaces || []
    property double now: Date.now()
    readonly property double age: sample.sampledAt ? Math.max(0, now - Date.parse(sample.sampledAt)) : -1
    function bytes(value) { return typeof value === "number" && isFinite(value) && value >= 0 ? Theme.formatBytes(value) : qsTr("未知") }
    function percent(value) { return typeof value === "number" && isFinite(value) ? value.toFixed(1) + "%" : qsTr("等待有效采样") }
    function rate(value) { return value && typeof value.value === "number" ? bytes(value.value) + "/s" : qsTr("未知/预热中") }
    function link(value) { return typeof value === "number" && value > 0 ? (value / 1000000).toFixed(0) + " Mbps" : qsTr("未知") }
    Timer { interval: 1000; running: true; repeat: true; onTriggered: root.now = Date.now() }
    ColumnLayout {
        id: content; x: 14; y: 14; width: parent.width - 28; spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("资源与网络监测"); color: Theme.ink; font.pixelSize: 14; font.bold: true }
            Item { Layout.fillWidth: true }
            UiButton {
                objectName: "toggleResourceMonitor"; enabled: AgentServiceClient.connected
                text: root.status.enabled ? qsTr("停止监测") : qsTr("开启监测")
                onClicked: AgentServiceClient.configureResources(!root.status.enabled, interval.value * 1000)
            }
            UiButton { text: qsTr("立即采样"); enabled: AgentServiceClient.connected && root.status.enabled === true && !root.status.busy; onClicked: AgentServiceClient.sampleResources() }
        }
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("采样间隔（秒）"); color: Theme.ink2; font.pixelSize: 12 }
            SpinBox { id: interval; from: 1; to: 60; value: 5; editable: true }
            UiButton { text: qsTr("应用"); enabled: AgentServiceClient.connected && root.status.enabled === true; onClicked: AgentServiceClient.configureResources(true, interval.value * 1000) }
            Item { Layout.fillWidth: true }
        }
        Text {
            Layout.fillWidth: true; textFormat: Text.PlainText; wrapMode: Text.Wrap; font.pixelSize: 12
            color: root.status.lastError || root.age > Math.max(15000, (root.status.intervalMs || 5000) * 3) ? Theme.alert : Theme.ink2
            text: !AgentServiceClient.connected ? qsTr("Agent Service 未连接，显示的可能是旧样本") :
                root.status.lastError || !root.status.enabled ? (root.status.lastError || qsTr("监测已关闭")) :
                root.age < 0 ? qsTr("等待第一次采样…") : qsTr("最后采样：%1（%2 秒前）").arg(root.sample.sampledAt).arg(Math.round(root.age / 1000))
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 13; color: Theme.ink
            text: qsTr("CPU：%1　内存：%2\n内存可用 %3 / 总计 %4　网卡 %5 个")
                .arg(root.percent((root.sample.cpu || {}).value)).arg(root.percent((root.sample.memory || {}).usedPercent))
                .arg(root.bytes((root.sample.memory || {}).availableBytes)).arg(root.bytes((root.sample.memory || {}).totalBytes)).arg(root.interfaces.length)
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 11
            text: qsTr("CPU/吞吐按相邻样本计数差计算，第一帧或计数重置时为未知。网卡链路速率是驱动报告的标称值，不是实测带宽；不会主动跑公网测速。代理/TUN 名称仅为线索，默认路由候选不保证某个目的地址的最终路由。GPU、磁盘 I/O 当前不支持。")
        }
        ListView {
            id: list; objectName: "resourceInterfaces"; Layout.fillWidth: true
            Layout.preferredHeight: Math.min(280, root.interfaces.length * 90)
            model: root.interfaces; clip: true; ScrollBar.vertical: ScrollBar {}
            delegate: Rectangle {
                id: iface
                required property var modelData
                width: list.width; height: 90; color: "transparent"
                Column {
                    y: 6; width: parent.width - 12; spacing: 4
                    Text { width: parent.width; textFormat: Text.PlainText; text: iface.modelData.name + " · " + iface.modelData.type + " · " + (iface.modelData.running ? qsTr("已连接") : qsTr("未运行")); color: Theme.ink; font.pixelSize: 12; elide: Text.ElideRight }
                    Text { width: parent.width; text: qsTr("接收 %1　发送 %2　链路↓%3 ↑%4").arg(root.rate(iface.modelData.receiveRate)).arg(root.rate(iface.modelData.sendRate)).arg(root.link((iface.modelData.link || {}).receiveLinkBitsPerSecond)).arg(root.link((iface.modelData.link || {}).sendLinkBitsPerSecond)); color: Theme.ink2; font.pixelSize: 11; elide: Text.ElideRight }
                    Text { width: parent.width; textFormat: Text.PlainText; text: (iface.modelData.addresses || []).map(value => value.address + "/" + value.prefixLength).join(" · "); color: Theme.muted; font.pixelSize: 10; elide: Text.ElideRight }
                    Text { width: parent.width; text: iface.modelData.tunnelSuspectedFromName ? qsTr("名称提示可能存在隧道，不作为直连判定依据") : qsTr("MTU %1").arg(iface.modelData.mtu); color: Theme.muted; font.pixelSize: 10; elide: Text.ElideRight }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.lineSoft }
            }
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText; color: Theme.muted; font.pixelSize: 11
            text: qsTr("默认路由候选：%1").arg((root.sample.defaultRouteCandidates || []).map(row => row.family + " #" + row.interfaceIndex + " → " + row.gateway).join("；") || qsTr("未采到"))
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText; color: Theme.muted; font.pixelSize: 11
            text: qsTr("本地卷（约每 30 秒刷新）：%1").arg((root.sample.volumes || []).map(row => row.path + " " + root.bytes(row.availableBytes) + " / " + root.bytes(row.totalBytes)).join("；") || qsTr("未知"))
        }
    }
}
