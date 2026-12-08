pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as NativeDialogs

Dialog {
    id: form
    required property var backend
    property real centerX: 0.5
    property real centerY: 0.5
    readonly property bool hdr: backend.hdrEnabled
    readonly property int formatCode: Number(format.currentValue ?? 0)
    readonly property bool video: formatCode <= 1
    readonly property bool exportsAudio: formatCode === 2 || (video && audio.checked)
    readonly property bool encoderReady: !video || !hdr || backend.hdrExportAvailable
    readonly property var formats: (hdr ? [{ label: qsTr("HLG HEVC Main10"), code: 1 }]
        : [{ label: qsTr("H.264 MP4"), code: 0 }, { label: qsTr("HEVC MP4"), code: 1 }])
        .concat([{ label: qsTr("WAV Audio"), code: 2 }, { label: qsTr("Final Cut Pro XML"), code: 3 }])
    readonly property var sizes: [0, 2160, 1440, 1080, 720]
    readonly property int outputHeight: {
        const side = sizes[resolution.currentIndex] || 0
        const width = backend.frameWidth
        const height = backend.frameHeight
        return hdr ? 0 : side > 0 && shape.currentIndex === 0 && height > width
                ? Math.round(side * height / width) : side
    }
    readonly property var settings: {
        const result = {
            format: formatCode,
            quality: quality.currentIndex,
            includeAudio: formatCode === 2 || audio.checked,
            rangeOnly: rangeOnly.checked && backend.hasRange,
            shape: hdr ? 0 : shape.currentIndex,
            height: outputHeight,
            centerX: centerX,
            centerY: centerY
        }
        if (exportsAudio && loudness.currentIndex > 0)
            result.loudnessLufs = loudness.currentValue
        return result
    }
    readonly property var framing: backend.frameWidth > 0 && backend.frameHeight > 0
                                    ? backend.exportLayout(settings) : ({})
    readonly property bool adjustable: video && !framing.error &&
                                    (framing.cropWidth < 1 || framing.cropHeight < 1)
    readonly property string suffix: formatCode === 2 ? "wav" : formatCode === 3 ? "fcpxml" : "mp4"

    anchors.centerIn: parent
    modal: true
    width: 430
    height: Math.min(565, parent ? parent.height - 20 : 565)
    padding: 16
    title: qsTr("Export")
    palette.light: "#30302e"
    palette.midlight: "#1c1c1c"

    function shiftFrame(x, y) {
        const halfW = framing.cropWidth / 2
        const halfH = framing.cropHeight / 2
        centerX = Math.max(halfW, Math.min(1 - halfW, x))
        centerY = Math.max(halfH, Math.min(1 - halfH, y))
    }

    onAboutToShow: {
        loudness.currentIndex = 0
        if (!backend.hasRange)
            rangeOnly.checked = false
    }
    onAccepted: file.open()

    contentItem: ScrollView {
        id: scroll
        contentWidth: availableWidth
        contentHeight: exportBody.implicitHeight
        clip: true
        ColumnLayout {
            id: exportBody
            width: scroll.availableWidth
            height: implicitHeight
            spacing: 10
            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 14
                rowSpacing: 6
                Label { text: qsTr("Format") }
                ComboBox {
                    id: format
                    objectName: "exportFormat"
                    Accessible.name: qsTr("Format")
                    Layout.fillWidth: true
                    model: form.formats
                    textRole: "label"
                    valueRole: "code"
                }
                Label { text: qsTr("Quality"); visible: form.video }
                ComboBox {
                    id: quality
                    Accessible.name: qsTr("Quality")
                    Layout.fillWidth: true
                    visible: form.video
                    model: [qsTr("High Quality"), qsTr("Web")]
                }
                Label { text: qsTr("Shape"); visible: form.video && !form.hdr }
                ComboBox {
                    id: shape
                    objectName: "exportShape"
                    Accessible.name: qsTr("Shape")
                    Layout.fillWidth: true
                    visible: form.video && !form.hdr
                    model: [qsTr("Sequence Shape"), qsTr("Vertical 9:16"), qsTr("Square 1:1"), qsTr("Portrait 4:5")]
                    onActivated: {
                        form.centerX = 0.5
                        form.centerY = 0.5
                    }
                }
                Label { text: qsTr("Resolution"); visible: form.video && !form.hdr }
                ComboBox {
                    id: resolution
                    Accessible.name: qsTr("Resolution")
                    Layout.fillWidth: true
                    visible: form.video && !form.hdr
                    model: [qsTr("Source"), "4K", "1440p", "1080p", "720p"]
                }
                Label { text: qsTr("Loudness"); visible: form.exportsAudio }
                ComboBox {
                    id: loudness
                    objectName: "exportLoudness"
                    Accessible.name: qsTr("Loudness")
                    Layout.fillWidth: true
                    visible: form.exportsAudio
                    model: [
                        { label: qsTr("As mixed"), lufs: 0 },
                        { label: qsTr("−14 LUFS · web, YouTube"), lufs: -14 },
                        { label: qsTr("−16 LUFS · podcasts"), lufs: -16 },
                        { label: qsTr("−23 LUFS · broadcast"), lufs: -23 }
                    ]
                    textRole: "label"
                    valueRole: "lufs"
                }
            }
            Label {
                Layout.fillWidth: true
                visible: form.video && form.hdr
                text: form.encoderReady ? qsTr("Main10 support is checked when export starts.")
                                        : qsTr("This build has no HEVC Main10 encoder.")
                wrapMode: Text.Wrap
            }
            Label {
                objectName: "exportDimensions"
                Layout.fillWidth: true
                visible: form.video
                wrapMode: Text.Wrap
                text: form.framing.error || qsTr("%1 × %2 pixels").arg(form.framing.width).arg(form.framing.height)
            }
            RowLayout {
                Layout.fillWidth: true
                CheckBox { id: audio; text: qsTr("Include audio"); checked: true; visible: form.video }
                CheckBox { id: rangeOnly; text: qsTr("In/Out only"); enabled: form.backend.hasRange }
            }
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 163
                visible: form.video
                color: "#090909"
                Image {
                    id: picture
                    anchors.fill: parent
                    source: form.backend.previewSource
                    fillMode: Image.PreserveAspectFit
                    cache: false
                }
                Item {
                    id: guide
                    anchors.centerIn: picture
                    width: picture.paintedWidth
                    height: picture.paintedHeight
                    visible: form.adjustable && picture.status === Image.Ready
                    readonly property real leftEdge: width * (form.framing.left || 0)
                    readonly property real topEdge: height * (form.framing.top || 0)
                    readonly property real cropW: width * (form.framing.cropWidth || 0)
                    readonly property real cropH: height * (form.framing.cropHeight || 0)
                    Rectangle { width: guide.width; height: guide.topEdge; color: "#a0000000" }
                    Rectangle { y: guide.topEdge + guide.cropH; width: guide.width; height: guide.height - y; color: "#a0000000" }
                    Rectangle { y: guide.topEdge; width: guide.leftEdge; height: guide.cropH; color: "#a0000000" }
                    Rectangle { x: guide.leftEdge + guide.cropW; y: guide.topEdge; width: guide.width - x; height: guide.cropH; color: "#a0000000" }
                    Rectangle {
                        x: guide.leftEdge; y: guide.topEdge
                        width: guide.cropW; height: guide.cropH
                        color: "transparent"
                        border.color: "#ffffff"
                        border.width: 1
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                        property real initialX
                        property real initialY
                        property real pointerX
                        property real pointerY
                        onPressed: function(event) {
                            initialX = form.framing.left + form.framing.cropWidth / 2
                            initialY = form.framing.top + form.framing.cropHeight / 2
                            pointerX = event.x
                            pointerY = event.y
                        }
                        onPositionChanged: function(event) {
                            if (pressed)
                                form.shiftFrame(initialX + (event.x - pointerX) / width,
                                                initialY + (event.y - pointerY) / height)
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: form.adjustable
                Label { text: qsTr("Crop center") }
                Slider {
                    Layout.fillWidth: true
                    visible: form.framing.cropWidth < 1
                    from: form.framing.cropWidth / 2 || 0
                    to: 1 - from
                    value: form.centerX
                    Accessible.name: qsTr("Horizontal crop center")
                    onMoved: form.shiftFrame(value, form.centerY)
                }
                Slider {
                    Layout.fillWidth: true
                    visible: form.framing.cropHeight < 1
                    from: form.framing.cropHeight / 2 || 0
                    to: 1 - from
                    value: form.centerY
                    Accessible.name: qsTr("Vertical crop center")
                    onMoved: form.shiftFrame(form.centerX, value)
                }
                Button {
                    text: qsTr("Center")
                    onClicked: form.shiftFrame(0.5, 0.5)
                }
            }
        }
    }

    footer: DialogButtonBox {
        Button {
            text: qsTr("Cancel")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
        Button {
            text: qsTr("Choose Location…")
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            enabled: form.encoderReady && (!form.video || !form.framing.error)
        }
    }

    NativeDialogs.FileDialog {
        id: file
        title: qsTr("Export to File")
        fileMode: NativeDialogs.FileDialog.SaveFile
        defaultSuffix: form.suffix
        nameFilters: [form.suffix === "wav" ? qsTr("WAV audio (*.wav)")
                    : form.suffix === "fcpxml" ? qsTr("Final Cut Pro XML (*.fcpxml)") : qsTr("MP4 video (*.mp4)")]
        onAccepted: form.backend.exportWithSettings(selectedFile, form.settings)
    }
}
