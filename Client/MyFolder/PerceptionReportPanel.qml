pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: root
    implicitHeight: content.implicitHeight + 28
    radius: Theme.radius; color: Theme.surface; border.color: Theme.line
    readonly property var status: AgentServiceClient.reportStatus
    readonly property var policy: status.policy || ({})
    readonly property var preview: status.preview || ({})
    ColumnLayout {
        id: content; x: 14; y: 14; width: parent.width - 28; spacing: 10
        Text { text: qsTr("感知报告与共享"); color: Theme.ink; font.pixelSize: 14; font.bold: true }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 11
            text: qsTr("登录后默认向当前账号的控制服务器自动上报。不会发送安装路径、扫描目录或文件正文；关闭上报不会删除服务器已有报告，旧数据按时效过期。")
        }
        UiCheckBox {
            objectName: "sharePerceptionReport"
            text: qsTr("向当前服务器共享设备感知报告（按设备保存选择）")
            checked: root.policy.enabled === true
            enabled: AgentServiceClient.connected && root.status.configured && !root.status.busy
            onClicked: AgentServiceClient.configureReports({enabled: checked})
        }
        UiCheckBox {
            text: qsTr("包含软件名称、版本及发布者")
            checked: root.policy.includeSoftwareNames !== false
            enabled: AgentServiceClient.connected && root.status.configured && !root.status.busy
            onClicked: AgentServiceClient.configureReports({includeSoftwareNames: checked})
        }
        UiCheckBox {
            text: qsTr("包含网卡 IP 与默认路由网关（默认不共享）")
            checked: root.policy.includeNetworkAddresses === true
            enabled: AgentServiceClient.connected && root.status.configured && !root.status.busy
            onClicked: AgentServiceClient.configureReports({includeNetworkAddresses: checked})
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; color: root.status.lastError ? Theme.alert : Theme.ink2; font.pixelSize: 12
            text: root.status.lastError || qsTr("修订 %1 · 已确认 %2 · %3 · %4")
                .arg(root.status.revision || 0).arg(root.status.ackRevision || 0)
                .arg(root.status.pending ? qsTr("等待确认/重发") : qsTr("无待发报告"))
                .arg(root.status.serverSupported ? qsTr("服务端支持报告 v1") : qsTr("等待服务端连接/协议支持"))
        }
        Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText; color: Theme.ink; font.pixelSize: 12
            text: root.preview.summary || qsTr("等待本机感知数据…")
        }
        ScrollView {
            Layout.fillWidth: true; Layout.preferredHeight: 160
            TextArea {
                objectName: "reportPreview"; readOnly: true; selectByMouse: true
                textFormat: TextEdit.PlainText; wrapMode: TextEdit.Wrap
                font.family: Theme.dataFont; font.pixelSize: 10; color: Theme.muted
                text: JSON.stringify(root.preview, null, 2)
                background: Rectangle { radius: Theme.radiusSm; color: Theme.sunken; border.color: Theme.line }
            }
        }
        UiButton {
            text: qsTr("立即尝试上报")
            enabled: AgentServiceClient.connected && root.policy.enabled === true && root.status.connected === true && root.status.serverSupported === true && !root.status.busy
            onClicked: AgentServiceClient.publishReport()
        }
    }
}
