pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls

Item {
    id: meter
    required property var theme
    property var reading: null
    property string label: ""

    readonly property int segmentHeight: 2
    readonly property int pitch: 3
    readonly property int count: Math.max(2, Math.floor((height + 1) / pitch))
    readonly property int span: count - 1
    readonly property real level: reading ? reading.level : -60
    readonly property real peak: reading ? reading.peak : -60
    readonly property bool clipped: reading ? reading.clipped : false
    readonly property int litSegments: segmentsFor(level)
    readonly property int peakSegment: segmentsFor(peak) - 1

    function segmentsFor(db) {
        return Math.floor(span * Math.max(0, Math.min(1, (db + 60) / 60)))
    }

    Accessible.role: Accessible.Indicator
    Accessible.name: label

    Repeater {
        model: meter.count
        delegate: Rectangle {
            required property int index
            readonly property real db: -60 * (1 - (index + 1) / meter.span)
            readonly property bool lit: index < meter.litSegments || index === meter.peakSegment
            y: meter.height - meter.segmentHeight - index * meter.pitch
            width: meter.width
            height: meter.segmentHeight
            color: index === meter.span ? (meter.clipped ? meter.theme.accent : meter.theme.stroke)
                 : !lit ? meter.theme.stroke
                 : db > -3 ? meter.theme.accent : db > -12 ? "#dfb15e" : meter.theme.muted
        }
    }

    HoverHandler { id: mouse }
    ToolTip.visible: mouse.hovered
    ToolTip.delay: 500
    ToolTip.text: meter.clipped ? qsTr("%1 (clipping)").arg(meter.label) : meter.label
}
