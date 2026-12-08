pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as NativeDialogs

ColumnLayout {
    id: grade
    required property var backend
    property var original: ({})
    property string look: ""
    property url lutFile: ""
    readonly property var builtins: Array.from(backend.gradeLooks())
    readonly property string externalLook: look === "" || builtins.indexOf(look) >= 0 ? "" : look
    readonly property var choices: [""].concat(builtins, externalLook ? [externalLook] : [])
    spacing: 11

    component Wheel: ColumnLayout {
        id: wheel
        required property string caption
        property real pointX: 0
        property real pointY: 0
        property bool moved: false

        function load(values) {
            pointX = values.x
            pointY = values.y
            moved = false
            level.load(values.level)
        }
        function changes() {
            const result = ({})
            if (moved) {
                result.x = pointX
                result.y = pointY
            }
            if (level.edited)
                result.level = level.number
            return result
        }
        function choose(x, y) {
            const norm = Math.max(1, Math.hypot(x, y))
            pointX = x / norm
            pointY = y / norm
            moved = true
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            text: wheel.caption
        }
        Item {
            id: wheelInput
            Layout.alignment: Qt.AlignHCenter
            implicitWidth: 100
            implicitHeight: 100
            activeFocusOnTab: true
            Accessible.name: qsTr("%1 tint").arg(wheel.caption)
            Accessible.role: Accessible.Dial
            Keys.onLeftPressed: wheel.choose(wheel.pointX - 0.05, wheel.pointY)
            Keys.onRightPressed: wheel.choose(wheel.pointX + 0.05, wheel.pointY)
            Keys.onUpPressed: wheel.choose(wheel.pointX, wheel.pointY - 0.05)
            Keys.onDownPressed: wheel.choose(wheel.pointX, wheel.pointY + 0.05)
            Keys.onPressed: function(event) {
                if (event.key === Qt.Key_Home) {
                    wheel.choose(0, 0)
                    event.accepted = true
                }
            }
            Canvas {
                id: colorWheel
                anchors.fill: parent
                onPaint: {
                    const ctx = getContext("2d")
                    const radius = Math.min(width, height) / 2 - 5
                    ctx.clearRect(0, 0, width, height)
                    const steps = 72
                    for (let i = 0; i < steps; ++i) {
                        const angle = (i - 0.5) * 2 * Math.PI / steps
                        ctx.fillStyle = Qt.hsla(i / steps, 0.72, 0.56, 1)
                        ctx.beginPath()
                        ctx.moveTo(width / 2, height / 2)
                        ctx.arc(width / 2, height / 2, radius, angle,
                                angle + 2 * Math.PI / steps + 0.006, false)
                        ctx.closePath()
                        ctx.fill()
                    }
                    const fade = ctx.createRadialGradient(width / 2, height / 2, 0, width / 2, height / 2, radius)
                    fade.addColorStop(0, "#333333")
                    fade.addColorStop(1, "#00333333")
                    ctx.fillStyle = fade
                    ctx.beginPath()
                    ctx.arc(width / 2, height / 2, radius, 0, 2 * Math.PI)
                    ctx.fill()
                }
            }
            Rectangle {
                x: parent.width / 2 + wheel.pointX * (parent.width / 2 - 5) - width / 2
                y: parent.height / 2 + wheel.pointY * (parent.height / 2 - 5) - height / 2
                width: 11
                height: 11
                radius: 6
                color: "#353535"
                border.color: wheelInput.activeFocus ? "#ff8c65" : "white"
                border.width: 2
            }
            MouseArea {
                anchors.fill: parent
                function move(event) {
                    wheel.choose((event.x - width / 2) / (width / 2 - 5),
                                 (event.y - height / 2) / (height / 2 - 5))
                }
                onPressed: function(event) {
                    wheelInput.forceActiveFocus(Qt.MouseFocusReason)
                    move(event)
                }
                onPositionChanged: function(event) { if (pressed) move(event) }
                onDoubleClicked: wheel.choose(0, 0)
            }
        }
        PropertyNumber {
            id: level
            minimum: -100
            maximum: 100
            decimals: 1
            Accessible.name: qsTr("%1 brightness").arg(wheel.caption)
        }
        Button {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Center")
            Accessible.name: qsTr("Center %1 wheel").arg(wheel.caption)
            onClicked: wheel.choose(0, 0)
        }
    }

    function load(values) {
        original = values
        look = values.look
        lutFile = ""
        bypass.checked = values.off
        reset.checked = false
        intensity.load(values.lookIntensity * 100)
        exposure.load(values.exposure)
        contrast.load(values.contrast)
        saturation.load(values.saturation)
        temperature.load(values.temperature)
        tint.load(values.tint)
        shadows.load(values.shadows)
        midtones.load(values.midtones)
        highlights.load(values.highlights)
    }

    function changes() {
        if (reset.checked)
            return { reset: true }
        const values = ({})
        if (lutFile.toString().length > 0)
            values.lookupFile = lutFile
        else if (look !== original.look)
            values.look = look
        if (bypass.checked !== original.off) values.off = bypass.checked
        if (intensity.edited) values.lookIntensity = intensity.number / 100
        if (exposure.edited) values.exposure = exposure.number
        if (contrast.edited) values.contrast = contrast.number
        if (saturation.edited) values.saturation = saturation.number
        if (temperature.edited) values.temperature = temperature.number
        if (tint.edited) values.tint = tint.number
        const a = shadows.changes()
        const b = midtones.changes()
        const c = highlights.changes()
        if (Object.keys(a).length) values.shadows = a
        if (Object.keys(b).length) values.midtones = b
        if (Object.keys(c).length) values.highlights = c
        return values
    }

    NativeDialogs.FileDialog {
        id: lutPicker
        title: qsTr("Load a .cube LUT")
        nameFilters: [qsTr("3D lookup table (*.cube)")]
        onAccepted: {
            grade.lutFile = selectedFile
            grade.look = decodeURIComponent(selectedFile.toString().split("/").pop())
        }
    }
    RowLayout {
        Layout.fillWidth: true
        CheckBox { id: bypass; text: qsTr("Bypass Color"); enabled: !reset.checked }
        Item { Layout.fillWidth: true }
        CheckBox { id: reset; text: qsTr("Reset Color") }
    }
    GridLayout {
        Layout.fillWidth: true
        columns: 2
        columnSpacing: 14
        enabled: !reset.checked
        Label { text: qsTr("Look") }
        RowLayout {
            Layout.fillWidth: true
            ComboBox {
                id: preset
                Layout.fillWidth: true
                Accessible.name: qsTr("Look")
                model: grade.choices.map(name => name === "" ? qsTr("None") : name.split(/[\\/]/).pop())
                currentIndex: Math.max(0, grade.choices.indexOf(grade.look))
                onActivated: function(index) {
                    grade.look = grade.choices[index]
                    grade.lutFile = ""
                }
            }
            Button { text: qsTr("Load LUT…"); onClicked: lutPicker.open() }
        }
        Label { text: qsTr("Strength (%)"); visible: grade.look !== "" }
        PropertyNumber { id: intensity; maximum: 100; visible: grade.look !== ""; Accessible.name: qsTr("Look strength") }
        Label { text: qsTr("Exposure (stops)") }
        PropertyNumber { id: exposure; minimum: -2; maximum: 2; Accessible.name: qsTr("Exposure") }
        Label { text: qsTr("Contrast") }
        PropertyNumber { id: contrast; minimum: -50; maximum: 50; Accessible.name: qsTr("Contrast") }
        Label { text: qsTr("Saturation") }
        PropertyNumber { id: saturation; minimum: -100; maximum: 100; Accessible.name: qsTr("Saturation") }
        Label { text: qsTr("Temperature") }
        PropertyNumber { id: temperature; minimum: -50; maximum: 50; Accessible.name: qsTr("Temperature") }
        Label { text: qsTr("Tint") }
        PropertyNumber { id: tint; minimum: -50; maximum: 50; Accessible.name: qsTr("Tint") }
    }
    RowLayout {
        Layout.fillWidth: true
        enabled: !reset.checked
        Wheel { id: shadows; caption: qsTr("Shadows"); Layout.fillWidth: true }
        Wheel { id: midtones; caption: qsTr("Midtones"); Layout.fillWidth: true }
        Wheel { id: highlights; caption: qsTr("Highlights"); Layout.fillWidth: true }
    }
}
