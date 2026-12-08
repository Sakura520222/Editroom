pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: sequence
    required property var backend
    property var selectedMedia: null
    property bool invalid: false
    property real loadedRate: 30
    anchors.centerIn: parent
    modal: true
    width: 388
    padding: 15
    title: qsTr("Sequence Settings")

    onAboutToShow: {
        widthInput.load(backend.frameWidth)
        heightInput.load(backend.frameHeight)
        loadedRate = backend.fps
        fpsInput.load(loadedRate)
        hdr.checked = backend.hdrEnabled
        invalid = false
    }

    contentItem: ColumnLayout {
        spacing: 9
        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 14
            Label { text: qsTr("Width") }
            PropertyNumber { id: widthInput; minimum: 2; maximum: 8192; decimals: 0; Accessible.name: qsTr("Sequence width") }
            Label { text: qsTr("Height") }
            PropertyNumber { id: heightInput; minimum: 2; maximum: 8192; decimals: 0; Accessible.name: qsTr("Sequence height") }
            Label { text: qsTr("Frame rate") }
            PropertyNumber { id: fpsInput; minimum: 1; maximum: 1000; decimals: 6; Accessible.name: qsTr("Sequence frame rate") }
        }
        Button {
            text: qsTr("Match Selected Video")
            enabled: sequence.selectedMedia !== null && sequence.selectedMedia.kind === "video" && sequence.selectedMedia.fps > 0
            onClicked: {
                widthInput.load(sequence.selectedMedia.width)
                heightInput.load(sequence.selectedMedia.height)
                sequence.loadedRate = sequence.selectedMedia.fps
                fpsInput.load(sequence.loadedRate)
            }
        }
        CheckBox { id: hdr; text: qsTr("HLG HDR") }
        Label {
            Layout.fillWidth: true
            visible: hdr.checked
            text: qsTr("Use 10-bit BT.2020 HLG sources at the sequence size for full-frame cuts.")
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            visible: sequence.invalid
            text: sequence.backend.status
            wrapMode: Text.Wrap
        }
    }
    footer: DialogButtonBox {
        Button { text: qsTr("Cancel"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        Button {
            text: qsTr("Apply")
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: {
                const rate = fpsInput.edited ? fpsInput.number : sequence.loadedRate
                if (sequence.backend.setSequenceProfile(widthInput.number, heightInput.number, rate, hdr.checked))
                    sequence.accept()
                else
                    sequence.invalid = true
            }
        }
    }
}
