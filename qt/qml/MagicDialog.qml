import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "magicDialog"
    property var controller: null
    readonly property int phase: controller ? controller.phase : 0
    readonly property bool busy: phase === 1 || phase === 2
    readonly property bool reviewing: phase === 3
    width: Math.min(600, parent.width - 32)
    anchors.centerIn: parent
    modal: true
    title: qsTr("Magic")
    closePolicy: Popup.CloseOnEscape

    function openFor(magic) {
        controller = magic
        controller.probe(provider.currentIndex)
        open()
    }

    onClosed: {
        if (controller)
            controller.cancel()
        controller = null
    }

    contentItem: ColumnLayout {
        spacing: 10
        ComboBox {
            id: provider
            objectName: "magicProvider"
            Layout.fillWidth: true
            Accessible.name: qsTr("Editing provider")
            model: [qsTr("Local Quick Edit"), "Claude Code", "Codex"]
            enabled: !dialog.busy && !dialog.reviewing
            onActivated: if (dialog.controller) dialog.controller.probe(currentIndex)
        }
        RowLayout {
            Layout.fillWidth: true
            visible: provider.currentIndex > 0 && !dialog.reviewing
            enabled: !dialog.busy
            TextField {
                id: modelName
                Layout.fillWidth: true
                Accessible.name: qsTr("Model name")
                placeholderText: qsTr("Model name (optional)")
                maximumLength: 128
            }
            ComboBox {
                id: effort
                Accessible.name: qsTr("Reasoning effort")
                textRole: "label"
                valueRole: "value"
                model: [
                    { label: qsTr("Default effort"), value: "" },
                    { label: qsTr("Low effort"), value: "low" },
                    { label: qsTr("Medium effort"), value: "medium" },
                    { label: qsTr("High effort"), value: "high" }
                ]
            }
        }
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 116
            visible: provider.currentIndex > 0 && !dialog.reviewing
            enabled: !dialog.busy
            TextArea {
                id: request
                objectName: "magicRequest"
                Accessible.name: qsTr("Editing request")
                placeholderText: qsTr("Describe the edit")
                wrapMode: Text.Wrap
            }
        }
        ProgressBar {
            Layout.fillWidth: true
            visible: dialog.busy
            indeterminate: true
        }
        Image {
            objectName: "magicPreview"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(150, dialog.parent.height * 0.28)
            visible: dialog.reviewing && dialog.controller && dialog.controller.duration > 0
            source: dialog.reviewing && dialog.controller ? dialog.controller.preview : ""
            cache: false
            fillMode: Image.PreserveAspectFit
            Accessible.name: qsTr("Draft preview")
        }
        Label {
            Layout.fillWidth: true
            visible: dialog.reviewing && dialog.controller !== null
            text: dialog.reviewing && dialog.controller
                ? qsTr("Draft clips (%1)").arg(dialog.controller.clipCount) : ""
        }
        Slider {
            id: scrub
            Layout.fillWidth: true
            visible: dialog.reviewing && dialog.controller && dialog.controller.duration > 0
            Accessible.name: qsTr("Preview time")
            from: 0
            to: dialog.controller ? dialog.controller.duration : 0
            onVisibleChanged: if (visible) value = 0
            onMoved: if (dialog.controller) dialog.controller.seek(value)
        }
        Label {
            Layout.fillWidth: true
            text: dialog.controller ? dialog.controller.status : ""
            wrapMode: Text.Wrap
        }
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(76, note.implicitHeight)
            visible: dialog.controller && dialog.controller.reply.length > 0
            Label {
                id: note
                width: dialog.width - 42
                text: dialog.controller ? dialog.controller.reply : ""
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button {
                text: dialog.busy ? qsTr("Stop") : dialog.reviewing ? qsTr("Discard draft") : qsTr("Close")
                onClicked: dialog.close()
            }
            Button {
                objectName: "magicRun"
                visible: !dialog.busy
                enabled: dialog.controller && (dialog.reviewing || provider.currentIndex === 0 || request.text.trim().length > 0)
                text: dialog.reviewing ? qsTr("Apply draft") : qsTr("Prepare draft")
                onClicked: {
                    if (dialog.reviewing) {
                        if (dialog.controller.apply())
                            dialog.close()
                    } else {
                        dialog.controller.start(provider.currentIndex, provider.currentIndex === 0 ? "" : request.text,
                                                provider.currentIndex === 0 ? "" : modelName.text.trim(),
                                                provider.currentIndex === 0 ? "" : effort.currentValue)
                    }
                }
            }
        }
    }
}
