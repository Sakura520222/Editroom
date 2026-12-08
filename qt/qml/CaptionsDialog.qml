pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as NativeDialogs

Dialog {
    id: dialog
    required property var backend
    property string clipId: ""
    property var panel: ({})
    property bool sizeEdited: false
    property bool positionEdited: false
    readonly property var transcription: backend.transcription || null
    readonly property var style: panel.style || ({})
    readonly property var cues: panel.cues || []
    readonly property var selectedCue: list.currentIndex >= 0 ? cues[list.currentIndex] || null : null

    title: qsTr("Captions")
    anchors.centerIn: parent
    modal: true
    closePolicy: Popup.CloseOnEscape
    width: Math.min(520, parent ? parent.width - 28 : 520)
    height: Math.min(480, parent ? parent.height - 24 : 480)
    padding: 14

    function openFor(id) {
        clipId = id
        tabs.currentIndex = 0
        reload()
        open()
    }

    function reload() {
        panel = backend.captionPanel(clipId)
        if (list.currentIndex >= cues.length)
            list.currentIndex = -1
        cueText.text = selectedCue ? selectedCue.text : ""
        hidden.checked = style.hidden === true
        highlight.checked = style.highlight === true
        outline.checked = style.outline === true
        size.value = Number(style.size ?? 64)
        position.value = Math.round(Number(style.y ?? 0.78) * 100)
        ink.selected = style.textColor || "white"
        accent.selected = style.highlightColor || "#ffd640"
        stroke.selected = style.outlineColor || "black"
        sizeEdited = positionEdited = ink.edited = accent.edited = stroke.edited = false
    }

    component ColorButton: Button {
        id: swatch
        property color selected: "white"
        property bool edited: false
        Layout.fillWidth: true
        onClicked: {
            colorDialog.target = swatch
            colorDialog.selectedColor = selected
            colorDialog.open()
        }
        contentItem: Label {
            text: swatch.selected.toString()
            horizontalAlignment: Text.AlignHCenter
            color: (swatch.selected.r * 0.299 + swatch.selected.g * 0.587 + swatch.selected.b * 0.114) > 0.55
                ? "#151515" : "white"
        }
        background: Rectangle {
            color: swatch.selected
            border.color: "#888888"
            radius: 3
        }
    }

    Connections {
        target: dialog.backend
        function onModelsChanged() {
            if (dialog.opened)
                dialog.reload()
        }
    }

    NativeDialogs.FileDialog {
        id: imports
        title: qsTr("Import Source Captions")
        nameFilters: [qsTr("Timed captions (*.srt *.json)"), qsTr("SubRip subtitles (*.srt)"),
                      qsTr("Timed-word transcript (*.json)")]
        onAccepted: {
            const words = selectedFile.toString().toLowerCase().endsWith(".json")
            dialog.backend.importCaptionSource(selectedFile, dialog.clipId, words)
            dialog.reload()
        }
    }

    NativeDialogs.ColorDialog {
        id: colorDialog
        property var target
        options: NativeDialogs.ColorDialog.ShowAlphaChannel
        onAccepted: if (target) {
            target.selected = selectedColor
            target.edited = true
        }
    }

    NativeDialogs.FileDialog {
        id: chooseRecognizer
        title: qsTr("Choose whisper-cli")
        nameFilters: Qt.platform.os === "windows"
            ? [qsTr("Application (*.exe)"), qsTr("All files (*)")] : [qsTr("All files (*)")]
        onAccepted: recognizer.program = selectedFile
    }

    NativeDialogs.FileDialog {
        id: chooseModel
        title: qsTr("Choose the Whisper Model")
        nameFilters: [qsTr("GGML models (*.bin)"), qsTr("All files (*)")]
        onAccepted: recognizer.model = selectedFile
    }

    Dialog {
        id: recognizer
        property url program: ""
        property url model: ""
        modal: true
        anchors.centerIn: parent
        width: Math.min(464, parent ? parent.width - 22 : 464)
        title: qsTr("Local Transcription")
        closePolicy: Popup.CloseOnEscape
        onAboutToShow: {
            program = dialog.backend.transcriptionCli
            model = dialog.backend.transcriptionModel
            speechLanguage.text = dialog.backend.transcriptionLanguage
        }
        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Choose a local whisper.cpp executable and GGML model. Audio stays on this device.")
            }
            RowLayout {
                Layout.fillWidth: true
                TextField {
                    Layout.fillWidth: true
                    readOnly: true
                    selectByMouse: true
                    text: recognizer.program.toString()
                    placeholderText: qsTr("Whisper executable")
                }
                Button { text: qsTr("Browse…"); onClicked: chooseRecognizer.open() }
            }
            RowLayout {
                Layout.fillWidth: true
                TextField {
                    Layout.fillWidth: true
                    readOnly: true
                    selectByMouse: true
                    text: recognizer.model.toString()
                    placeholderText: qsTr("Whisper model")
                }
                Button { text: qsTr("Browse…"); onClicked: chooseModel.open() }
            }
            RowLayout {
                Label { text: qsTr("Language") }
                TextField {
                    id: speechLanguage
                    Layout.fillWidth: true
                    selectByMouse: true
                    text: "auto"
                    placeholderText: qsTr("auto, en, zh…")
                    Accessible.name: qsTr("Speech language code")
                }
            }
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Transcribe")
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                enabled: recognizer.program.toString() !== "" && recognizer.model.toString() !== ""
            }
            Button { text: qsTr("Cancel"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: dialog.backend.transcribeCaptions(dialog.clipId, program, model, speechLanguage.text)
    }

    contentItem: ColumnLayout {
        spacing: 9
        TabBar {
            id: tabs
            Layout.fillWidth: true
            TabButton { text: qsTr("Timed Text") }
            TabButton { text: qsTr("Appearance"); enabled: dialog.style.active === true }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: tabs.currentIndex === 0
            spacing: 8
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: dialog.panel.assetId
                    ? qsTr("Source: %1. Timecodes are relative to the source file.").arg(dialog.panel.name)
                    : qsTr("Select an unlocked audio clip or a video clip with linked audio.")
            }
            RowLayout {
                Layout.fillWidth: true
                Button {
                    text: qsTr("Import SRT or Timed Words…")
                    enabled: !!dialog.panel.assetId && !(dialog.transcription && dialog.transcription.busy)
                    onClicked: imports.open()
                }
                Button {
                    text: qsTr("Transcribe Locally…")
                    visible: dialog.transcription !== null
                    enabled: !!dialog.panel.assetId && dialog.transcription !== null && !dialog.transcription.busy
                    onClicked: recognizer.open()
                }
                CheckBox {
                    text: qsTr("Show on Clip")
                    enabled: dialog.cues.length > 0 || dialog.panel.enabled === true
                    checked: dialog.panel.enabled === true
                    onToggled: dialog.backend.setCaptionsForClip(dialog.clipId, checked)
                }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: dialog.transcription !== null && dialog.transcription.busy
                ProgressBar {
                    Layout.fillWidth: true
                    from: 0
                    to: 100
                    indeterminate: dialog.transcription !== null && dialog.transcription.progress < 0
                    value: dialog.transcription !== null ? Math.max(0, dialog.transcription.progress) : 0
                    Accessible.name: qsTr("Transcription progress")
                }
                Button {
                    text: qsTr("Cancel Transcription")
                    onClicked: if (dialog.transcription) dialog.transcription.cancel()
                }
            }
            ListView {
                id: list
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: 70
                clip: true
                model: dialog.cues
                currentIndex: -1
                onCurrentIndexChanged: cueText.text = dialog.selectedCue ? dialog.selectedCue.text : ""
                ScrollBar.vertical: ScrollBar {}
                delegate: ItemDelegate {
                    id: entry
                    required property int index
                    required property var modelData
                    objectName: "captionCue_" + index
                    width: ListView.view.width - 7
                    height: 32
                    hoverEnabled: true
                    background: Rectangle {
                        radius: 4
                        color: list.currentIndex === entry.index ? "#353533"
                            : entry.hovered ? "#232322" : "transparent"
                    }
                    contentItem: RowLayout {
                        spacing: 9
                        Label {
                            text: Number(entry.modelData.start).toFixed(3) + "–" + Number(entry.modelData.end).toFixed(3)
                            font.family: "Consolas"
                            font.pixelSize: 11
                        }
                        Label {
                            text: entry.modelData.text || qsTr("Omitted")
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                        }
                    }
                    onClicked: {
                        list.currentIndex = index
                        cueText.forceActiveFocus(Qt.MouseFocusReason)
                    }
                }
                Label {
                    anchors.centerIn: parent
                    visible: list.count === 0 && !!dialog.panel.assetId
                    text: qsTr("No imported timings for this source.")
                }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: dialog.selectedCue !== null
                TextArea {
                    id: cueText
                    objectName: "captionCueEditor"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 52
                    selectByMouse: true
                    selectByKeyboard: true
                    wrapMode: TextEdit.Wrap
                    placeholderText: qsTr("Caption text")
                    Accessible.name: qsTr("Caption text")
                    background: Rectangle {
                        radius: 4
                        color: "#1b1b1b"
                        border.color: cueText.activeFocus ? "#ff5a35" : "#333332"
                    }
                }
                Button {
                    text: qsTr("Save Text")
                    enabled: dialog.selectedCue !== null && dialog.selectedCue.text !== cueText.text
                    onClicked: {
                        dialog.backend.editCaptionCue(dialog.panel.assetId, dialog.selectedCue.start, cueText.text)
                        dialog.reload()
                    }
                }
            }
        }

        ScrollView {
            id: appearance
            visible: tabs.currentIndex === 1
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            contentHeight: fields.implicitHeight
            clip: true
            GridLayout {
                id: fields
                width: appearance.availableWidth
                height: implicitHeight
                columns: 2
                columnSpacing: 15
                rowSpacing: 7
                Label { text: qsTr("Text Size") }
                SpinBox {
                    id: size
                    from: 28
                    to: 140
                    editable: true
                    Accessible.name: qsTr("Text Size")
                    onValueModified: dialog.sizeEdited = true
                }
                Label { text: qsTr("Vertical Position (%)") }
                SpinBox {
                    id: position
                    from: 0
                    to: 100
                    editable: true
                    Accessible.name: qsTr("Vertical Position")
                    onValueModified: dialog.positionEdited = true
                }
                CheckBox { id: hidden; text: qsTr("Hide Captions"); Layout.columnSpan: 2 }
                CheckBox { id: highlight; text: qsTr("Highlight Timed Words"); Layout.columnSpan: 2 }
                CheckBox { id: outline; text: qsTr("Outline"); Layout.columnSpan: 2 }
                Label { text: qsTr("Text Color") }
                ColorButton { id: ink; Accessible.name: qsTr("Text Color") }
                Label { text: qsTr("Highlight Color"); visible: highlight.checked }
                ColorButton { id: accent; Accessible.name: qsTr("Highlight Color"); visible: highlight.checked }
                Label { text: qsTr("Outline Color"); visible: outline.checked }
                ColorButton { id: stroke; Accessible.name: qsTr("Outline Color"); visible: outline.checked }
                Button {
                    text: qsTr("Apply Appearance")
                    Layout.columnSpan: 2
                    onClicked: {
                        const values = {
                            hidden: hidden.checked,
                            highlight: highlight.checked,
                            outline: outline.checked
                        }
                        if (dialog.sizeEdited) values.size = size.value
                        if (dialog.positionEdited) values.y = position.value / 100
                        if (ink.edited) values.textColor = ink.selected
                        if (accent.edited) values.highlightColor = accent.selected
                        if (stroke.edited) values.outlineColor = stroke.selected
                        dialog.backend.editCaptionStyle(values)
                        dialog.reload()
                    }
                }
            }
        }
        Label {
            Layout.fillWidth: true
            text: dialog.transcription !== null && dialog.transcription.busy
                ? dialog.transcription.status : dialog.backend.status
            elide: Text.ElideRight
            opacity: 0.75
        }
    }

    footer: DialogButtonBox {
        Button {
            text: qsTr("Remove Caption Track")
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            enabled: dialog.style.active === true
            onClicked: {
                dialog.backend.removeCaptionTrack()
                tabs.currentIndex = 0
                dialog.reload()
            }
        }
        Button { text: qsTr("Close"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
    }
}
