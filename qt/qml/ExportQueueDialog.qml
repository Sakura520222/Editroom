pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    required property var queue
    anchors.centerIn: parent
    modal: true
    width: Math.min(580, parent ? parent.width - 30 : 580)
    height: Math.min(410, parent ? parent.height - 30 : 410)
    title: qsTr("Export Queue")

    function labelFor(status) {
        switch (status) {
        case "waiting": return qsTr("Waiting")
        case "running": return qsTr("Exporting")
        case "cancelling": return qsTr("Cancelling")
        case "done": return qsTr("Complete")
        case "failed": return qsTr("Failed")
        case "cancelled": return qsTr("Cancelled")
        default: return status
        }
    }

    contentItem: Item {
        Label {
            anchors.centerIn: parent
            visible: dialog.queue.jobs.length === 0
            text: qsTr("No exports queued.")
        }
        ListView {
            id: jobs
            anchors.fill: parent
            clip: true
            spacing: 3
            model: dialog.queue.jobs
            ScrollBar.vertical: ScrollBar {}
            delegate: Item {
                id: item
                required property var modelData
                width: jobs.width - 12
                height: work.implicitHeight + 16
                RowLayout {
                    id: work
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter }
                    spacing: 8
                    ColumnLayout {
                        Layout.fillWidth: true
                        Label {
                            Layout.fillWidth: true
                            text: item.modelData.name
                            elide: Text.ElideMiddle
                            font.weight: Font.DemiBold
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: text.length > 0
                            text: item.modelData.message || item.modelData.path
                            wrapMode: Text.Wrap
                            font.pixelSize: 11
                            opacity: 0.75
                        }
                    }
                    Label { text: dialog.labelFor(item.modelData.status) }
                    Button {
                        text: qsTr("Cancel")
                        visible: item.modelData.status === "waiting" || item.modelData.status === "running"
                        onClicked: dialog.queue.cancel(item.modelData.id)
                    }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: "#343434" }
            }
        }
    }

    footer: DialogButtonBox {
        Button {
            text: qsTr("Clear Finished")
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            enabled: dialog.queue.jobs.some(job => job.status === "done" || job.status === "failed" || job.status === "cancelled")
            onClicked: dialog.queue.clearFinished()
        }
        Button { text: qsTr("Close"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
    }
}
