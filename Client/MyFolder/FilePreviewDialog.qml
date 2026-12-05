import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MyTest 1.0

Dialog {
    id: preview
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(860, Math.max(260, (parent ? parent.width : 900) - 32))
    height: Math.min(720, Math.max(280, (parent ? parent.height : 760) - 36))
    modal: true
    padding: 12
    closePolicy: Popup.CloseOnEscape

    property var entry: null
    signal downloadRequested(var file)
    FilePreviewSession { id: session }
    function supports(name) { return session.supports(name) }
    function present(file, scope, scopeId) {
        entry = file
        open()
        HttpHandler.previewScoped(session, String(file.path || ""), String(file.name || file.path || ""),
                                  Number(file.size || 0), scope, scopeId)
    }
    onClosed: {
        session.close()
        entry = null
    }

    background: Rectangle {
        color: Theme.surface
        radius: 10
        border.color: Theme.line
    }
    contentItem: ColumnLayout {
        spacing: 10
        RowLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                text: preview.entry ? String(preview.entry.name || preview.entry.path || "") : qsTr("文件预览")
                textFormat: Text.PlainText
                color: Theme.ink
                font.family: Theme.uiFont
                font.bold: true
                font.pixelSize: 15
                elide: Text.ElideRight
            }
            UiButton {
                text: qsTr("下载原件")
                enabled: !!preview.entry
                onClicked: {
                    const file = preview.entry
                    preview.close()
                    preview.downloadRequested(file)
                }
            }
            UiButton { text: qsTr("关闭"); onClicked: preview.close() }
        }
        Rectangle {
            Layout.fillHeight: true
            Layout.fillWidth: true
            color: Theme.sunken
            radius: 7
            border.color: Theme.line
            clip: true

            ScrollView {
                anchors.fill: parent
                anchors.margins: 2
                contentWidth: availableWidth
                visible: session.textMode && !session.busy && !session.error
                TextArea {
                    text: session.text || qsTr("空文件")
                    textFormat: TextEdit.PlainText
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    color: Theme.ink
                    font.family: Theme.uiFont
                    font.pixelSize: 13
                    background: null
                }
            }
            Image {
                objectName: "filePreviewImage"
                anchors.fill: parent
                anchors.margins: 6
                source: session.image
                cache: false
                fillMode: Image.PreserveAspectFit
                visible: source.toString().length > 0 && !session.error
            }
            BusyIndicator { anchors.centerIn: parent; running: session.busy }
            Label {
                anchors.centerIn: parent
                width: Math.max(120, parent.width - 38)
                visible: session.error.length > 0
                text: session.error
                color: Theme.ink
                font.family: Theme.uiFont
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
            }
        }
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            visible: session.pages > 0
            UiButton { text: qsTr("上一页"); enabled: !session.busy && session.page > 1; onClicked: session.showPage(session.page - 1) }
            Label { text: qsTr("%1 / %2 页").arg(session.page).arg(session.pages); color: Theme.ink }
            UiButton { text: qsTr("下一页"); enabled: !session.busy && session.page < session.pages; onClicked: session.showPage(session.page + 1) }
        }
    }
}
