pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import QtQuick.Dialogs as NativeDialogs

ColumnLayout {
    id: fields
    spacing: 8

    property color shadowColor: "#000000"
    property bool colorEdited: false
    property bool loaded: false

    function load(values) {
        loaded = true
        const m = values?.mask ?? {}
        const k = values?.chroma ?? {}
        const s = values?.shadow ?? {}
        maskOn.load(m.enabled)
        outside.load(m.outside)
        maskX.load((m.x ?? 0.5) * 100)
        maskY.load((m.y ?? 0.5) * 100)
        maskWidth.load((m.width ?? 0.6) * 100)
        maskHeight.load((m.height ?? 0.6) * 100)
        rotationField.load(m.rotation ?? 0)
        maskFeather.load(m.feather ?? 0)
        corners.load(m.corners ?? 0)
        maskShadow.load(m.shadow ?? 0)
        chromaOn.load(k.enabled)
        screen.currentIndex = k.blue ? 1 : 0
        screen.edited = false
        threshold.load(k.threshold ?? 40)
        chromaFeather.load(k.feather ?? 10)
        shadowOn.load(s.enabled)
        shadowColor = s.color ?? "#000000"
        colorEdited = false
        opacityField.load((s.opacity ?? 0.6) * 100)
        blur.load(s.blur ?? 14)
        distance.load(s.distance ?? 5)
    }

    function setNumber(result, name, field, divisor = 1) {
        if (field.edited)
            result[name] = field.number / divisor
    }

    function changes() {
        const result = {}
        const m = {}
        if (maskOn.edited)
            m.enabled = maskOn.checked
        if (outside.edited)
            m.outside = outside.checked
        setNumber(m, "x", maskX, 100)
        setNumber(m, "y", maskY, 100)
        setNumber(m, "width", maskWidth, 100)
        setNumber(m, "height", maskHeight, 100)
        setNumber(m, "rotation", rotationField)
        setNumber(m, "feather", maskFeather)
        setNumber(m, "corners", corners)
        setNumber(m, "shadow", maskShadow)
        if (Object.keys(m).length)
            result.mask = m

        const k = {}
        if (chromaOn.edited)
            k.enabled = chromaOn.checked
        if (screen.edited)
            k.blue = screen.currentIndex === 1
        setNumber(k, "threshold", threshold)
        setNumber(k, "feather", chromaFeather)
        if (Object.keys(k).length)
            result.chroma = k

        const s = {}
        if (shadowOn.edited)
            s.enabled = shadowOn.checked
        if (colorEdited)
            s.color = shadowColor
        setNumber(s, "opacity", opacityField, 100)
        setNumber(s, "blur", blur)
        setNumber(s, "distance", distance)
        if (Object.keys(s).length)
            result.shadow = s
        return result
    }

    component EffectToggle: CheckBox {
        property bool edited: false

        function load(value) {
            checked = Boolean(value)
            edited = false
        }

        onToggled: edited = true
    }

    EffectToggle {
        id: maskOn
        text: qsTr("Mask")
    }
    GridLayout {
        Layout.fillWidth: true
        visible: maskOn.checked
        columns: 4
        columnSpacing: 8
        rowSpacing: 4

        Label { text: qsTr("Center X (%)") }
        PropertyNumber { id: maskX; minimum: -100; maximum: 200; decimals: 1 }
        Label { text: qsTr("Center Y (%)") }
        PropertyNumber { id: maskY; minimum: -100; maximum: 200; decimals: 1 }
        Label { text: qsTr("Width (%)") }
        PropertyNumber { id: maskWidth; minimum: 2; maximum: 200; decimals: 1 }
        Label { text: qsTr("Height (%)") }
        PropertyNumber { id: maskHeight; minimum: 2; maximum: 200; decimals: 1 }
        Label { text: qsTr("Rotation (°)") }
        PropertyNumber { id: rotationField; minimum: -360; maximum: 360; decimals: 1 }
        Label { text: qsTr("Feather") }
        PropertyNumber { id: maskFeather; maximum: 200; decimals: 1 }
        Label { text: qsTr("Corners (%)") }
        PropertyNumber { id: corners; maximum: 100; decimals: 1 }
        Label { text: qsTr("Mask shadow (%)") }
        PropertyNumber { id: maskShadow; maximum: 100; decimals: 1 }
        EffectToggle {
            id: outside
            Layout.columnSpan: 4
            text: qsTr("Keep outside")
        }
    }

    EffectToggle {
        id: chromaOn
        text: qsTr("Chroma Key")
    }
    GridLayout {
        Layout.fillWidth: true
        visible: chromaOn.checked
        columns: 4
        columnSpacing: 8
        rowSpacing: 4

        Label { text: qsTr("Screen") }
        ComboBox {
            id: screen
            Layout.columnSpan: 3
            Layout.fillWidth: true
            property bool edited: false
            model: [qsTr("Green"), qsTr("Blue")]
            onActivated: edited = true
        }
        Label { text: qsTr("Amount (%)") }
        PropertyNumber { id: threshold; maximum: 100; decimals: 1 }
        Label { text: qsTr("Feather (%)") }
        PropertyNumber { id: chromaFeather; maximum: 100; decimals: 1 }
    }

    EffectToggle {
        id: shadowOn
        text: qsTr("Drop Shadow")
    }
    GridLayout {
        Layout.fillWidth: true
        visible: shadowOn.checked
        columns: 4
        columnSpacing: 8
        rowSpacing: 4

        Label { text: qsTr("Color") }
        Button {
            id: colorButton
            Layout.fillWidth: true
            implicitHeight: 30
            Accessible.name: qsTr("Choose shadow color")
            contentItem: Rectangle {
                color: fields.shadowColor
                radius: 3
                border.color: colorButton.palette.mid
            }
            onClicked: {
                shadowPicker.selectedColor = fields.shadowColor
                shadowPicker.open()
            }
        }
        Label { text: qsTr("Opacity (%)") }
        PropertyNumber { id: opacityField; maximum: 100; decimals: 1 }
        Label { text: qsTr("Blur") }
        PropertyNumber { id: blur; maximum: 60; decimals: 1 }
        Label { text: qsTr("Distance") }
        PropertyNumber { id: distance; maximum: 60; decimals: 1 }
    }

    NativeDialogs.ColorDialog {
        id: shadowPicker
        title: qsTr("Shadow Color")
        onAccepted: {
            fields.shadowColor = selectedColor
            fields.colorEdited = true
        }
    }

    Component.onCompleted: if (!loaded) load({})
}
