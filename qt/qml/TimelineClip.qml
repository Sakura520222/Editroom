pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls

Rectangle {
    id: tile
    required property var entry
    required property var track
    required property int row
    required property real laneY
    required property Item surface
    required property var view
    readonly property var backend: view.backend
    readonly property bool picked: backend.selectedClipId === entry.id
    readonly property real shownStart: mouse.dragging ? mouse.stagedStart : entry.start
    readonly property real shownLength: mouse.dragging ? mouse.stagedLength : entry.duration
    objectName: "clip_" + entry.id

    x: shownStart * view.pixelsPerSecond
    y: 4 + (mouse.dragging ? (mouse.stagedRow - row) * view.rowHeight : 0)
    width: Math.max(3, shownLength * view.pixelsPerSecond - 1)
    height: view.rowHeight - 8
    radius: 4
    color: entry.kind === "audio" ? "#21352c"
         : entry.kind === "text" ? "#40334b"
         : entry.kind === "solid" ? "#3c3330" : "#263743"
    border.width: picked ? 2 : 1
    border.color: picked ? "#f1f0eb" : entry.kind === "audio" ? "#374f42" : "#4a545e"
    opacity: track.hidden || track.muted ? 0.55 : 1
    z: mouse.dragging ? 2 : 1
    clip: true
    Accessible.name: entry.name

    Loader {
        id: waveLoader
        readonly property rect viewport: tile.view.clipViewport
        readonly property real pixelsPerSecond: tile.view.pixelsPerSecond
        // A move keeps the source fixed. A staged head trim shifts it within the committed clip.
        readonly property real offset: mouse.dragging && mouse.operation === "head"
                                       ? tile.shownStart - tile.entry.start : 0
        readonly property real viewportBottom: viewport.y + viewport.height
        readonly property real clipTop: tile.laneY + tile.y
        readonly property real lastColumn: Math.min(tile.width - 1, (tile.entry.duration - offset) * pixelsPerSecond,
                                                    Math.ceil(viewport.x + viewport.width - tile.x))
        objectName: "waveform_" + tile.entry.id
        active: tile.entry.kind === "audio" && width > 0 && height > 4 && viewport.width > 0 && viewport.height > 0
                && clipTop < viewportBottom && clipTop + tile.height > viewport.y
        x: Math.max(1, -offset * pixelsPerSecond, Math.floor(viewport.x - tile.x))
        y: 2
        width: Math.max(0, lastColumn - x)
        height: tile.height - 4

        sourceComponent: Canvas {
            id: wave
            readonly property real from: waveLoader.offset + waveLoader.x / waveLoader.pixelsPerSecond
            readonly property real to: from + width / waveLoader.pixelsPerSecond
            property var samples: []

            onFromChanged: refresh.start()
            onToChanged: refresh.start()
            onWidthChanged: refresh.start()
            onHeightChanged: requestPaint()
            onAvailableChanged: if (available) requestPaint()
            Component.onCompleted: refresh.start()

            Connections {
                target: tile
                function onEntryChanged() { refresh.start() }
                function onBackendChanged() { refresh.start() }
            }
            Connections {
                target: tile.backend
                function onWaveformsChanged() { refresh.start() }
            }
            Timer {
                id: refresh
                interval: 0
                onTriggered: {
                    wave.samples = wave.width > 0 && wave.to > wave.from
                        ? tile.backend.clipWaveform(tile.entry.id, wave.from, wave.to,
                                                    Math.max(2, Math.min(2048, Math.ceil(wave.width)))) : []
                    wave.requestPaint()
                }
            }
            onPaint: {
                const ctx = getContext("2d")
                ctx.clearRect(0, 0, width, height)
                const count = samples.length
                if (count === 0)
                    return

                const base = height - 1
                ctx.fillStyle = Qt.rgba(0.86, 0.96, 0.90, 0.50)
                ctx.beginPath()
                ctx.moveTo(0, base)
                let top = base
                for (let i = 0; i < count; ++i) {
                    top = base - Math.max(0.75, Math.min(1, samples[i]) * base)
                    ctx.lineTo(width * i / count, top)
                }
                ctx.lineTo(width, top)
                ctx.lineTo(width, base)
                ctx.closePath()
                ctx.fill()
            }
        }
    }

    Label {
        anchors { fill: parent; leftMargin: 8; rightMargin: 7 }
        text: tile.entry.name
        verticalAlignment: Text.AlignVCenter
        color: tile.view.theme.ink
        font.pixelSize: 12
        font.weight: Font.DemiBold
        elide: Text.ElideRight
        visible: tile.width >= 18
    }

    Rectangle {
        anchors { left: parent.left; verticalCenter: parent.verticalCenter; leftMargin: 3 }
        width: 1
        height: 11
        color: "#cececa"
        visible: tile.picked && !tile.track.locked && tile.width >= 26
    }
    Rectangle {
        anchors { right: parent.right; verticalCenter: parent.verticalCenter; rightMargin: 3 }
        width: 1
        height: 11
        color: "#cececa"
        visible: tile.picked && !tile.track.locked && tile.width >= 26
    }

    ToolTip.visible: mouse.containsMouse && !mouse.pressed
    ToolTip.delay: 650
    ToolTip.text: tile.entry.name

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        preventStealing: true
        cursorShape: tile.track.locked ? Qt.ArrowCursor
                   : dragging && operation === "move" ? Qt.ClosedHandCursor
                   : width > 14 && (mouseX < 6 || mouseX > width - 6) ? Qt.SizeHorCursor : Qt.OpenHandCursor

        property point downAt
        property real stagedStart
        property real stagedLength
        property int stagedRow
        property string operation: ""
        property bool dragging: false

        onPressed: function(event) {
            tile.view.finishHoveredPreview()
            tile.view.forceActiveFocus(Qt.MouseFocusReason)
            downAt = mapToItem(tile.surface, event.x, event.y)
            stagedStart = tile.entry.start
            stagedLength = tile.entry.duration
            stagedRow = tile.row
            operation = tile.track.locked || tile.backend.importing ? ""
                      : width > 14 && event.x < 6 ? "head"
                      : width > 14 && event.x > width - 6 ? "tail" : "move"
            tile.view.targetTrackId = tile.track.id
            tile.backend.selectClip(tile.entry.id)
        }

        onPositionChanged: function(event) {
            if (!pressed || operation === "")
                return
            const point = mapToItem(tile.surface, event.x, event.y)
            const dx = point.x - downAt.x
            if (!dragging && Math.abs(dx) < 4 && Math.abs(point.y - downAt.y) < 4)
                return
            dragging = true
            tile.view.draggedTrackId = tile.track.id
            const delta = dx / tile.view.pixelsPerSecond
            const original = tile.entry.start
            const end = original + tile.entry.duration
            const minimum = Math.min(tile.entry.duration, 1 / tile.backend.fps)
            if (operation === "head") {
                stagedStart = Math.min(end - minimum, tile.view.snapped(original + delta))
                stagedLength = end - stagedStart
            } else if (operation === "tail") {
                stagedLength = Math.max(minimum, tile.view.snapped(end + delta) - original)
            } else {
                stagedStart = tile.view.snapped(original + delta)
                const next = Math.floor(point.y / tile.view.rowHeight) - tile.view.captionRows
                const destination = tile.backend.tracks[next]
                if (destination && destination.kind === tile.track.kind && !destination.locked)
                    stagedRow = next
            }
        }

        onReleased: {
            if (!dragging)
                return
            const clipId = tile.entry.id
            const command = operation
            const at = stagedStart
            const end = stagedStart + stagedLength
            const destination = tile.backend.tracks[stagedRow]
            dragging = false
            tile.view.draggedTrackId = ""
            if (command === "move" && destination) {
                tile.view.targetTrackId = destination.id
                tile.backend.moveClip(clipId, destination.id, at)
            } else if (command === "head" || command === "tail") {
                tile.backend.trimClip(clipId, at, end)
            }
        }

        onCanceled: {
            dragging = false
            tile.view.draggedTrackId = ""
        }
    }
}
