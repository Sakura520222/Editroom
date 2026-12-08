pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    required property var manager
    readonly property var update: manager.state

    anchors.centerIn: parent
    modal: true
    width: Math.min(510, parent ? parent.width - 24 : 510)
    height: Math.min(510, parent ? parent.height - 20 : 510)
    padding: 16
    title: qsTr("Updates")
    standardButtons: Dialog.Close

    contentItem: ScrollView {
        id: scroll
        clip: true
        contentWidth: availableWidth
        contentHeight: body.implicitHeight

        ColumnLayout {
            id: body
            width: scroll.availableWidth
            height: implicitHeight
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: dialog.update.version
                          ? qsTr("Installed version %1").arg(dialog.update.version)
                          : qsTr("Development build")
                }
                Button {
                    objectName: "checkForUpdates"
                    text: dialog.update.checking ? qsTr("Checking…") : qsTr("Check Now")
                    enabled: dialog.update.supported && !dialog.update.busy
                    onClicked: dialog.manager.checkNow()
                }
            }
            Label {
                Layout.fillWidth: true
                visible: dialog.update.lastCheck.length > 0
                text: qsTr("Last checked %1").arg(dialog.update.lastCheck)
            }
            CheckBox {
                objectName: "automaticUpdates"
                text: qsTr("Automatically check for updates")
                checked: dialog.update.automatic
                enabled: dialog.update.supported && !dialog.update.busy
                onClicked: dialog.manager.setAutomatic(checked)
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Channel") }
                ComboBox {
                    objectName: "updateChannel"
                    Accessible.name: qsTr("Update channel")
                    Layout.fillWidth: true
                    model: [qsTr("Stable"), qsTr("Beta and stable")]
                    currentIndex: dialog.update.beta ? 1 : 0
                    enabled: dialog.update.supported && !dialog.update.busy
                    onActivated: (index) => dialog.manager.setIncludeBetas(index === 1)
                }
            }
            Label {
                Layout.fillWidth: true
                visible: dialog.update.skipTag.length > 0
                text: qsTr("%1 is skipped during automatic checks.").arg(dialog.update.skipTag)
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                visible: dialog.update.tag.length > 0
                text: qsTr("Editroom %1 is available").arg(dialog.update.tag)
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                visible: dialog.update.tag.length > 0 && dialog.update.notes.length > 0
                text: dialog.update.notes
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                visible: dialog.update.status.length > 0
                text: dialog.update.status
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            ProgressBar {
                visible: dialog.update.downloading
                Layout.fillWidth: true
                indeterminate: dialog.update.progress === 0
                value: dialog.update.progress
                Accessible.name: qsTr("Update download progress")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: dialog.update.tag.length > 0
                Button {
                    visible: dialog.update.downloading
                    text: qsTr("Cancel Download")
                    onClicked: dialog.manager.cancelDownload()
                }
                Button {
                    visible: dialog.update.stagedPath.length > 0
                    text: qsTr("Open Download Folder")
                    onClicked: dialog.manager.showDownload()
                }
                Button {
                    visible: !dialog.update.downloading && dialog.update.stagedPath.length === 0
                    enabled: dialog.update.canDownload
                    text: qsTr("Download Update")
                    onClicked: dialog.manager.download()
                }
                Button {
                    visible: !dialog.update.busy && dialog.update.stagedPath.length === 0
                    text: qsTr("Remind Me Later")
                    onClicked: dialog.manager.remindLater()
                }
                Button {
                    visible: !dialog.update.busy && dialog.update.stagedPath.length === 0
                    text: qsTr("Skip This Version")
                    onClicked: dialog.manager.skip()
                }
            }
        }
    }
}
