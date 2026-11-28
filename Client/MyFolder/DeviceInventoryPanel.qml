pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: root
    implicitHeight: content.implicitHeight + 28
    radius: Theme.radius
    color: Theme.surface
    border.color: Theme.line
    readonly property var status: AgentServiceClient.inventoryStatus
    readonly property var snapshot: status.snapshot || ({})
    readonly property var system: snapshot.system || ({})
    readonly property var collection: snapshot.collection || ({})
    readonly property bool busy: status.busy === true
    readonly property var software: snapshot.software || []
    readonly property string stateLabel: ({
        "IDLE": qsTr("尚未采集"), "COLLECTING": qsTr("正在采集…"), "CANCELLING": qsTr("正在取消…"),
        "CANCELLED": qsTr("已取消，上次结果保留"), "READY": qsTr("采集完成"),
        "PARTIAL": qsTr("部分结果，存在限制"), "FAILED": qsTr("采集失败，上次结果保留")
    })[status.state || "IDLE"] || status.state
    readonly property var filtered: {
        const needle = search.text.trim().toLowerCase()
        return needle.length ? software.filter(row =>
            String(row.name + " " + row.version + " " + row.publisher).toLowerCase().indexOf(needle) >= 0) : software
    }
    function bytes(value) {
        return value > 0 ? (value / (1024 * 1024 * 1024)).toFixed(1) + " GiB" : qsTr("未知")
    }
    ColumnLayout {
        id: content
        x: 14
        y: 14
        width: parent.width - 28
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Text { text: qsTr("本机系统与软件清单"); color: Theme.ink; font.pixelSize: 14; font.bold: true }
            Item { Layout.fillWidth: true }
            UiButton {
                objectName: "refreshInventoryButton"
                text: qsTr("采集 / 刷新")
                enabled: AgentServiceClient.connected && !root.busy
                onClicked: AgentServiceClient.refreshInventory()
            }
            UiButton {
                objectName: "cancelInventoryButton"
                text: qsTr("取消")
                visible: root.busy
                enabled: root.status.state !== "CANCELLING"
                onClicked: AgentServiceClient.cancelInventory()
            }
        }
        Text {
            Layout.fillWidth: true
            text: qsTr("只读采集系统信息与安装记录；不扫盘、不启动软件、不调用 AI，也不会自动上传这些信息。登记安装不代表当前可用。用户安装记录按采集进程账户读取，系统服务账户不等于当前桌面用户。")
            wrapMode: Text.Wrap
            color: Theme.muted
            font.pixelSize: 11
        }
        Text {
            Layout.fillWidth: true
            text: !AgentServiceClient.connected ? qsTr("Agent Service 未连接，请先启动客户端设备连接。") :
                root.status.lastError || root.stateLabel
            color: Theme.muted
            wrapMode: Text.Wrap
            font.pixelSize: 12
        }
        Text {
            Layout.fillWidth: true
            visible: !!root.snapshot.collectedAt
            text: (root.system.osName || "") + " · " + (root.system.architecture || "") + "\n"
                  + qsTr("逻辑 CPU：%1　内存：%2　时区：%3")
                    .arg(root.system.logicalCpuCount > 0 ? root.system.logicalCpuCount : qsTr("未知"))
                    .arg(root.bytes(root.system.memoryTotalBytes)).arg(root.system.timeZone || qsTr("未知"))
                  + "\n" + qsTr("采集时间：%1　安装记录：%2 条").arg(root.snapshot.collectedAt || "").arg(root.software.length)
            color: Theme.ink2
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: root.collection.truncated === true || (root.collection.issues || []).length > 0
            text: root.collection.truncated ? qsTr("已达到数量或数据大小上限，当前仅展示部分清单。") :
                qsTr("部分来源未能采集：%1").arg((root.collection.issues || []).map(row => row.source + ": " + row.code).join("；"))
            color: Theme.muted
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }
        UiInput {
            id: search
            objectName: "inventorySearch"
            Layout.fillWidth: true
            visible: root.software.length > 0
            placeholderText: qsTr("筛选软件名称、版本或发布者")
        }
        ListView {
            id: list
            objectName: "inventoryList"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(280, root.filtered.length * 72)
            visible: root.filtered.length > 0
            clip: true
            model: root.filtered
            ScrollBar.vertical: ScrollBar {}
            delegate: Rectangle {
                id: rowDelegate
                required property var modelData
                required property int index
                width: list.width
                height: 72
                color: "transparent"
                Column {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.top: parent.top
                    anchors.topMargin: 6
                    spacing: 3
                    Text { width: parent.width; text: rowDelegate.modelData.name + "  " + (rowDelegate.modelData.version || qsTr("版本未知")); textFormat: Text.PlainText; color: Theme.ink; font.pixelSize: 12; elide: Text.ElideRight }
                    Text { width: parent.width; text: (rowDelegate.modelData.publisher || "") + " · " + rowDelegate.modelData.source + " · " + qsTr("可用性未验证"); textFormat: Text.PlainText; color: Theme.muted; font.pixelSize: 10; elide: Text.ElideRight }
                    Text { width: parent.width; text: rowDelegate.modelData.installLocation || qsTr("安装记录未提供目录"); textFormat: Text.PlainText; color: Theme.muted; font.pixelSize: 10; elide: Text.ElideMiddle }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.lineSoft }
            }
        }
    }
}
