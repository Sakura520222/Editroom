import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "settingsDialog"
    required property var languageSettings
    anchors.centerIn: parent
    width: Math.min(460, parent.width - 32)
    modal: true
    title: qsTr("Settings")
    standardButtons: Dialog.Close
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
    }
}
