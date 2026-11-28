pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    ColumnLayout {
        anchors.fill: parent; anchors.margins: 16; spacing: 12
        Text { text: qsTr("本机感知"); font.pixelSize: 22; font.bold: true; color: Theme.ink }
        Text { Layout.fillWidth: true; text: qsTr("系统与软件事实 → AI 识别/探索 → 能力描述与复查 → 综合报告。任务仍由统一执行层实施；中央规划属于 v2.1。");
            wrapMode: Text.Wrap; color: Theme.muted; font.pixelSize: 12 }
        TabBar {
            id: tabs; Layout.fillWidth: true; objectName: "perceptionTabs"
            spacing: 4
            padding: 4
            background: Rectangle {
                radius: Theme.radius
                color: Theme.sunken
                border.color: Theme.line
            }
            PerceptionTab { text: qsTr("系统清单") }
            PerceptionTab { text: qsTr("软件发现") }
            PerceptionTab { text: qsTr("AI 与能力") }
            PerceptionTab { text: qsTr("资源/网络") }
            PerceptionTab { text: qsTr("报告/共享") }
        }
        ScrollView {
            id: scroll; Layout.fillWidth: true; Layout.fillHeight: true; contentWidth: availableWidth; clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            Loader {
                width: scroll.availableWidth
                sourceComponent: [inventory, discovery, ai, resources, reports][tabs.currentIndex]
            }
        }
    }
    component PerceptionTab: TabButton {
        id: tab
        implicitHeight: 32
        leftPadding: 3
        rightPadding: 3
        hoverEnabled: true
        font.family: Theme.uiFont
        font.pixelSize: 12
        font.weight: checked ? Font.DemiBold : Font.Medium
        background: Rectangle {
            radius: Theme.radiusSm
            color: tab.checked ? Theme.signalWash : tab.down || tab.hovered ? Theme.surface : "transparent"
            border.color: tab.visualFocus ? Theme.signal : tab.checked ? Theme.signalEdge : "transparent"
        }
        contentItem: Text {
            text: tab.text
            font: tab.font
            color: tab.checked ? Theme.signalDeep : Theme.ink2
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
    }
    Component { id: inventory; DeviceInventoryPanel {} }
    Component { id: discovery; SoftwareDiscoveryPanel {} }
    Component { id: ai; AiExplorationPanel {} }
    Component { id: resources; ResourceMonitorPanel {} }
    Component { id: reports; PerceptionReportPanel {} }
}
