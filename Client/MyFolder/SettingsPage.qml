pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    signal logoutRequested()
    property string accountName: ""
    property string accountEmail: ""
    property string displayName: ""
    property string accountMessage: ""
    property var storageUsage: null
    property bool preferenceBusy: false

    function refreshContent() {
        HttpHandler.loadAccountProfile()
        HttpHandler.loadStorageUsage()
    }

    function formatBytes(value) {
        var n = Number(value || 0); var units = ["B", "KiB", "MiB", "GiB", "TiB"]; var i = 0
        while (n >= 1024 && i < units.length - 1) { n /= 1024; i++ }
        return (i === 0 ? n.toFixed(0) : n.toFixed(1)) + " " + units[i]
    }

    Component.onCompleted: root.refreshContent()

    Connections {
        target: HttpHandler
        function onAccountProfileResult(response) {
            if (response.status === 200 && response.data) {
                root.accountName = response.data.account || ""
                root.accountEmail = response.data.email || ""
                root.displayName = response.data.displayName || root.accountName
                GlobalStatus.autoAcceptDeviceTransfers = response.data.autoAcceptDeviceTransfers === true
            } else root.accountMessage = response.message || qsTr("无法读取账号信息")
        }
        function onDisplayNameUpdateResult(response) {
            if (response.status === 200 && response.data) {
                root.displayName = response.data.displayName || root.displayName
                root.accountMessage = qsTr("用户名已保存")
            } else root.accountMessage = response.message || qsTr("保存失败")
        }
        function onStorageUsageResult(response) { if (response.status === 200) root.storageUsage = response.data }
        function onTransferPreferencesUpdateResult(response) {
            root.preferenceBusy = false
            if (response.status === 200 && response.data) {
                GlobalStatus.autoAcceptDeviceTransfers = response.data.autoAcceptDeviceTransfers === true
                root.accountMessage = qsTr("自动接收设置已保存")
            } else {
                root.accountMessage = response.message || qsTr("保存自动接收设置失败")
            }
        }
    }

    ScrollView {
        id: settingsScroll
        anchors.fill: parent
        anchors.margins: 16
        contentWidth: availableWidth
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

        ColumnLayout {
            width: Math.min(760, settingsScroll.availableWidth)
            x: Math.max(0, (settingsScroll.availableWidth - width) / 2)
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                Text { text: qsTr("设置"); font.pixelSize: 22; font.bold: true; color: Theme.ink }
                Item { Layout.fillWidth: true }
            }

            SettingsCard {
                title: qsTr("目录")
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 12

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text { text: qsTr("同步目录"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 7
                            UiInput {
                                Layout.fillWidth: true
                                mono: true
                                text: GlobalStatus.dataFolder
                                readOnly: true
                            }
                            UiButton {
                                text: qsTr("打开")
                                onClicked: ShellIntegration.openFolder(GlobalStatus.dataFolder)
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text { text: qsTr("收到的文件保存到"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                        UiInput {
                            Layout.fillWidth: true
                            mono: true
                            text: RelayDownloadManager.receiveRoot
                            onEditingFinished: {
                                RelayDownloadManager.receiveRoot = text
                                LanTransferManager.receiveRoot = RelayDownloadManager.receiveRoot
                                text = RelayDownloadManager.receiveRoot
                            }
                        }
                        UiButton {
                            text: qsTr("打开文件夹")
                            onClicked: ShellIntegration.openFolder(RelayDownloadManager.receiveRoot)
                        }
                        Text {
                            visible: ShellIntegration.lastError.length > 0
                            Layout.fillWidth: true
                            text: ShellIntegration.lastError
                            color: Theme.alert
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                        }
                    }
                }
            }

            SettingsCard {
                title: qsTr("传输通道")
                badge: qsTr("建议保持默认")
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("按顺序尝试，第一条可用通道会被采用；后续通道用于自动兜底。")
                        font.pixelSize: 12
                        color: Theme.muted
                        wrapMode: Text.WordWrap
                    }
                    RouteLadder {
                        Layout.fillWidth: true
                        Layout.maximumWidth: 520
                        animate: false
                        rungs: [
                            {name: "LAN", state: "live", note: qsTr("同一局域网内直传，速度最快")},
                            {name: "P2P", state: "live", note: qsTr("ICE/STUN 打洞，DTLS 加密传输")},
                            {name: "RELAY", state: "live", note: qsTr("服务器中转兜底")}
                        ]
                    }
                }
            }

            SettingsCard {
                title: qsTr("接收文件")
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    RowLayout {
                        Layout.fillWidth: true
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Text { text: qsTr("自动接收其他设备的文件"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                            Text { text: qsTr("此设置跟随账号，并同步到所有桌面客户端"); font.pixelSize: 10; color: Theme.muted }
                        }
                        Switch {
                            checked: GlobalStatus.autoAcceptDeviceTransfers
                            enabled: !root.preferenceBusy
                            Accessible.name: qsTr("自动接收其他设备的文件")
                            onToggled: {
                                root.preferenceBusy = true
                                HttpHandler.updateTransferPreferences(checked)
                            }
                        }
                    }
                }
            }

            SettingsCard {
                title: qsTr("连接")
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    InfoRow { label: qsTr("服务器"); value: Config.baseUrl }
                    InfoRow { label: qsTr("状态"); value: WebSocketClient.connectionState }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text { text: qsTr("设备名称"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                        RowLayout {
                            Layout.fillWidth: true; spacing: 7
                            UiInput { id: deviceNameInput; Layout.fillWidth: true; text: DeviceManager.deviceName; maximumLength: 64 }
                            UiButton {
                                text: qsTr("保存")
                                enabled: !DeviceManager.busy && deviceNameInput.text.trim().length > 0
                                onClicked: DeviceManager.updateDeviceName(deviceNameInput.text)
                            }
                        }
                        Text { visible: deviceNameStatus.text.length > 0; id: deviceNameStatus; font.pixelSize: 11; color: Theme.muted }
                        Connections {
                            target: DeviceManager
                            function onDeviceNameUpdateFinished(success, message) {
                                deviceNameStatus.color = success ? Theme.signalDeep : Theme.alert
                                deviceNameStatus.text = success ? qsTr("设备名称已保存") : message
                            }
                        }
                    }
                    InfoRow { label: qsTr("设备 ID"); value: DeviceManager.deviceId; dim: true }
                }
            }

            SettingsCard {
                title: qsTr("Agent 权限")
                badge: AuthorityManager.activationState === "ACTIVE"
                       ? qsTr("已生效") : qsTr("需要激活")
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Harness 决定 MyFolder 是否限制工具；系统权限决定执行进程实际拿到的 Windows/Linux 权限。")
                        color: Theme.muted
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 8
                        rowSpacing: 8
                        Repeater {
                            model: [
                                { value: "STANDARD", label: qsTr("Standard") },
                                { value: "FULL_ACCESS", label: qsTr("Full Access") },
                                { value: "FULL_TRUST", label: qsTr("Full Trust") },
                                { value: "SYSTEM_MODE", label: qsTr("SYSTEM Mode") }
                            ]
                            delegate: UiButton {
                                required property var modelData
                                Layout.fillWidth: true
                                text: modelData.label
                                kind: AuthorityManager.preset === modelData.value ? "primary" : "secondary"
                                onClicked: AuthorityManager.requestPreset(modelData.value)
                            }
                        }
                    }
                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.lineSoft }
                    InfoRow { label: qsTr("Harness"); value: AuthorityManager.harnessPolicy }
                    InfoRow { label: qsTr("系统执行器"); value: AuthorityManager.osExecutor }
                    InfoRow { label: qsTr("审批"); value: AuthorityManager.approvalPolicy }
                    InfoRow { label: qsTr("生命周期"); value: AuthorityManager.lifetime; dim: true }
                    InfoRow { label: qsTr("Agent Service"); value: AgentServiceClient.connectionState }
                    InfoRow { label: qsTr("Agent 控制通道"); value: AgentServiceClient.agentServerState }
                    InfoRow { label: qsTr("Full Trust Executor"); value: AgentServiceClient.adminSessionState }
                    Text {
                        visible: AgentServiceClient.adminSessionError.length > 0
                        text: AgentServiceClient.adminSessionError
                        color: Theme.alert
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    Text {
                        visible: AgentServiceClient.agentServerError.length > 0
                        text: AgentServiceClient.agentServerError
                        color: "#b33a3a"
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    InfoRow {
                        label: qsTr("Service PID")
                        value: AgentServiceClient.servicePid > 0 ? String(AgentServiceClient.servicePid) : "—"
                        dim: true
                    }
                    InfoRow { label: qsTr("Desktop Agent"); value: AgentServiceClient.desktopAgentState }
                    InfoRow {
                        label: qsTr("桌面会话 / PID")
                        value: (AgentServiceClient.desktopSessionId.length > 0
                                ? AgentServiceClient.desktopSessionId : "—") + " / "
                               + (AgentServiceClient.desktopAgentPid > 0
                                  ? String(AgentServiceClient.desktopAgentPid) : "—")
                        dim: true
                    }
                    UiButton {
                        Layout.fillWidth: true
                        text: qsTr("重启 Desktop Agent")
                        kind: "secondary"
                        enabled: AgentServiceClient.connected
                        onClicked: AgentServiceClient.restartDesktopAgent()
                    }
                    UiButton {
                        Layout.fillWidth: true
                        visible: Qt.platform.os === "windows"
                        text: AgentServiceClient.machineServiceBusy
                              ? qsTr("正在启用 SYSTEM Service…")
                              : qsTr("启用 SYSTEM Mode（需要一次 UAC）")
                        kind: "secondary"
                        enabled: AgentServiceClient.connected
                                 && !AgentServiceClient.machineServiceBusy
                        onClicked: AgentServiceClient.provisionWindowsServiceCredentials()
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: Qt.platform.os === "windows"
                                 && AgentServiceClient.machineServiceState !== "IDLE"
                        text: AgentServiceClient.machineServiceState === "READY"
                              ? qsTr("LocalSystem 服务已安装、凭据已写入并已启动。SYSTEM 权限请求将由该服务直接证明和执行。")
                              : AgentServiceClient.machineServiceError
                        color: AgentServiceClient.machineServiceState === "READY"
                               ? Theme.signalDeep
                               : AgentServiceClient.machineServiceState === "CANCELLED"
                                 ? Theme.muted : Theme.alert
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: AgentServiceClient.lastError.length > 0
                        text: AgentServiceClient.lastError
                        color: Theme.alert
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: AuthorityManager.statusText.length > 0
                        text: AuthorityManager.statusText
                        color: AuthorityManager.activationState === "FAILED" ? Theme.alert : Theme.muted
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                    }
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Standard / Full Access 使用当前用户权限；Full Trust 经一次 UAC 启动本次会话的管理员执行器，退出或降权时回收其子进程；SYSTEM Mode 使用独立 LocalSystem 服务。管理员与 SYSTEM 流程仍待实机验收。")
                        color: Theme.faint
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                    }
                }
            }

            SettingsCard {
                visible: root.storageUsage !== null
                title: qsTr("存储空间")
                badge: root.storageUsage && root.storageUsage.systemRole === "SUPER_ADMIN" ? qsTr("超级管理员") : root.storageUsage && root.storageUsage.tier === "PREMIUM" ? qsTr("高级用户") : qsTr("普通用户")
                ColumnLayout {
                    Layout.fillWidth: true; spacing: 8
                    InfoRow { label: qsTr("已使用"); value: root.storageUsage ? root.formatBytes(root.storageUsage.usedBytes) : "—" }
                    InfoRow { label: qsTr("容量上限"); value: root.storageUsage && root.storageUsage.limitBytes !== null ? root.formatBytes(root.storageUsage.limitBytes) : qsTr("不限量") }
                    Text { text: qsTr("私人文件与本人贡献到群组的文件共同计入额度。"); color: Theme.muted; font.pixelSize: 11 }
                }
            }

            SettingsCard {
                title: qsTr("账号")
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 9
                    Text { text: qsTr("用户名"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 7
                        UiInput {
                            id: accountDisplayNameInput
                            Layout.fillWidth: true
                            text: root.displayName
                            maximumLength: 40
                        }
                        UiButton {
                            text: qsTr("保存")
                            enabled: accountDisplayNameInput.text.trim().length >= 2
                            onClicked: HttpHandler.updateDisplayName(accountDisplayNameInput.text)
                        }
                    }
                    InfoRow { label: qsTr("登录账号"); value: root.accountName; dim: true }
                    InfoRow { label: qsTr("邮箱"); value: root.accountEmail; dim: true }
                    Text {
                        visible: root.accountMessage.length > 0
                        text: root.accountMessage
                        color: Theme.muted
                        font.pixelSize: 11
                    }
                }
            }

            SettingsCard {
                title: qsTr("资源管理器右键菜单")
                badge: ShellIntegration.enabledCount === 0
                       ? qsTr("已关闭")
                       : qsTr("已启用 %1 项").arg(ShellIntegration.enabledCount)
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("选择文件右键时显示的 MyFolder 功能。关闭全部功能后，MyFolder 入口也会隐藏。")
                        color: Theme.muted
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                    }
                    Repeater {
                        model: ShellIntegration.commands
                        delegate: Rectangle {
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: 58
                            radius: 7
                            color: Theme.sunken
                            border.width: 1
                            border.color: Theme.lineSoft

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 10
                                spacing: 10
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 3
                                    Text {
                                        text: modelData.title
                                        color: Theme.ink
                                        font.pixelSize: 12
                                        font.weight: Font.Medium
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.description
                                        color: Theme.muted
                                        font.pixelSize: 10
                                        elide: Text.ElideRight
                                    }
                                }
                                Switch {
                                    checked: modelData.enabled
                                    Accessible.name: modelData.title
                                    onToggled: ShellIntegration.setCommandEnabled(modelData.id, checked)
                                }
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("修改后重新打开文件右键菜单即可生效。")
                        color: Theme.faint
                        font.pixelSize: 10
                    }
                }
            }

            SettingsCard {
                title: qsTr("软件更新")
                badge: UpdateManager.mandatory ? qsTr("必须更新")
                      : UpdateManager.updateAvailable ? qsTr("发现新版本")
                      : qsTr("%1 通道").arg(UpdateManager.channel === "beta" ? qsTr("测试") : qsTr("稳定"))
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text { text: qsTr("更新通道"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                        Item { Layout.fillWidth: true }
                        UiComboBox {
                            model: [qsTr("稳定通道"), qsTr("测试通道")]
                            currentIndex: UpdateManager.channel === "beta" ? 1 : 0
                            onActivated: UpdateManager.channel = currentIndex === 1 ? "beta" : "stable"
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        ColumnLayout {
                            Layout.fillWidth: true; spacing: 3
                            Text { text: qsTr("自动检查更新"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                            Text { text: qsTr("启动后延迟检查，此后每 6 小时检查一次"); font.pixelSize: 10; color: Theme.muted }
                        }
                        Switch {
                            checked: UpdateManager.automaticCheck
                            Accessible.name: qsTr("自动检查更新")
                            onToggled: UpdateManager.automaticCheck = checked
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        ColumnLayout {
                            Layout.fillWidth: true; spacing: 3
                            Text { text: qsTr("自动下载更新"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                            Text { text: qsTr("下载后先完成 SHA-256 校验，再提示安装"); font.pixelSize: 10; color: Theme.muted }
                        }
                        Switch {
                            checked: UpdateManager.automaticDownload
                            Accessible.name: qsTr("自动下载更新")
                            onToggled: UpdateManager.automaticDownload = checked
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        ColumnLayout {
                            Layout.fillWidth: true; spacing: 3
                            Text { text: qsTr("校验后自动启动安装"); font.pixelSize: 12; font.weight: Font.Medium; color: Theme.ink2 }
                            Text { text: qsTr("安装时会退出 MyFolder；Linux 会请求管理员授权"); font.pixelSize: 10; color: Theme.muted }
                        }
                        Switch {
                            checked: UpdateManager.automaticInstall
                            enabled: UpdateManager.automaticDownload
                            Accessible.name: qsTr("校验后自动启动安装")
                            onToggled: UpdateManager.automaticInstall = checked
                        }
                    }

                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.lineSoft }

                    RowLayout {
                        Layout.fillWidth: true
                        InfoRow { Layout.fillWidth: true; label: qsTr("当前版本"); value: UpdateManager.currentVersion }
                        Text {
                            visible: UpdateManager.latestVersion.length > 0
                            text: qsTr("最新 %1").arg(UpdateManager.latestVersion)
                            color: UpdateManager.updateAvailable ? Theme.signalDeep : Theme.muted
                            font.pixelSize: 11
                            font.weight: Font.Medium
                        }
                    }
                    Text {
                        visible: UpdateManager.statusMessage.length > 0
                        Layout.fillWidth: true
                        text: UpdateManager.statusMessage
                        color: UpdateManager.state === "error" ? Theme.alert
                             : UpdateManager.updateAvailable ? Theme.signalDeep : Theme.muted
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                    }
                    Text {
                        visible: UpdateManager.updateAvailable && UpdateManager.releaseNotes.length > 0
                        Layout.fillWidth: true
                        text: UpdateManager.releaseNotes
                        color: Theme.muted
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                    }
                    ColumnLayout {
                        visible: ["downloading", "paused", "verifying", "ready"].indexOf(UpdateManager.state) >= 0
                        Layout.fillWidth: true
                        spacing: 6
                        UiProgress { Layout.fillWidth: true; value: UpdateManager.progress; channel: "LAN" }
                        RowLayout {
                            Layout.fillWidth: true
                            Text {
                                text: root.formatBytes(UpdateManager.bytesReceived) + " / " + root.formatBytes(UpdateManager.totalBytes)
                                color: Theme.muted; font.pixelSize: 10; font.family: Theme.dataFont
                            }
                            Item { Layout.fillWidth: true }
                            Text {
                                visible: UpdateManager.state === "downloading" && UpdateManager.bytesPerSecond > 0
                                text: {
                                    var speed = UpdateManager.bytesPerSecond
                                    var remaining = Math.max(0, UpdateManager.totalBytes - UpdateManager.bytesReceived)
                                    var seconds = speed > 0 ? Math.ceil(remaining / speed) : 0
                                    var eta = seconds >= 60 ? Math.ceil(seconds / 60) + qsTr(" 分钟")
                                                            : seconds + qsTr(" 秒")
                                    return root.formatBytes(speed) + "/s · " + qsTr("约剩 %1").arg(eta)
                                }
                                color: Theme.muted; font.pixelSize: 10; font.family: Theme.dataFont
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        UiButton {
                            text: UpdateManager.state === "checking" ? qsTr("检查中…") : qsTr("检查更新")
                            enabled: UpdateManager.state !== "checking" && UpdateManager.state !== "downloading"
                            onClicked: UpdateManager.checkForUpdates(true)
                        }
                        UiButton {
                            visible: UpdateManager.updateAvailable && ["available", "paused", "error"].indexOf(UpdateManager.state) >= 0
                            kind: "primary"
                            text: UpdateManager.state === "paused" ? qsTr("继续下载") : qsTr("下载更新")
                            enabled: UpdateManager.canDownload
                            onClicked: UpdateManager.downloadUpdate()
                        }
                        UiButton {
                            visible: UpdateManager.state === "downloading"
                            text: qsTr("暂停")
                            onClicked: UpdateManager.pauseDownload()
                        }
                        UiButton {
                            visible: ["downloading", "paused"].indexOf(UpdateManager.state) >= 0
                            kind: "quiet"
                            text: qsTr("取消")
                            onClicked: UpdateManager.cancelDownload()
                        }
                        UiButton {
                            visible: UpdateManager.state === "ready"
                            kind: "primary"
                            text: qsTr("立即重启更新")
                            onClicked: UpdateManager.installUpdate()
                        }
                        UiButton {
                            visible: UpdateManager.updateAvailable && !UpdateManager.mandatory
                                     && UpdateManager.state !== "downloading"
                            kind: "quiet"
                            text: qsTr("跳过此版本")
                            onClicked: UpdateManager.skipVersion()
                        }
                        Item { Layout.fillWidth: true }
                    }
                }
            }

            SettingsCard {
                title: qsTr("关于")
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    InfoRow { label: qsTr("版本"); value: Qt.application.version }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        UiButton { text: qsTr("版本发布页"); onClicked: UpdateManager.openDownloadPage() }
                        Item { Layout.fillWidth: true }
                        UiButton {
                            kind: "danger"
                            text: qsTr("退出登录")
                            onClicked: {
                                DeviceManager.stop(true)
                                WebSocketClient.disconnectFromServer()
                                HttpHandler.logout()
                                root.logoutRequested()
                            }
                        }
                    }
                }
            }
        }
    }

    component SettingsCard: Rectangle {
        id: card
        default property alias content: inner.data
        property string title: ""
        property string badge: ""

        Layout.fillWidth: true
        implicitHeight: cardColumn.implicitHeight
        radius: Theme.radius
        color: Theme.surface
        border.width: 1
        border.color: Theme.line

        ColumnLayout {
            id: cardColumn
            width: parent.width
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 14
                Layout.rightMargin: 14
                Layout.topMargin: 12
                Layout.bottomMargin: 11
                Text { text: card.title; font.pixelSize: 14; font.weight: Font.DemiBold; color: Theme.ink }
                Item { Layout.fillWidth: true }
                UiChip { visible: card.badge.length > 0; channel: "LAN"; text: card.badge }
            }

            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.lineSoft }

            ColumnLayout {
                id: inner
                Layout.fillWidth: true
                Layout.leftMargin: 14
                Layout.rightMargin: 14
                Layout.topMargin: 12
                Layout.bottomMargin: 14
                spacing: 10
            }
        }
    }

    component InfoRow: RowLayout {
        property string label: ""
        property string value: ""
        property bool dim: false

        Layout.fillWidth: true
        spacing: 12

        Text {
            Layout.preferredWidth: 88
            text: parent.label
            font.family: Theme.dataFont
            font.pixelSize: 10
            font.letterSpacing: 1.3
            color: Theme.faint
        }
        Text {
            Layout.fillWidth: true
            text: parent.value
            font.family: Theme.dataFont
            font.pixelSize: 12
            color: parent.dim ? Theme.muted : Theme.ink
            elide: Text.ElideMiddle
        }
    }
}
