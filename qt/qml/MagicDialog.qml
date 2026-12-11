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
        if (controller !== magic)
            request.clear()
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
                objectName: "magicEffort"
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
            visible: !dialog.reviewing
            enabled: !dialog.busy
            TextArea {
                id: request
                objectName: "magicRequest"
                readonly property string beforeCursor: text.slice(0, cursorPosition)
                readonly property int candidate: beforeCursor.lastIndexOf("@")
                readonly property string prefix: candidate >= 0 ? beforeCursor.slice(candidate) : ""
                Accessible.name: qsTr("Editing request")
                placeholderText: provider.currentIndex === 0
                    ? qsTr("Type Add title “…” at the end, or leave blank for Quick Edit")
                    : qsTr("Describe the edit")
                wrapMode: Text.Wrap
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: !dialog.reviewing
            enabled: !dialog.busy
            ComboBox {
                id: mentions
                objectName: "magicReferences"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                Accessible.name: qsTr("Project references")
                displayText: qsTr("Insert @ reference")
                function choices(prefix) {
                    if (!dialog.controller)
                        return []
                    const entries = dialog.controller.referenceChoices(prefix)
                    return provider.currentIndex === 0
                        ? entries.filter(entry => entry === "@playhead" || entry.startsWith("@marker:")) : entries
                }
                readonly property var matching: visible && request.prefix.length > 0 ? choices(request.prefix) : []
                model: !visible || !dialog.controller ? []
                    : matching.length ? matching : choices("")
                enabled: count > 0
                currentIndex: -1
                onActivated: index => {
                    const option = textAt(index)
                    if (matching.length)
                        request.remove(request.candidate, request.cursorPosition)
                    request.insert(request.cursorPosition, option + " ")
                    currentIndex = -1
                    request.forceActiveFocus()
                }
            }
            ComboBox {
                objectName: "magicHistory"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                Accessible.name: qsTr("Request history")
                displayText: qsTr("Request history")
                textRole: "text"
                model: dialog.controller ? dialog.controller.history : []
                enabled: count > 0
                currentIndex: -1
                onActivated: index => {
                    request.text = textAt(index)
                    request.cursorPosition = request.length
                    currentIndex = -1
                    request.forceActiveFocus()
                }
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
            Layout.preferredHeight: Math.min(240, dialog.parent.height * 0.32)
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
        RowLayout {
            Layout.fillWidth: true
            visible: dialog.reviewing && dialog.controller && dialog.controller.duration > 0
            Button {
                objectName: "magicPlay"
                text: dialog.controller && dialog.controller.playing ? qsTr("Pause") : qsTr("Play")
                onClicked: dialog.controller.togglePlayback()
            }
            Slider {
                objectName: "magicSeek"
                Layout.fillWidth: true
                Accessible.name: qsTr("Preview time")
                from: 0
                to: dialog.controller ? dialog.controller.duration : 0
                value: dialog.controller ? dialog.controller.time : 0
                onMoved: if (dialog.controller) dialog.controller.seek(value)
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: dialog.reviewing
            Button {
                objectName: "magicUndo"
                text: qsTr("Undo")
                enabled: dialog.controller && dialog.controller.canUndo
                onClicked: dialog.controller.undo()
            }
            Button {
                objectName: "magicRedo"
                text: qsTr("Redo")
                enabled: dialog.controller && dialog.controller.canRedo
                onClicked: dialog.controller.redo()
            }
            Slider {
                objectName: "magicVolume"
                Layout.fillWidth: true
                Accessible.name: qsTr("Preview volume")
                enabled: dialog.controller && dialog.controller.duration > 0
                value: dialog.controller ? dialog.controller.volume : 1
                onMoved: dialog.controller.setVolume(value)
            }
            Button {
                objectName: "magicReopenAudio"
                text: qsTr("Reconnect audio")
                Accessible.description: qsTr("Switch to the current Windows default output")
                enabled: dialog.controller && dialog.controller.playing
                onClicked: dialog.controller.reopenAudio()
            }
        }
        Label {
            Layout.fillWidth: true
            text: dialog.controller ? (dialog.controller.previewError || dialog.controller.status) : ""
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
                enabled: dialog.controller && (dialog.reviewing ? dialog.controller.canApply
                    : provider.currentIndex === 0 || request.text.trim().length > 0)
                text: dialog.reviewing ? qsTr("Apply draft") : qsTr("Prepare draft")
                onClicked: {
                    if (dialog.reviewing) {
                        if (dialog.controller.apply())
                            dialog.close()
                    } else {
                        dialog.controller.start(provider.currentIndex, request.text,
                                                provider.currentIndex === 0 ? "" : modelName.text.trim(),
                                                provider.currentIndex === 0 ? "" : effort.currentValue)
                    }
                }
            }
        }
    }
}
