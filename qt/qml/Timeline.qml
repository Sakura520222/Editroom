pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: timeline
    objectName: "timeline"
    required property var theme
    required property var backend
    property bool allowSkimming: false
    property var skimBackend: null
    readonly property bool skimmingAllowed: allowSkimming && backend.skimming && !backend.playing
                                            && !backend.importing && backend.duration > 0
    readonly property int rowHeight: height < 208 ? 34 : 43
    readonly property int rulerHeight: 27
    readonly property int headerWidth: 106
    readonly property real playhead: backend.time
    readonly property var captions: backend.captionTimeline
    readonly property int captionRows: captions.length > 0 ? 1 : 0
    readonly property rect clipViewport: Qt.rect(scroll.contentX, scroll.contentY, scroll.width, scroll.height)
    property real pixelsPerSecond: 80
    property string targetTrackId: ""
    property string draggedTrackId: ""

    function zoom(factor) {
        const offset = playhead * pixelsPerSecond - scroll.contentX
        pixelsPerSecond = Math.min(1200, Math.max(0.025, pixelsPerSecond * factor))
        scroll.contentX = Math.max(0, Math.min(scroll.contentWidth - scroll.width,
                                               playhead * pixelsPerSecond - offset))
    }

    function fit() {
        pixelsPerSecond = Math.max(0.025, Math.min(160, (scroll.width - 20) / Math.max(backend.duration, 5)))
        scroll.contentX = 0
    }

    function viewportState() {
        return { zoom: pixelsPerSecond, horizontal: scroll.contentX,
                 vertical: scroll.contentY, trackId: targetTrackId }
    }

    function restoreViewport(state) {
        if (!state) {
            targetTrackId = ""
            scroll.contentY = 0
            fit()
            return
        }
        pixelsPerSecond = state.zoom
        scroll.contentX = Math.max(0, Math.min(scroll.contentWidth - scroll.width, state.horizontal))
        scroll.contentY = Math.max(0, Math.min(scroll.contentHeight - scroll.height, state.vertical))
        targetTrackId = state.trackId
    }

    function snapped(value) {
        return Math.max(0, Math.round(value * backend.fps) / backend.fps)
    }

    function rulerTime(px) {
        return Math.min(backend.duration, snapped((px + scroll.contentX) / pixelsPerSecond))
    }

    function finishHoveredPreview() {
        const previous = skimBackend
        skimBackend = null
        if (previous)
            previous.finishSkim()
    }

    onBackendChanged: finishHoveredPreview()

    onPlayheadChanged: {
        if (!backend.playing || scroll.width <= 0)
            return
        const px = playhead * pixelsPerSecond
        if (px >= scroll.contentX + scroll.width - 28 || px < scroll.contentX)
            scroll.contentX = Math.max(0, Math.min(scroll.contentWidth - scroll.width, px - scroll.width * 0.3))
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0
        Rectangle {
            Layout.preferredWidth: timeline.headerWidth
            Layout.fillHeight: true
            color: timeline.theme.panel
            Label {
                x: 10
                height: timeline.rulerHeight
                verticalAlignment: Text.AlignVCenter
                text: qsTr("Tracks")
                font.pixelSize: 12
                font.weight: Font.DemiBold
                color: timeline.theme.muted
            }
            Item {
                anchors { fill: parent; topMargin: timeline.rulerHeight }
                clip: true
                Column {
                    y: -scroll.contentY
                    width: parent.width
                    Label {
                        visible: timeline.captionRows > 0
                        width: parent.width
                        height: visible ? timeline.rowHeight : 0
                        leftPadding: 10
                        text: qsTr("Captions")
                        color: timeline.theme.ink
                        verticalAlignment: Text.AlignVCenter
                        font.pixelSize: 12
                    }
                    Repeater {
                        model: timeline.backend.tracks
                        delegate: ItemDelegate {
                            id: trackHeader
                            required property var modelData
                            width: parent.width
                            height: timeline.rowHeight
                            hoverEnabled: true
                            Accessible.name: modelData.label
                            background: Rectangle {
                                color: timeline.targetTrackId === trackHeader.modelData.id
                                     ? "#292927" : trackHeader.hovered ? "#20201f" : timeline.theme.panel
                                border.width: trackHeader.visualFocus ? 1 : 0
                                border.color: timeline.theme.accent
                                Rectangle {
                                    width: parent.width
                                    height: 1
                                    anchors.bottom: parent.bottom
                                    color: timeline.theme.stroke
                                }
                            }
                            contentItem: RowLayout {
                                spacing: 5
                                Label {
                                    text: trackHeader.modelData.label
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                    color: timeline.theme.ink
                                }
                                Label {
                                    visible: !!trackHeader.modelData.duckUnder
                                    text: "↓"
                                    font.pixelSize: 13
                                    font.bold: true
                                    color: timeline.theme.accent
                                    Accessible.name: qsTr("Ducks under another track")
                                    HoverHandler { id: duckIndicatorHover }
                                    ToolTip.visible: duckIndicatorHover.hovered
                                    ToolTip.text: qsTr("Ducks under another track")
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: trackHeader.modelData.locked ? qsTr("Locked")
                                        : trackHeader.modelData.hidden ? qsTr("Hidden")
                                        : trackHeader.modelData.muted ? qsTr("Muted")
                                        : trackHeader.modelData.solo ? qsTr("Solo") : ""
                                    elide: Text.ElideRight
                                    font.pixelSize: 11
                                    color: timeline.theme.muted
                                }
                                LevelMeter {
                                    objectName: "levelMeter_" + trackHeader.modelData.id
                                    visible: trackHeader.modelData.kind === "audio"
                                    Layout.preferredWidth: 6
                                    Layout.preferredHeight: timeline.rowHeight - 12
                                    theme: timeline.theme
                                    label: qsTr("%1 level").arg(trackHeader.modelData.label)
                                    reading: visible ? timeline.backend.audioMeters.tracks[trackHeader.modelData.id] : null
                                }
                            }
                            onClicked: {
                                timeline.targetTrackId = modelData.id
                                timeline.forceActiveFocus(Qt.MouseFocusReason)
                            }
                            TapHandler {
                                acceptedButtons: Qt.RightButton
                                onTapped: function(eventPoint) {
                                    timeline.targetTrackId = trackHeader.modelData.id
                                    trackMenu.popup(trackHeader, eventPoint.position)
                                }
                            }
                            Menu {
                                id: trackMenu
                                readonly property var track: trackHeader.modelData
                                enabled: !timeline.backend.importing
                                palette.light: timeline.theme.stroke
                                palette.midlight: timeline.theme.raised
                                MenuItem {
                                    text: qsTr("Locked")
                                    checkable: true
                                    checked: trackMenu.track.locked
                                    onTriggered: timeline.backend.setTrackFlag(trackMenu.track.id, "locked", checked)
                                }
                                MenuItem {
                                    text: qsTr("Hidden")
                                    visible: trackMenu.track.kind === "video"
                                    height: visible ? implicitHeight : 0
                                    checkable: true
                                    checked: trackMenu.track.hidden
                                    onTriggered: timeline.backend.setTrackFlag(trackMenu.track.id, "hidden", checked)
                                }
                                MenuItem {
                                    text: qsTr("Mute")
                                    visible: trackMenu.track.kind === "audio"
                                    height: visible ? implicitHeight : 0
                                    checkable: true
                                    checked: trackMenu.track.muted
                                    onTriggered: timeline.backend.setTrackFlag(trackMenu.track.id, "muted", checked)
                                }
                                MenuItem {
                                    text: qsTr("Solo")
                                    visible: trackMenu.track.kind === "audio"
                                    height: visible ? implicitHeight : 0
                                    checkable: true
                                    checked: trackMenu.track.solo
                                    onTriggered: timeline.backend.setTrackFlag(trackMenu.track.id, "solo", checked)
                                }
                                MenuItem {
                                    text: qsTr("Track Gain…")
                                    visible: trackMenu.track.kind === "audio"
                                    height: visible ? implicitHeight : 0
                                    enabled: !trackMenu.track.locked
                                    onTriggered: {
                                        gain.value = trackMenu.track.gainDb
                                        gainDialog.open()
                                    }
                                }
                                MenuSeparator {}
                                MenuItem {
                                    text: qsTr("Move Track Up")
                                    enabled: !trackMenu.track.locked && trackMenu.track.canMoveUp
                                    onTriggered: timeline.backend.moveTrack(trackMenu.track.id, true)
                                }
                                MenuItem {
                                    text: qsTr("Move Track Down")
                                    enabled: !trackMenu.track.locked && trackMenu.track.canMoveDown
                                    onTriggered: timeline.backend.moveTrack(trackMenu.track.id, false)
                                }
                                MenuItem {
                                    text: qsTr("Close Gaps on Track")
                                    enabled: !trackMenu.track.locked
                                    onTriggered: timeline.backend.closeAllGaps(trackMenu.track.id)
                                }
                                MenuSeparator {}
                                MenuItem {
                                    text: qsTr("Remove Track")
                                    enabled: !trackMenu.track.locked && trackMenu.track.canRemove
                                    onTriggered: timeline.backend.removeTrack(trackMenu.track.id)
                                }
                                Instantiator {
                                    model: trackMenu.track.kind === "audio" ? 1 : 0
                                    delegate: Menu {
                                        id: duckMenu
                                        objectName: "trackDuckMenu"
                                        title: qsTr("Duck Under")
                                        enabled: !trackMenu.track.locked
                                        palette.light: trackMenu.palette.light
                                        palette.midlight: trackMenu.palette.midlight
                                        readonly property string keyTrack: trackMenu.track.duckUnder
                                        readonly property real amount: trackMenu.track.duckDb

                                        MenuItem {
                                            text: qsTr("None")
                                            checkable: true
                                            checked: duckMenu.keyTrack === ""
                                            onTriggered: timeline.backend.setTrackDucking(trackMenu.track.id, "", duckMenu.amount)
                                        }
                                        MenuSeparator {}
                                        Instantiator {
                                            id: duckSources
                                            model: trackMenu.visible ? timeline.backend.tracks.filter(
                                                track => track.kind === "audio" && track.id !== trackMenu.track.id) : []
                                            delegate: MenuItem {
                                                required property var modelData
                                                text: modelData.label
                                                checkable: true
                                                checked: duckMenu.keyTrack === modelData.id
                                                onTriggered: timeline.backend.setTrackDucking(trackMenu.track.id, modelData.id,
                                                                                                duckMenu.amount)
                                            }
                                            onObjectAdded: (index, item) => duckMenu.insertItem(index + 2, item)
                                            onObjectRemoved: (index, item) => duckMenu.removeItem(item)
                                        }
                                        MenuSeparator {
                                            visible: duckSources.count > 0
                                            height: visible ? implicitHeight : 0
                                        }
                                        Instantiator {
                                            model: [-6, -12, -18, -24]
                                            delegate: MenuItem {
                                                required property int modelData
                                                text: qsTr("Down %1 dB").arg(-modelData)
                                                checkable: true
                                                checked: Math.abs(modelData - duckMenu.amount) < 0.01
                                                onTriggered: timeline.backend.setTrackDucking(trackMenu.track.id, duckMenu.keyTrack,
                                                                                                modelData)
                                            }
                                            onObjectAdded: (index, item) => duckMenu.addItem(item)
                                            onObjectRemoved: (index, item) => duckMenu.removeItem(item)
                                        }
                                    }
                                    onObjectAdded: (index, menu) => trackMenu.insertMenu(5, menu)
                                    onObjectRemoved: (index, menu) => trackMenu.removeMenu(menu)
                                }
                            }
                            Dialog {
                                id: gainDialog
                                parent: Overlay.overlay
                                anchors.centerIn: parent
                                modal: true
                                title: qsTr("Track Gain")
                                width: 330
                                standardButtons: Dialog.Ok | Dialog.Cancel
                                contentItem: ColumnLayout {
                                    Label { text: qsTr("%1 dB").arg(gain.value.toFixed(1)) }
                                    Slider {
                                        id: gain
                                        Layout.fillWidth: true
                                        from: -60
                                        to: 12
                                        stepSize: 0.1
                                        Accessible.name: qsTr("Track gain")
                                    }
                                }
                                onAccepted: timeline.backend.setTrackGain(trackHeader.modelData.id, gain.value)
                            }
                        }
                    }
                }
            }
        }
        Rectangle { Layout.preferredWidth: 1; Layout.fillHeight: true; color: timeline.theme.stroke }
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            HoverHandler {
                id: skimHover
                enabled: timeline.skimmingAllowed && !rulerInput.pressed && timeline.draggedTrackId === ""
                         && !scroll.dragging && !scroll.flicking
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
                blocking: false
                function updatePreview() {
                    if (!hovered || point.pressedButtons !== Qt.NoButton) {
                        timeline.finishHoveredPreview()
                        return
                    }
                    timeline.skimBackend = timeline.backend
                    timeline.skimBackend.skimTo(timeline.rulerTime(point.position.x))
                }
                onPointChanged: updatePreview()
                onHoveredChanged: updatePreview()
                onEnabledChanged: if (!enabled) timeline.finishHoveredPreview()
            }
            Rectangle {
                id: ruler
                objectName: "timelineRuler"
                width: parent.width
                height: timeline.rulerHeight
                color: timeline.theme.raised
                readonly property real tick: {
                    const wanted = 64 / timeline.pixelsPerSecond
                    const power = Math.pow(10, Math.floor(Math.log10(wanted)))
                    for (const candidate of [1, 2, 5, 10]) {
                        if (candidate * power >= wanted)
                            return candidate * power
                    }
                    return 10 * power
                }
                readonly property int firstTick: Math.floor(scroll.contentX / (tick * timeline.pixelsPerSecond))
                Rectangle {
                    readonly property real first: timeline.backend.inPoint >= 0 ? timeline.backend.inPoint : 0
                    readonly property real last: timeline.backend.outPoint >= 0 ? timeline.backend.outPoint : timeline.backend.duration
                    visible: timeline.backend.hasRange
                    x: Math.min(first, last) * timeline.pixelsPerSecond - scroll.contentX
                    width: Math.abs(last - first) * timeline.pixelsPerSecond
                    height: ruler.height
                    color: "#35291d"
                }
                Repeater {
                    model: Math.ceil(ruler.width / (ruler.tick * timeline.pixelsPerSecond)) + 2
                    delegate: Item {
                        id: tickMark
                        required property int index
                        readonly property real seconds: (ruler.firstTick + index) * ruler.tick
                        x: seconds * timeline.pixelsPerSecond - scroll.contentX
                        height: ruler.height
                        Rectangle {
                            width: 1
                            height: 6
                            anchors.bottom: parent.bottom
                            color: "#595955"
                        }
                        Label {
                            x: 4
                            y: 3
                            font.family: "Consolas"
                            font.pixelSize: 10
                            color: timeline.theme.muted
                            text: ruler.tick < 1 ? tickMark.seconds.toFixed(2) : timeline.theme.shortTime(tickMark.seconds)
                        }
                    }
                }
                MouseArea {
                    id: rulerInput
                    objectName: "timelineRulerInput"
                    anchors.fill: parent
                    preventStealing: true
                    property var scrubBackend: null
                    onPressed: function(mouse) {
                        timeline.finishHoveredPreview()
                        timeline.forceActiveFocus(Qt.MouseFocusReason)
                        scrubBackend = timeline.backend
                        scrubBackend.scrubTo(timeline.rulerTime(mouse.x))
                    }
                    onPositionChanged: function(mouse) {
                        if (pressed && scrubBackend === timeline.backend)
                            scrubBackend.scrubTo(timeline.rulerTime(mouse.x))
                    }
                    onReleased: function(mouse) {
                        if (scrubBackend === timeline.backend)
                            scrubBackend.seek(timeline.rulerTime(mouse.x))
                        scrubBackend = null
                    }
                    onCanceled: {
                        if (scrubBackend)
                            scrubBackend.finishScrub()
                        scrubBackend = null
                    }
                }
                Repeater {
                    model: [timeline.backend.inPoint, timeline.backend.outPoint]
                    delegate: Rectangle {
                        required property var modelData
                        visible: modelData >= 0
                        x: modelData * timeline.pixelsPerSecond - scroll.contentX
                        height: ruler.height
                        width: 2
                        color: "#dfb15e"
                    }
                }
                Repeater {
                    model: timeline.backend.markers
                    delegate: Rectangle {
                        id: pin
                        required property var modelData
                        x: modelData.time * timeline.pixelsPerSecond - scroll.contentX - width / 2
                        y: ruler.height - height
                        width: 8
                        height: 10
                        radius: 1
                        color: "#e5b957"
                        TapHandler { onTapped: timeline.backend.seek(pin.modelData.time) }
                        HoverHandler { id: markerHover }
                        ToolTip.visible: markerHover.hovered
                        ToolTip.text: modelData.name
                        ToolTip.delay: 350
                    }
                }
            }

            Flickable {
                id: scroll
                objectName: "timelineScroll"
                anchors { top: ruler.bottom; left: parent.left; right: parent.right; bottom: parent.bottom }
                contentWidth: Math.max(width, (timeline.backend.duration + 3) * timeline.pixelsPerSecond)
                contentHeight: Math.max(height, (timeline.backend.tracks.length + timeline.captionRows) * timeline.rowHeight + 12)
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                flickableDirection: Flickable.HorizontalAndVerticalFlick
                ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                Item {
                    id: lanes
                    width: scroll.contentWidth
                    height: scroll.contentHeight
                    Rectangle {
                        width: lanes.width
                        height: timeline.captionRows * timeline.rowHeight
                        visible: timeline.captionRows > 0
                        color: "#23202a"
                        Repeater {
                            model: timeline.captions
                            delegate: Rectangle {
                                id: subtitle
                                required property var modelData
                                x: modelData.start * timeline.pixelsPerSecond
                                y: 4
                                width: Math.max(3, (modelData.end - modelData.start) * timeline.pixelsPerSecond - 1)
                                height: timeline.rowHeight - 8
                                color: "#544265"
                                radius: 3
                                clip: true
                                Label {
                                    anchors { left: parent.left; right: parent.right; leftMargin: 6; rightMargin: 6;
                                              verticalCenter: parent.verticalCenter }
                                    elide: Text.ElideRight
                                    text: subtitle.modelData.text.replace(/\n+/g, " ")
                                    color: timeline.theme.ink
                                    font.pixelSize: 11
                                }
                                TapHandler {
                                    onTapped: timeline.backend.seek(subtitle.modelData.start)
                                }
                            }
                        }
                    }
                    Repeater {
                        model: timeline.backend.tracks
                        delegate: Item {
                            id: lane
                            required property int index
                            required property var modelData
                            readonly property var track: modelData
                            y: (index + timeline.captionRows) * timeline.rowHeight
                            width: lanes.width
                            height: timeline.rowHeight
                            z: timeline.draggedTrackId === track.id ? 1 : 0
                            Rectangle {
                                anchors.fill: parent
                                color: lane.index % 2 === 0 ? "#141414" : "#101010"
                                Rectangle {
                                    anchors.bottom: parent.bottom
                                    width: parent.width
                                    height: 1
                                    color: timeline.theme.stroke
                                }
                            }
                            MouseArea {
                                anchors.fill: parent
                                onPressed: timeline.finishHoveredPreview()
                                onClicked: function(mouse) {
                                    timeline.forceActiveFocus(Qt.MouseFocusReason)
                                    timeline.targetTrackId = lane.track.id
                                    timeline.backend.selectClip("")
                                    timeline.backend.seek(Math.min(timeline.backend.duration,
                                                                   timeline.snapped(mouse.x / timeline.pixelsPerSecond)))
                                }
                            }
                            Repeater {
                                model: lane.track.clips
                                delegate: TimelineClip {
                                    required property var modelData
                                    entry: modelData
                                    track: lane.track
                                    row: lane.index
                                    laneY: lane.y
                                    surface: lanes
                                    view: timeline
                                }
                            }
                            Repeater {
                                model: lane.track.clips
                                delegate: Rectangle {
                                    required property var modelData
                                    visible: (modelData.transition || 0) > 0 && timeline.draggedTrackId !== lane.track.id
                                    x: (modelData.transitionStart || 0) * timeline.pixelsPerSecond
                                    y: lane.height - 9
                                    width: Math.max(2, ((modelData.transitionEnd || 0) - (modelData.transitionStart || 0))
                                                         * timeline.pixelsPerSecond)
                                    height: 5
                                    radius: 2
                                    color: "#c98c5d"
                                    z: 3
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                objectName: "timelineSkimLine"
                visible: timeline.skimmingAllowed && timeline.backend.skimTime >= 0
                x: timeline.backend.skimTime * timeline.pixelsPerSecond - scroll.contentX
                width: 1
                height: parent.height
                color: timeline.theme.muted
            }
            Item {
                x: timeline.playhead * timeline.pixelsPerSecond - scroll.contentX
                width: 1
                height: parent.height
                Rectangle { width: 1; height: parent.height; color: timeline.theme.accent }
                Rectangle { x: -2; width: 5; height: 8; radius: 1; color: timeline.theme.accent }
            }
        }
    }
}
