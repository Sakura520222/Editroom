import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "settingsDialog"
    required property var languageSettings
    required property var backend
    property var agentRows: []
    property string agentMessage: ""
    readonly property bool agentSettings: Qt.platform.os === "windows"
    anchors.centerIn: parent
    width: Math.min(agentSettings ? 520 : 460, parent.width - 32)
    modal: true
    title: qsTr("Settings")
    standardButtons: Dialog.Close
    onOpened: {
        agentMessage = ""
        refreshAgents()
    }

    function refreshAgents() {
        agentRows = agentSettings && backend ? backend.agentConnections() : []
    }

    function changeAgent(client, enabled) {
        const error = backend.configureAgent(client, enabled)
        agentMessage = error || qsTr("Restart the client or open a new session to load the change.")
        refreshAgents()
    }

    Connections {
        target: dialog.backend
        function onMcpChanged() {
            if (dialog.opened)
                dialog.refreshAgents()
        }
    }

    contentItem: ColumnLayout {
        spacing: 16
        Label { text: qsTr("Interface language"); Layout.fillWidth: true; wrapMode: Text.Wrap }
        ComboBox {
            objectName: "interfaceLanguage"
            Layout.fillWidth: true
            Accessible.name: qsTr("Interface language")
            model: ["简体中文", "English (United States)"]
            currentIndex: dialog.languageSettings.language === "zh_CN" ? 0 : 1
            onActivated: dialog.languageSettings.language = currentIndex === 0 ? "zh_CN" : "en_US"
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: dialog.languageSettings.restartRequired
                ? qsTr("Language saved. Restart Editroom to apply it to all windows and messages.")
                : qsTr("Language changes take effect after restarting Editroom.")
        }
        ColumnLayout {
            visible: dialog.agentSettings
            Layout.fillWidth: true
            spacing: 8
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("External agent connections"); Layout.fillWidth: true; wrapMode: Text.Wrap }
                Button { text: qsTr("Refresh clients"); onClicked: dialog.refreshAgents() }
            }
            Repeater {
                model: dialog.agentRows
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Label { text: modelData.name; Layout.fillWidth: true }
                        Label { text: modelData.status; Layout.fillWidth: true; wrapMode: Text.Wrap }
                    }
                    Button {
                        visible: !modelData.canDisconnect || modelData.repair
                        enabled: modelData.canConnect
                        text: modelData.repair ? qsTr("Update path") : qsTr("Connect")
                        onClicked: dialog.changeAgent(modelData.name, true)
                    }
                    Button {
                        visible: modelData.canDisconnect
                        text: qsTr("Disconnect")
                        onClicked: dialog.changeAgent(modelData.name, false)
                    }
                }
            }
            Label {
                visible: text.length > 0
                text: dialog.agentMessage
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
        }
    }
}
