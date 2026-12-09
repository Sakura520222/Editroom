pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import QtQuick.Dialogs as NativeDialogs

Dialog {
    id: form
    required property var backend
    property string clipId: ""
    property var initial: ({})
    property bool rejectedSettings: false
    readonly property bool hasStyle: initial.title === true || initial.solid === true
    readonly property bool hasTransform: initial.transform !== undefined
    readonly property bool hasColor: initial.grade !== undefined
    readonly property bool hasEffects: initial.effects !== undefined
    readonly property var pages: [{ key: "timing", label: qsTr("Timing") }]
        .concat(hasStyle ? [{ key: "style", label: qsTr("Style") }] : [],
                hasTransform ? [{ key: "transform", label: qsTr("Transform") }] : [],
                hasColor ? [{ key: "color", label: qsTr("Color") }] : [],
                hasEffects ? [{ key: "effects", label: qsTr("Effects") }] : [])
    readonly property string page: pages[tab.currentIndex]?.key || "timing"
    readonly property bool showStyle: page === "style"
    readonly property bool showTransform: page === "transform"
    readonly property bool canRetime: initial.retimeable === true
    readonly property bool audio: initial.audio === true
    readonly property var fadeCurves: [qsTr("Linear"), qsTr("Ease In"), qsTr("Ease Out"), qsTr("Smooth")]

    parent: Overlay.overlay
    anchors.centerIn: parent
    modal: true
    width: 420
    height: Math.min(565, parent ? parent.height - 20 : 565)
    padding: 15
    title: qsTr("Clip Properties")
    onPageChanged: if (scroller.contentItem) scroller.contentItem.contentY = 0
    onOpened: scroller.contentItem.contentY = 0

    component Swatch: Button {
        id: swatch
        property color value: "white"
        property bool edited: false
        Layout.fillWidth: true
        Accessible.name: text
        onClicked: {
            picker.target = swatch
            picker.selectedColor = value
            picker.open()
        }
        contentItem: Label {
            text: swatch.value.toString()
            horizontalAlignment: Text.AlignHCenter
            color: (swatch.value.r * 0.299 + swatch.value.g * 0.587 + swatch.value.b * 0.114) > 0.55 ? "#141414" : "white"
        }
        background: Rectangle { color: swatch.value; radius: 3; border.color: "#888888"; border.width: 1 }
        function load(color) {
            value = color || "white"
            edited = false
        }
    }

    component MotionEditor: ColumnLayout {
        id: motion
        required property string heading
        property bool zoom: false
        property var original: ({ mode: 0, from: 0, smooth: true })
        property int lastMode: 0
        readonly property bool animated: mode.currentIndex > 0
        readonly property bool easingIn: mode.currentIndex === 1 || mode.currentIndex === 2
        readonly property bool easingOut: mode.currentIndex === 2 || mode.currentIndex === 3

        function loadPoints(values) {
            first.load(values.p1)
            second.load(values.p2)
            third.load(values.p3)
            fourth.load(values.p4)
        }
        function load(values) {
            original = values
            mode.currentIndex = values.mode
            lastMode = values.mode
            origin.load((values.mode === 0 && zoom ? 1 : values.from) * 100)
            smooth.checked = values.mode === 0 || values.smooth
            loadPoints(values)
        }
        function changes() {
            const result = ({})
            if (mode.currentIndex !== original.mode) {
                result.mode = mode.currentIndex
                if (animated)
                    result.from = origin.number / 100
            }
            if (animated) {
                if (origin.edited) result.from = origin.number / 100
                if (smooth.checked !== original.smooth) result.smooth = smooth.checked
                if (easingIn && first.edited) result.p1 = first.number
                if (easingIn && second.edited) result.p2 = second.number
                if (easingOut && third.edited) result.p3 = third.number
                if (easingOut && fourth.edited) result.p4 = fourth.number
            }
            return result
        }

        GridLayout {
            Layout.fillWidth: true
            columnSpacing: 14
            columns: 2
            Label { text: motion.heading }
            ComboBox {
                id: mode
                Layout.fillWidth: true
                Accessible.name: motion.heading
                model: [qsTr("Static"), qsTr("Ease In"), qsTr("Ease In and Out"), qsTr("Ease Out")]
                onActivated: function(index) {
                    if (index === motion.lastMode)
                        return
                    motion.lastMode = index
                    if (index === motion.original.mode) {
                        motion.load(motion.original)
                        return
                    }
                    const from = origin.edited ? origin.number / 100 : (motion.zoom ? 1 : 0)
                    motion.loadPoints(form.backend.motionPreset(index, from, form.initial.duration))
                    if (!origin.edited)
                        origin.load(from * 100)
                }
            }
            Label { text: qsTr("Other value (%)"); visible: motion.animated }
            PropertyNumber {
                id: origin
                minimum: motion.zoom ? 5 : -1000
                maximum: 1000
                visible: motion.animated
                Accessible.name: qsTr("%1 other value").arg(motion.heading)
            }
            Label { text: qsTr("Ease in start (s)"); visible: motion.easingIn }
            PropertyNumber { id: first; visible: motion.easingIn; Accessible.name: qsTr("%1 ease in start").arg(motion.heading) }
            Label { text: qsTr("Ease in end (s)"); visible: motion.easingIn }
            PropertyNumber { id: second; visible: motion.easingIn; Accessible.name: qsTr("%1 ease in end").arg(motion.heading) }
            Label { text: qsTr("Ease out start (s)"); visible: motion.easingOut }
            PropertyNumber { id: third; visible: motion.easingOut; Accessible.name: qsTr("%1 ease out start").arg(motion.heading) }
            Label { text: qsTr("Ease out end (s)"); visible: motion.easingOut }
            PropertyNumber { id: fourth; visible: motion.easingOut; Accessible.name: qsTr("%1 ease out end").arg(motion.heading) }
            CheckBox { id: smooth; text: qsTr("Smooth"); Layout.columnSpan: 2; visible: motion.animated }
        }
    }

    NativeDialogs.ColorDialog {
        id: picker
        property var target: null
        options: NativeDialogs.ColorDialog.ShowAlphaChannel
        onAccepted: if (target) {
            target.value = selectedColor
            target.edited = true
        }
    }

    function openFor(id) {
        clipId = id
        initial = backend.clipProperties(id)
        if (!initial.ramp || initial.locked)
            return
        const curve = initial.ramp
        const style = initial.style || ({})
        tab.currentIndex = 0
        fadeIn.load(initial.fadeIn)
        fadeOut.load(initial.fadeOut)
        fadeInCurve.currentIndex = initial.fadeInCurve
        fadeOutCurve.currentIndex = initial.fadeOutCurve
        speed.load(initial.speed * 100)
        ramp.checked = curve.enabled
        startSpeed.load(curve.startSpeed * 100)
        endSpeed.load(curve.endSpeed * 100)
        inStart.load(curve.points[0] * 100)
        inEnd.load(curve.points[1] * 100)
        outStart.load(curve.points[2] * 100)
        outEnd.load(curve.points[3] * 100)
        gain.load(initial.gainDb)
        transition.currentIndex = initial.transition
        transitionDuration.load(initial.transitionDuration || 0.5)
        content.text = style.text || ""
        fontName.text = style.font || ""
        bold.checked = style.bold === true
        colorField.load(style.color)
        size.load(style.size)
        xPos.load(Number(style.x || 0) * 100)
        yPos.load(Number(style.y || 0) * 100)
        outline.checked = style.outline === true
        outlineColor.load(style.outlineColor)
        outlineWidth.load(style.outlineWidth)
        shadow.checked = style.shadow === true
        shadowColor.load(style.shadowColor)
        shadowOpacity.load(Number(style.shadowOpacity || 0) * 100)
        shadowBlur.load(style.shadowBlur)
        shadowDistance.load(style.shadowDistance)
        resetTransform.checked = false
        if (hasTransform) {
            const view = initial.transform
            scaleField.load(view.scale * 100)
            horizontal.load(view.x * 100)
            vertical.load(view.y * 100)
            zoom.load(view.zoom)
            moveX.load(view.motionX)
            moveY.load(view.motionY)
        }
        if (hasColor)
            colorSettings.load(initial.grade)
        if (hasEffects)
            effectsSettings.load(initial.effects)
        rejectedSettings = false
        open()
    }

    function apply() {
        const values = ({})
        function number(target, key, field, scale) {
            if (field.edited)
                target[key] = field.number / (scale || 1)
        }
        number(values, "fadeIn", fadeIn)
        number(values, "fadeOut", fadeOut)
        if (fadeInCurve.currentIndex !== initial.fadeInCurve)
            values.fadeInCurve = fadeInCurve.currentIndex
        if (fadeOutCurve.currentIndex !== initial.fadeOutCurve)
            values.fadeOutCurve = fadeOutCurve.currentIndex
        if (canRetime) {
            number(values, "speed", speed, 100)
            if (ramp.checked !== initial.ramp.enabled ||
                (ramp.checked && (startSpeed.edited || endSpeed.edited ||
                 inStart.edited || inEnd.edited || outStart.edited || outEnd.edited))) {
                const original = initial.ramp
                function fieldValue(field, saved) { return field.edited ? field.number / 100 : saved }
                values.ramp = {
                    enabled: ramp.checked,
                    startSpeed: fieldValue(startSpeed, original.startSpeed),
                    endSpeed: fieldValue(endSpeed, original.endSpeed),
                    points: [fieldValue(inStart, original.points[0]), fieldValue(inEnd, original.points[1]),
                             fieldValue(outStart, original.points[2]), fieldValue(outEnd, original.points[3])]
                }
            }
        }
        if (audio)
            number(values, "gainDb", gain)
        if (!audio && (transition.currentIndex !== initial.transition || transitionDuration.edited)) {
            values.transition = transition.currentIndex
            values.transitionDuration = transitionDuration.number
        }
        if (hasStyle) {
            const style = ({})
            const previous = initial.style
            if (colorField.edited)
                style.color = colorField.value
            if (initial.title) {
                if (content.text !== previous.text) style.text = content.text
                if (fontName.text !== previous.font) style.font = fontName.text
                if (bold.checked !== previous.bold) style.bold = bold.checked
                if (outline.checked !== previous.outline) style.outline = outline.checked
                if (shadow.checked !== previous.shadow) style.shadow = shadow.checked
                if (outlineColor.edited) style.outlineColor = outlineColor.value
                if (shadowColor.edited) style.shadowColor = shadowColor.value
                number(style, "size", size)
                number(style, "x", xPos, 100)
                number(style, "y", yPos, 100)
                number(style, "outlineWidth", outlineWidth)
                number(style, "shadowOpacity", shadowOpacity, 100)
                number(style, "shadowBlur", shadowBlur)
                number(style, "shadowDistance", shadowDistance)
            }
            values.style = style
        }
        if (hasTransform) {
            const transform = ({})
            if (resetTransform.checked) {
                transform.reset = true
            } else {
                number(transform, "scale", scaleField, 100)
                number(transform, "x", horizontal, 100)
                number(transform, "y", vertical, 100)
                const zoomMotion = zoom.changes()
                const xMotion = moveX.changes()
                const yMotion = moveY.changes()
                if (Object.keys(zoomMotion).length) transform.zoom = zoomMotion
                if (Object.keys(xMotion).length) transform.motionX = xMotion
                if (Object.keys(yMotion).length) transform.motionY = yMotion
            }
            values.transform = transform
        }
        if (hasColor)
            values.grade = colorSettings.changes()
        if (hasEffects)
            values.effects = effectsSettings.changes()
        if (backend.applyClipProperties(clipId, values))
            accept()
        else
            rejectedSettings = true
    }

    contentItem: ColumnLayout {
        spacing: 8
        TabBar {
            id: tab
            objectName: "clipPropertiesTabs"
            Layout.fillWidth: true
            visible: form.pages.length > 1
            Repeater {
                model: form.pages
                TabButton {
                    required property var modelData
                    text: modelData.label
                }
            }
        }
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: form.palette.mid
        }
        ScrollView {
            id: scroller
            objectName: "clipPropertiesScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            contentHeight: fields.implicitHeight
            rightPadding: 16
            topPadding: 6
            bottomPadding: 10
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            ScrollBar.vertical.policy: contentHeight > availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            ScrollBar.vertical.interactive: true
            ScrollBar.vertical.objectName: "clipPropertiesScrollBar"
            Flickable {
                id: viewport
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                contentWidth: width
                contentHeight: fields.implicitHeight
                GridLayout {
                    id: fields
                    width: viewport.width
                    height: implicitHeight
                    columns: 2
                    columnSpacing: 14
                    rowSpacing: 8
                Label { text: qsTr("Fade in (s)"); visible: tab.currentIndex === 0 }
                PropertyNumber { id: fadeIn; Accessible.name: qsTr("Fade in seconds"); visible: tab.currentIndex === 0 }
                Label { text: qsTr("In curve"); visible: tab.currentIndex === 0 }
                ComboBox { id: fadeInCurve; Layout.fillWidth: true; model: form.fadeCurves; visible: tab.currentIndex === 0; Accessible.name: qsTr("In curve") }
                Label { text: qsTr("Fade out (s)"); visible: tab.currentIndex === 0 }
                PropertyNumber { id: fadeOut; Accessible.name: qsTr("Fade out seconds"); visible: tab.currentIndex === 0 }
                Label { text: qsTr("Out curve"); visible: tab.currentIndex === 0 }
                ComboBox { id: fadeOutCurve; Layout.fillWidth: true; model: form.fadeCurves; visible: tab.currentIndex === 0; Accessible.name: qsTr("Out curve") }
                Label { text: qsTr("Gain (dB)"); visible: tab.currentIndex === 0 && form.audio }
                PropertyNumber { id: gain; minimum: -60; maximum: 12; Accessible.name: qsTr("Clip gain"); visible: tab.currentIndex === 0 && form.audio }
                Label { text: qsTr("Incoming transition"); visible: tab.currentIndex === 0 && !form.audio }
                ComboBox {
                    id: transition
                    Layout.fillWidth: true
                    visible: tab.currentIndex === 0 && !form.audio
                    Accessible.name: qsTr("Incoming transition")
                    model: [qsTr("None"), qsTr("Dissolve"), qsTr("Dip to Black"), qsTr("Wipe")]
                }
                Label { text: qsTr("Transition (s)"); visible: transition.visible && transition.currentIndex > 0 }
                PropertyNumber { id: transitionDuration; minimum: 0.001; Accessible.name: qsTr("Transition duration"); visible: transition.visible && transition.currentIndex > 0 }
                Label { text: qsTr("Speed (%)"); visible: tab.currentIndex === 0 && form.canRetime }
                PropertyNumber { id: speed; minimum: 5; Accessible.name: qsTr("Speed"); visible: tab.currentIndex === 0 && form.canRetime }
                CheckBox {
                    id: ramp
                    Layout.columnSpan: 2
                    text: qsTr("Speed curve")
                    visible: tab.currentIndex === 0 && form.canRetime
                }
                Label { text: qsTr("Start speed (%)"); visible: ramp.visible && ramp.checked }
                PropertyNumber { id: startSpeed; minimum: 5; Accessible.name: qsTr("Start speed"); visible: ramp.visible && ramp.checked }
                Label { text: qsTr("End speed (%)"); visible: ramp.visible && ramp.checked }
                PropertyNumber { id: endSpeed; minimum: 5; Accessible.name: qsTr("End speed"); visible: ramp.visible && ramp.checked }
                Label { text: qsTr("Ease in from (%)"); visible: ramp.visible && ramp.checked }
                PropertyNumber { id: inStart; maximum: 100; Accessible.name: qsTr("Ease in from"); visible: ramp.visible && ramp.checked }
                Label { text: qsTr("Ease in to (%)"); visible: ramp.visible && ramp.checked }
                PropertyNumber { id: inEnd; maximum: 100; Accessible.name: qsTr("Ease in to"); visible: ramp.visible && ramp.checked }
                Label { text: qsTr("Ease out from (%)"); visible: ramp.visible && ramp.checked }
                PropertyNumber { id: outStart; maximum: 100; Accessible.name: qsTr("Ease out from"); visible: ramp.visible && ramp.checked }
                Label { text: qsTr("Ease out to (%)"); visible: ramp.visible && ramp.checked }
                PropertyNumber { id: outEnd; maximum: 100; Accessible.name: qsTr("Ease out to"); visible: ramp.visible && ramp.checked }

                Label { text: qsTr("Title"); visible: form.showStyle && form.initial.title === true }
                TextArea { id: content; Layout.fillWidth: true; wrapMode: TextEdit.Wrap; Accessible.name: qsTr("Title"); visible: form.showStyle && form.initial.title === true }
                Label { text: qsTr("Font family"); visible: content.visible }
                TextField { id: fontName; Layout.fillWidth: true; Accessible.name: qsTr("Font family"); visible: content.visible }
                CheckBox { id: bold; Layout.columnSpan: 2; text: qsTr("Bold"); visible: content.visible }
                Label { text: qsTr("Size"); visible: content.visible }
                PropertyNumber { id: size; minimum: 1; maximum: 500; Accessible.name: qsTr("Title size"); visible: content.visible }
                Label { text: qsTr("Color"); visible: form.showStyle }
                Swatch { id: colorField; text: qsTr("Clip color"); visible: form.showStyle }
                Label { text: qsTr("Position X (%)"); visible: content.visible }
                PropertyNumber { id: xPos; maximum: 100; Accessible.name: qsTr("Title horizontal position"); visible: content.visible }
                Label { text: qsTr("Position Y (%)"); visible: content.visible }
                PropertyNumber { id: yPos; maximum: 100; Accessible.name: qsTr("Title vertical position"); visible: content.visible }
                CheckBox { id: outline; Layout.columnSpan: 2; text: qsTr("Outline"); visible: content.visible }
                Label { text: qsTr("Outline color"); visible: outline.visible && outline.checked }
                Swatch { id: outlineColor; text: qsTr("Outline color"); visible: outline.visible && outline.checked }
                Label { text: qsTr("Outline width"); visible: outline.visible && outline.checked }
                PropertyNumber { id: outlineWidth; Accessible.name: qsTr("Outline width"); visible: outline.visible && outline.checked }
                CheckBox { id: shadow; Layout.columnSpan: 2; text: qsTr("Shadow"); visible: content.visible }
                Label { text: qsTr("Shadow color"); visible: shadow.visible && shadow.checked }
                Swatch { id: shadowColor; text: qsTr("Shadow color"); visible: shadow.visible && shadow.checked }
                Label { text: qsTr("Shadow opacity (%)"); visible: shadow.visible && shadow.checked }
                PropertyNumber { id: shadowOpacity; maximum: 100; Accessible.name: qsTr("Shadow opacity"); visible: shadow.visible && shadow.checked }
                Label { text: qsTr("Shadow blur"); visible: shadow.visible && shadow.checked }
                PropertyNumber { id: shadowBlur; Accessible.name: qsTr("Shadow blur"); visible: shadow.visible && shadow.checked }
                Label { text: qsTr("Shadow distance"); visible: shadow.visible && shadow.checked }
                PropertyNumber { id: shadowDistance; Accessible.name: qsTr("Shadow distance"); visible: shadow.visible && shadow.checked }

                Label { text: qsTr("Scale (%)"); visible: form.showTransform }
                PropertyNumber {
                    id: scaleField
                    minimum: 5
                    maximum: 1000
                    visible: form.showTransform
                    enabled: !resetTransform.checked
                    Accessible.name: qsTr("Scale")
                }
                Label { text: qsTr("Horizontal (%)"); visible: form.showTransform }
                PropertyNumber {
                    id: horizontal
                    minimum: -1000
                    maximum: 1000
                    visible: form.showTransform
                    enabled: !resetTransform.checked
                    Accessible.name: qsTr("Horizontal offset")
                }
                Label { text: qsTr("Vertical (%)"); visible: form.showTransform }
                PropertyNumber {
                    id: vertical
                    minimum: -1000
                    maximum: 1000
                    visible: form.showTransform
                    enabled: !resetTransform.checked
                    Accessible.name: qsTr("Vertical offset")
                }
                MotionEditor {
                    id: zoom
                    heading: qsTr("Zoom Motion")
                    zoom: true
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    visible: form.showTransform
                    enabled: !resetTransform.checked
                }
                MotionEditor {
                    id: moveX
                    heading: qsTr("Horizontal Motion")
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    visible: form.showTransform
                    enabled: !resetTransform.checked
                }
                MotionEditor {
                    id: moveY
                    heading: qsTr("Vertical Motion")
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    visible: form.showTransform
                    enabled: !resetTransform.checked
                }
                CheckBox {
                    id: resetTransform
                    Layout.columnSpan: 2
                    visible: form.showTransform
                    text: qsTr("Reset Transform")
                }
                ColorFields {
                    id: colorSettings
                    backend: form.backend
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    visible: form.page === "color"
                }
                EffectsFields {
                    id: effectsSettings
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    visible: form.page === "effects"
                }
                }
            }
        }
        Rectangle {
            objectName: "clipPropertiesScrollEdge"
            Layout.fillWidth: true
            implicitHeight: 1
            visible: scrollHint.visible
            color: form.palette.mid
        }
        Label {
            id: scrollHint
            objectName: "clipPropertiesScrollHint"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            font.pixelSize: 11
            color: form.palette.placeholderText
            visible: viewport.contentHeight > viewport.height + 1
            text: viewport.atYEnd ? qsTr("Scroll up for more options ↑")
                : viewport.atYBeginning ? qsTr("Scroll down for more options ↓")
                : qsTr("More options above and below ↕")
        }
        Label {
            Layout.fillWidth: true
            visible: form.rejectedSettings
            wrapMode: Text.Wrap
            text: form.backend.status
            color: "#ffa16b"
        }
    }

    footer: DialogButtonBox {
        topPadding: 12
        background: Rectangle {
            color: form.palette.window
            Rectangle { width: parent.width; height: 1; color: form.palette.mid }
        }
        Button { text: qsTr("Cancel"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        Button {
            text: qsTr("Apply")
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: form.apply()
        }
    }
}
