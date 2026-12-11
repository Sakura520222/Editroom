pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as NativeDialogs

ApplicationWindow {
    id: window
    objectName: "editroomWindow"
    width: 1280
    height: 800
    minimumWidth: 860
    minimumHeight: 560
    visible: true
    title: window.backend.title + (window.backend.dirty ? " *" : "") + " — Editroom"
    color: base
    readonly property var sessions: typeof editorSessions === "undefined" ? null : editorSessions
    readonly property var backend: sessions ? sessions.active : editor
    readonly property var sourceViewer: backend.sourcePreview
    readonly property bool viewingSource: sourceViewer !== null && sourceViewer.active
    readonly property bool viewerCanPlay: viewingSource ? sourceViewer.playable : backend.duration > 0
    readonly property bool viewerPlaying: viewingSource ? sourceViewer.playing : backend.playing
    readonly property real viewerDuration: viewingSource ? sourceViewer.duration : backend.duration
    readonly property real viewerTime: viewingSource ? sourceViewer.time : backend.time
    readonly property real viewerDisplayTime: !viewingSource && backend.skimTime >= 0 ? backend.skimTime : viewerTime
    readonly property real viewerFps: viewingSource ? sourceViewer.fps : backend.fps
    readonly property var updateManager: typeof updates === "undefined" ? null : updates
    readonly property var fileRequests: typeof platformOpen === "undefined" ? null : platformOpen

    readonly property color base: "#0a0a0a"
    readonly property color panel: "#111111"
    readonly property color raised: "#1c1c1c"
    readonly property color stroke: "#30302e"
    readonly property color ink: "#f2f2f0"
    readonly property color muted: "#a6a6a2"
    readonly property color accent: "#ff5a35"

    property string pendingCommand: ""
    property url pendingUrl: ""
    property bool allowClosing: false
    property var savedViewports: ({})
    property var savedMediaFolders: ({})
    property string libraryFolder: ""
    readonly property bool canChangeProject: sessions !== null || !window.backend.importing
    readonly property var selection: findSelection()
    readonly property var selectedMedia: findAsset(window.backend.selectedAssetId)
    readonly property bool canEditClip: selection !== null && !selection.track.locked
    readonly property bool canRetime: canEditClip && !window.backend.importing && !selection.clip.freeze
        && (selection.clip.kind === "video" || selection.clip.kind === "audio")

    palette.window: panel
    palette.windowText: ink
    palette.base: base
    palette.alternateBase: raised
    palette.button: raised
    palette.buttonText: ink
    palette.text: ink
    palette.highlight: "#a73b26"
    palette.highlightedText: "white"
    palette.placeholderText: muted
    palette.mid: stroke
    palette.light: stroke
    palette.midlight: "#454542"
    palette.dark: base
    palette.disabled.windowText: muted
    palette.disabled.text: muted
    palette.disabled.buttonText: muted
    palette.disabled.highlightedText: muted

    DropArea {
        anchors.fill: parent
        z: 1
        enabled: window.fileRequests !== null
        onEntered: drag => { drag.accepted = drag.hasUrls }
        onDropped: drop => {
            if (drop.hasUrls && window.fileRequests.deliverDrop(drop.urls))
                drop.acceptProposedAction()
        }
    }

    function findSelection() {
        const id = window.backend.selectedClipId
        const tracks = window.backend.tracks
        if (id) {
            for (const track of tracks) {
                for (const entry of track.clips) {
                    if (entry.id === id)
                        return { track: track, clip: entry }
                }
            }
        }
        return null
    }

    function findAsset(id) {
        const assets = window.backend.assets
        if (id) {
            for (const asset of assets) {
                if (asset.id === id)
                    return asset
            }
        }
        return null
    }

    function libraryFolderIsOpen(path) {
        if (!path)
            return true
        return backend.mediaFolders.some(root => path === root.path || path.startsWith(
            root.path.endsWith("/") ? root.path : root.path + "/"))
    }

    function openLibraryFolder(path) {
        libraryFolder = libraryFolderIsOpen(path) ? path : ""
        backend.selectAsset("")
        search.clear()
    }

    function revealSelectedMedia() {
        const controller = backend
        const asset = controller.mediaForClip(controller.selectedClipId)
        if (!asset.id)
            return
        openLibraryFolder(asset.folder)
        controller.selectAsset(asset.id)
        Qt.callLater(function() {
            if (window.backend !== controller || controller.selectedAssetId !== asset.id)
                return
            const row = library.model.findIndex(entry => entry.id === asset.id)
            if (row >= 0)
                library.positionViewAtIndex(row, ListView.Contain)
        })
    }

    function pad(value) {
        return String(value).padStart(2, "0")
    }

    function timecode(time, fps) {
        const actualFps = fps || window.backend.fps
        const rate = Math.max(1, Math.round(actualFps))
        const frames = Math.max(0, Math.round(time * actualFps))
        const seconds = Math.floor(frames / rate)
        return pad(Math.floor(seconds / 3600)) + ":" + pad(Math.floor(seconds / 60) % 60)
             + ":" + pad(seconds % 60) + ":" + pad(frames % rate)
    }

    function toggleViewerPlayback() {
        if (viewingSource)
            sourceViewer.togglePlayback()
        else
            backend.togglePlayback()
    }

    function stepViewer(direction) {
        const time = Math.max(0, Math.min(viewerDuration, viewerTime + direction / viewerFps))
        if (viewingSource)
            sourceViewer.seek(time)
        else
            backend.seek(time)
    }

    function shortTime(time) {
        const seconds = Math.max(0, Math.floor(time + 0.0001))
        return Math.floor(seconds / 60) + ":" + pad(seconds % 60)
    }

    function kindLabel(kind) {
        switch (kind) {
        case "audio": return qsTr("Audio")
        case "image": return qsTr("Image")
        case "text": return qsTr("Title")
        case "solid": return qsTr("Solid")
        default: return qsTr("Video")
        }
    }

    function executePending() {
        const command = pendingCommand
        const url = pendingUrl
        pendingCommand = ""
        pendingUrl = ""
        if (command === "closeTab" && sessions) {
            const view = backend.viewIdentity
            if (sessions.closeTab(sessions.currentIndex, true)) {
                delete savedViewports[view]
                delete savedMediaFolders[view]
            }
        } else if (command === "close") {
            if (window.backend.exporting) {
                closeExports.open()
                return
            }
            window.backend.discardRecovery()
            allowClosing = true
            close()
        } else if (command === "new" || command === "open") {
            if (command === "new")
                window.backend.newProject()
            else if (!window.backend.openProject(url))
                return
            timeline.targetTrackId = ""
            timeline.fit()
        }
    }

    function requestChange(command, url) {
        if (sessions && command === "new") {
            sessions.newTab()
            return
        }
        if (sessions && command === "open") {
            sessions.openFile(url)
            return
        }
        pendingCommand = command
        pendingUrl = url || ""
        if (window.backend.dirty)
            unsaved.open()
        else
            executePending()
    }

    function saveThenContinue(url) {
        const saved = sessions ? sessions.saveActive(url) : window.backend.saveProject(url)
        if (saved && !window.backend.dirty)
            executePending()
        else
            pendingCommand = ""
    }

    function saveCurrent() {
        if (window.backend.projectUrl.toString() === "")
            saveAsDialog.open()
        else
            saveThenContinue(window.backend.projectUrl)
    }

    function place(id) {
        const asset = findAsset(id)
        if (!asset)
            return
        window.backend.selectAsset(id)
        let target = ""
        for (const track of window.backend.tracks) {
            if (track.id === timeline.targetTrackId && !track.locked
                    && track.kind === (asset.kind === "audio" ? "audio" : "video"))
                target = track.id
        }
        window.backend.placeSelected(target)
    }

    onClosing: function(event) {
        if (allowClosing)
            return
        if (sessions) {
            event.accepted = !sessions.hasImports && !sessions.hasDirty && !backend.exporting
            if (!event.accepted && !sessions.hasImports)
                quitWorkspace.open()
            return
        }
        if (!canChangeProject) {
            event.accepted = false
        } else if (window.backend.dirty || window.backend.exporting) {
            event.accepted = false
            requestChange("close")
        }
    }

    Connections {
        target: window.sessions
        function onActiveAboutToChange() {
            window.savedViewports[window.backend.viewIdentity] = timeline.viewportState()
            window.savedMediaFolders[window.backend.viewIdentity] = window.libraryFolder
        }
        function onActiveChanged() {
            const selected = window.sessions.active
            const state = window.savedViewports[selected.viewIdentity]
            const folder = window.savedMediaFolders[selected.viewIdentity] || ""
            window.libraryFolder = window.libraryFolderIsOpen(folder) ? folder : ""
            Qt.callLater(function() {
                if (window.backend === selected)
                    timeline.restoreViewport(state)
            })
        }
    }

    Connections {
        target: window.backend
        function onModelsChanged() {
            if (!window.libraryFolderIsOpen(window.libraryFolder))
                window.libraryFolder = ""
        }
    }

    component CommandButton: Button {
        id: control
        property bool prominent: false
        hoverEnabled: true
        font.pixelSize: 13
        font.weight: Font.DemiBold
        implicitHeight: 31
        leftPadding: 10
        rightPadding: 10
        contentItem: Text {
            text: control.text
            color: !control.enabled ? "#888884" : control.prominent ? window.base : window.ink
            font: control.font
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 5
            color: !control.enabled ? window.panel
                  : control.prominent ? (control.down ? "#cccac6" : "#eae9e5")
                  : control.hovered ? "#282826" : window.raised
            border.width: 1
            border.color: control.visualFocus ? window.accent
                        : control.prominent && control.enabled ? color : window.stroke
        }
    }

    component ShortcutMenuItem: MenuItem {
        id: item
        contentItem: RowLayout {
            spacing: 8
            layoutDirection: item.mirrored ? Qt.RightToLeft : Qt.LeftToRight
            Label {
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignVCenter
                Layout.leftMargin: !item.mirrored && item.indicator ? item.indicator.width + item.spacing : 0
                Layout.rightMargin: item.mirrored && item.indicator ? item.indicator.width + item.spacing : 0
                text: item.text
                font: item.font
                color: item.palette.windowText
                elide: Text.ElideRight
            }
            Label {
                Layout.alignment: Qt.AlignVCenter
                text: item.action ? item.action.shortcut : ""
                font: item.font
                color: window.muted
                visible: text.length > 0
            }
        }
    }

    component PanelTitle: Label {
        font.pixelSize: 14
        font.weight: Font.DemiBold
        color: window.ink
    }

    component FrameClock: Label {
        font.family: "Consolas"
        font.pixelSize: 13
        color: window.muted
    }

    Action {
        id: newAction
        text: qsTr("New Project")
        shortcut: StandardKey.New
        enabled: window.canChangeProject
        onTriggered: window.requestChange("new")
    }
    Action {
        id: openAction
        text: qsTr("Open Project…")
        shortcut: StandardKey.Open
        enabled: window.canChangeProject
        onTriggered: openDialog.open()
    }
    Action {
        id: closeTabAction
        text: qsTr("Close Tab")
        shortcut: StandardKey.Close
        enabled: window.sessions !== null && !window.backend.importing && !unsaved.opened
        onTriggered: window.requestChange("closeTab")
    }
    Action {
        id: saveAction
        text: qsTr("Save")
        shortcut: StandardKey.Save
        enabled: !window.backend.importing
        onTriggered: {
            window.pendingCommand = ""
            window.saveCurrent()
        }
    }
    Action {
        id: saveAsAction
        text: qsTr("Save As…")
        shortcut: StandardKey.SaveAs
        enabled: !window.backend.importing
        onTriggered: {
            window.pendingCommand = ""
            saveAsDialog.open()
        }
    }
    Action {
        id: importAction
        text: qsTr("Import Media…")
        shortcut: "Ctrl+I"
        enabled: !window.backend.importing
        onTriggered: importDialog.open()
    }
    Action {
        id: exportAction
        text: qsTr("Export…")
        shortcut: "Ctrl+E"
        enabled: window.backend.duration > 0 && !window.backend.importing
        onTriggered: exportOptions.open()
    }
    Action {
        id: undoAction
        text: qsTr("Undo")
        shortcut: StandardKey.Undo
        enabled: window.backend.canUndo && !window.backend.importing
        onTriggered: window.backend.undo()
    }
    Action {
        id: redoAction
        text: qsTr("Redo")
        shortcut: StandardKey.Redo
        enabled: window.backend.canRedo && !window.backend.importing
        onTriggered: window.backend.redo()
    }
    Action {
        id: splitAction
        text: qsTr("Split")
        enabled: window.canEditClip && !window.backend.importing
              && window.backend.time > window.selection.clip.start + 0.5 / window.backend.fps
              && window.backend.time < window.selection.clip.start + window.selection.clip.duration - 0.5 / window.backend.fps
        onTriggered: window.backend.splitSelected()
    }
    Action {
        id: removeAction
        text: qsTr("Delete")
        enabled: window.canEditClip && !window.backend.importing
        onTriggered: window.backend.removeSelected()
    }
    Action {
        id: markerAction
        text: qsTr("Add Marker")
        enabled: window.backend.duration > 0 && !window.backend.importing
        onTriggered: window.backend.addMarker()
    }

    Action {
        id: propertiesAction
        text: qsTr("Clip Properties…")
        enabled: window.canEditClip && !window.backend.importing
        onTriggered: clipProperties.openFor(window.backend.selectedClipId)
    }
    Action {
        id: cutAction
        text: qsTr("Cut")
        shortcut: StandardKey.Cut
        enabled: window.editingShortcuts && window.canEditClip && !window.backend.importing
        onTriggered: window.backend.copySelection(true)
    }
    Action {
        id: copyAction
        text: qsTr("Copy")
        shortcut: StandardKey.Copy
        enabled: window.editingShortcuts && window.canEditClip && !window.backend.importing
        onTriggered: window.backend.copySelection(false)
    }
    Action {
        id: pasteAction
        text: qsTr("Paste")
        shortcut: StandardKey.Paste
        enabled: window.editingShortcuts && window.backend.canPaste && !window.backend.importing
        onTriggered: window.backend.pasteAtPlayhead()
    }
    Action {
        id: rippleDeleteAction
        text: qsTr("Ripple Delete")
        enabled: window.editingShortcuts && window.canEditClip && !window.backend.importing
        shortcut: "Shift+Delete"
        onTriggered: window.backend.rippleDelete()
    }
    Action {
        id: rippleStartAction
        text: qsTr("Ripple Trim Start")
        enabled: window.editingShortcuts && window.backend.duration > 0 && !window.backend.importing
        shortcut: "Q"
        onTriggered: window.backend.rippleTrim(true)
    }
    Action {
        id: rippleEndAction
        text: qsTr("Ripple Trim End")
        enabled: rippleStartAction.enabled
        shortcut: "W"
        onTriggered: window.backend.rippleTrim(false)
    }
    Action {
        id: skimmingAction
        text: qsTr("Skimming")
        checkable: true
        checked: window.backend.skimming
        shortcut: window.editingShortcuts ? "K" : ""
        onTriggered: window.backend.setSkimming(!window.backend.skimming)
    }
    Action {
        id: audioScrubbingAction
        text: qsTr("Audio Scrubbing")
        checkable: true
        checked: window.backend.audioScrubbing
        shortcut: window.editingShortcuts ? "Shift+S" : ""
        onTriggered: window.backend.setAudioScrubbing(!window.backend.audioScrubbing)
    }

    readonly property bool editingShortcuts: !search.activeFocus && !unsaved.opened
        && !exportOptions.opened && !clipProperties.opened && !exports.opened && !closeExports.opened
        && !captionsDialog.opened && !sequenceSettings.opened && !quitWorkspace.opened
        && !(settingsPanel.status === Loader.Ready && settingsPanel.item.opened)
    Shortcut { sequence: "Space"; enabled: window.editingShortcuts && window.viewerCanPlay; onActivated: window.toggleViewerPlayback() }
    Shortcut { sequence: "S"; enabled: window.editingShortcuts && splitAction.enabled; onActivated: window.backend.splitSelected() }
    Shortcut { sequence: "Delete"; enabled: window.editingShortcuts && removeAction.enabled; onActivated: window.backend.removeSelected() }
    Shortcut { sequence: "M"; enabled: window.editingShortcuts && markerAction.enabled; onActivated: window.backend.addMarker() }
    Shortcut { sequence: "Ctrl+T"; enabled: window.sessions !== null && window.editingShortcuts; onActivated: window.sessions.newTab() }
    Shortcut {
        sequence: "Ctrl+PgDown"
        enabled: window.sessions !== null && window.editingShortcuts && window.sessions.tabs.length > 1
        onActivated: window.sessions.selectTab((window.sessions.currentIndex + 1) % window.sessions.tabs.length)
    }
    Shortcut {
        sequence: "Ctrl+PgUp"
        enabled: window.sessions !== null && window.editingShortcuts && window.sessions.tabs.length > 1
        onActivated: window.sessions.selectTab((window.sessions.currentIndex + window.sessions.tabs.length - 1) % window.sessions.tabs.length)
    }
    Shortcut {
        sequence: "I"
        enabled: window.editingShortcuts && window.backend.duration > 0 && !window.backend.importing
        onActivated: window.backend.setRangePoint(true)
    }
    Shortcut {
        sequence: "O"
        enabled: window.editingShortcuts && window.backend.duration > 0 && !window.backend.importing
        onActivated: window.backend.setRangePoint(false)
    }
    Shortcut {
        sequence: "Left"
        enabled: window.editingShortcuts && window.viewerCanPlay && window.viewerTime > 0
        onActivated: window.stepViewer(-1)
    }
    Shortcut {
        sequence: "Right"
        enabled: window.editingShortcuts && window.viewerCanPlay && window.viewerTime < window.viewerDuration
        onActivated: window.stepViewer(1)
    }

    menuBar: MenuBar {
        background: Rectangle { color: window.panel }
        Menu {
            title: qsTr("&File")
            MenuItem { action: newAction }
            MenuItem { action: openAction }
            MenuItem { action: closeTabAction; visible: window.sessions !== null; height: visible ? implicitHeight : 0 }
            Menu {
                id: recentMenu
                title: qsTr("Open Recent")
                enabled: window.backend.recentProjects.length > 0 && window.canChangeProject
                Instantiator {
                    model: window.backend.recentProjects
                    delegate: MenuItem {
                        required property string modelData
                        text: modelData
                        onTriggered: window.requestChange("open", window.backend.localFileUrl(modelData))
                    }
                    onObjectAdded: function(index, object) { recentMenu.insertItem(index, object) }
                    onObjectRemoved: function(index, object) { recentMenu.removeItem(object) }
                }
                MenuSeparator {}
                MenuItem { text: qsTr("Clear Recent Projects"); onTriggered: window.backend.clearRecentProjects() }
            }
            MenuSeparator {}
            MenuItem { action: saveAction }
            MenuItem { action: saveAsAction }
            MenuItem {
                text: qsTr("Autosave Projects")
                checkable: true
                checked: window.backend.autosaveEnabled
                onTriggered: {
                    if (window.sessions)
                        window.sessions.setAutosaveEnabled(!window.backend.autosaveEnabled)
                    else
                        window.backend.setAutosaveEnabled(!window.backend.autosaveEnabled)
                }
            }
            MenuSeparator {}
            MenuItem { action: importAction }
            MenuItem { text: qsTr("Import Folder…"); enabled: !window.backend.importing; onTriggered: folderDialog.open() }
            MenuItem { action: exportAction }
            MenuItem { text: qsTr("Export Queue…"); onTriggered: exports.open() }
        }
        Menu {
            title: qsTr("&Edit")
            MenuItem { action: undoAction }
            MenuItem { action: redoAction }
            MenuSeparator {}
            MenuItem { action: cutAction }
            MenuItem { action: copyAction }
            MenuItem { action: pasteAction }
            MenuSeparator {}
            MenuItem { action: splitAction }
            MenuItem { action: removeAction }
            MenuItem { action: rippleDeleteAction }
            MenuItem { action: rippleStartAction }
            MenuItem { action: rippleEndAction }
            MenuItem {
                text: qsTr("Close Gap at Playhead")
                enabled: timeline.targetTrackId !== "" && !window.backend.importing
                onTriggered: window.backend.closeGap(timeline.targetTrackId)
            }
            MenuItem {
                text: qsTr("Close All Gaps")
                enabled: window.backend.duration > 0 && !window.backend.importing
                onTriggered: window.backend.closeAllGaps("")
            }
            MenuItem { action: propertiesAction }
            MenuItem {
                text: qsTr("Reveal in Media")
                enabled: window.backend.selectedClipId !== ""
                    && !!window.backend.mediaForClip(window.backend.selectedClipId).id
                onTriggered: window.revealSelectedMedia()
            }
            MenuSeparator {}
            MenuItem {
                text: qsTr("Detach Audio")
                enabled: window.canEditClip && !window.backend.importing && window.selection.clip.linkId.length > 0
                onTriggered: window.backend.detachAudio()
            }
            MenuItem {
                text: window.canRetime && window.selection.clip.reversed
                    ? qsTr("Restore Forward Playback") : qsTr("Reverse Clip")
                enabled: window.canRetime
                onTriggered: window.backend.reverseSelected()
            }
            MenuItem {
                text: qsTr("Insert Freeze Frame")
                enabled: window.canRetime && window.selection.clip.kind === "video"
                    && window.backend.time >= window.selection.clip.start
                    && window.backend.time < window.selection.clip.start + window.selection.clip.duration
                onTriggered: window.backend.freezeSelected()
            }
        }
        Menu {
            title: qsTr("&Timeline")
            MenuItem { text: qsTr("Sequence Settings…"); enabled: !window.backend.importing; onTriggered: sequenceSettings.open() }
            MenuSeparator {}
            MenuItem { text: qsTr("Add Video Track"); enabled: !window.backend.importing; onTriggered: window.backend.addTrack("video") }
            MenuItem { text: qsTr("Add Audio Track"); enabled: !window.backend.importing; onTriggered: window.backend.addTrack("audio") }
            MenuItem { text: qsTr("Add Title"); enabled: !window.backend.importing; onTriggered: window.backend.addGeneratedClip(true) }
            MenuItem { text: qsTr("Add Solid Color"); enabled: !window.backend.importing; onTriggered: window.backend.addGeneratedClip(false) }
            MenuSeparator {}
            MenuItem { action: markerAction }
            MenuItem {
                text: qsTr("Set In Point")
                enabled: window.backend.duration > 0 && !window.backend.importing
                onTriggered: window.backend.setRangePoint(true)
            }
            MenuItem {
                text: qsTr("Set Out Point")
                enabled: window.backend.duration > 0 && !window.backend.importing
                onTriggered: window.backend.setRangePoint(false)
            }
            MenuItem {
                text: qsTr("Clear In and Out")
                enabled: !window.backend.importing && (window.backend.inPoint >= 0 || window.backend.outPoint >= 0)
                onTriggered: window.backend.clearRange()
            }
            MenuSeparator {}
            MenuItem {
                text: qsTr("Loop Playback")
                checkable: true
                checked: window.backend.loopPlayback
                onTriggered: window.backend.setLoopPlayback(!window.backend.loopPlayback)
            }
        }
        Menu {
            title: qsTr("&View")
            MenuItem { text: qsTr("Zoom In"); onTriggered: timeline.zoom(1.35) }
            MenuItem { text: qsTr("Zoom Out"); onTriggered: timeline.zoom(1 / 1.35) }
            MenuItem { text: qsTr("Fit Timeline"); onTriggered: timeline.fit() }
            MenuSeparator {}
            ShortcutMenuItem { action: skimmingAction }
            ShortcutMenuItem { action: audioScrubbingAction }
            MenuSeparator {}
            MenuItem {
                text: qsTr("Playback Proxies")
                checkable: true
                checked: window.backend.playbackProxiesEnabled
                onTriggered: window.backend.setPlaybackProxiesEnabled(!window.backend.playbackProxiesEnabled)
            }
            MenuItem {
                text: window.backend.playbackPreviewPreparing ? qsTr("Cancel Preview Render") : qsTr("Render Playback Preview")
                enabled: window.backend.playbackPreviewPreparing || (!window.backend.hdrEnabled && window.backend.duration > 0)
                onTriggered: {
                    if (window.backend.playbackPreviewPreparing)
                        window.backend.cancelPlaybackPreview()
                    else
                        window.backend.preparePlaybackPreview()
                }
            }
        }
        Menu {
            title: qsTr("&Tools")
            objectName: "toolsMenu"
            MenuItem {
                objectName: "settingsMenuItem"
                text: qsTr("Settings…")
                enabled: typeof uiLanguage !== "undefined"
                onTriggered: if (settingsPanel.status === Loader.Ready) settingsPanel.item.open()
            }
            MenuItem {
                text: qsTr("Captions…")
                enabled: !window.backend.importing
                onTriggered: captionsDialog.openFor(window.backend.selectedClipId)
            }
            MenuItem {
                text: qsTr("Updates…")
                objectName: "toolsUpdateItem"
                visible: window.updateManager !== null
                height: visible ? implicitHeight : 0
                onTriggered: if (updatePanel.item) updatePanel.item.open()
            }
            MenuSeparator { visible: window.updateManager !== null }
            MenuItem {
                text: qsTr("Enable External Agents")
                checkable: true
                checked: window.backend.mcpEnabled
                onTriggered: window.backend.setMcpEnabled(!window.backend.mcpEnabled)
            }
            MenuItem {
                text: qsTr("Copy MCP Address")
                enabled: window.backend.mcpEnabled
                onTriggered: window.backend.copyMcpEndpoint()
            }
        }
    }

    header: ToolBar {
        implicitHeight: 47
        background: Rectangle {
            color: window.panel
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: window.stroke
            }
        }
        contentItem: Item {
            RowLayout {
                anchors { left: parent.left; leftMargin: 10; verticalCenter: parent.verticalCenter }
                spacing: 8
                CommandButton { action: importAction; text: qsTr("Import") }
                CommandButton { action: saveAction }
            }
            PanelTitle {
                anchors.centerIn: parent
                visible: window.sessions === null
                width: parent.width * 0.42
                horizontalAlignment: Text.AlignHCenter
                elide: Text.ElideRight
                text: window.backend.title + (window.backend.dirty ? " *" : "")
            }
            RowLayout {
                anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                spacing: 8
                CommandButton {
                    objectName: "magicToolButton"
                    text: qsTr("Magic")
                    visible: Qt.platform.os === "windows"
                    enabled: !window.backend.importing
                    onClicked: if (magicPanel.item) magicPanel.item.openFor(window.backend.magic)
                }
                CommandButton {
                    text: window.backend.exportQueue.pendingCount > 0
                            ? qsTr("Exports (%1)").arg(window.backend.exportQueue.pendingCount + 1)
                            : qsTr("Exports")
                    visible: window.backend.exportQueue.jobs.length > 0
                    onClicked: exports.open()
                }
                CommandButton { action: exportAction; text: qsTr("Export"); prominent: true }
            }
        }
    }

    Loader {
        id: settingsPanel
        active: typeof uiLanguage !== "undefined"
        sourceComponent: SettingsDialog {
            parent: Overlay.overlay
            languageSettings: typeof uiLanguage !== "undefined" ? uiLanguage : null
            backend: window.backend
        }
    }

    Loader {
        id: magicPanel
        active: Qt.platform.os === "windows"
        sourceComponent: MagicDialog { parent: Overlay.overlay }
    }
    onBackendChanged: {
        if (magicPanel && magicPanel.item && magicPanel.item.visible)
            magicPanel.item.close()
    }

    footer: ToolBar {
        implicitHeight: 27
        leftPadding: 11
        rightPadding: 11
        background: Rectangle { color: window.panel }
        RowLayout {
            anchors.fill: parent
            Label { Layout.fillWidth: true; text: window.backend.status; elide: Text.ElideRight; font.pixelSize: 12; color: window.muted }
            Label { text: qsTr("%1 fps").arg(Number(window.backend.fps.toFixed(3))); color: window.muted; font.pixelSize: 12 }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? 36 : 0
            visible: window.sessions !== null
            color: window.panel
            RowLayout {
                anchors { fill: parent; leftMargin: 7; rightMargin: 7 }
                spacing: 6
                Flickable {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    flickableDirection: Flickable.HorizontalFlick
                    contentWidth: row.implicitWidth
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                    Row {
                        id: row
                        spacing: 4
                        Repeater {
                            model: window.sessions ? window.sessions.tabs : []
                            delegate: Rectangle {
                                id: tab
                                required property int index
                                required property var modelData
                                readonly property bool selected: window.sessions.currentIndex === index
                                objectName: "workspaceTab_" + index
                                width: Math.min(228, Math.max(108, caption.implicitWidth + 44))
                                height: 32
                                radius: 4
                                color: selected ? window.raised : window.panel
                                border.color: selected ? window.stroke : "transparent"
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: window.sessions.selectTab(tab.index)
                                }
                                Label {
                                    id: caption
                                    anchors { left: parent.left; leftMargin: 7; right: closeTab.left; rightMargin: 4;
                                              verticalCenter: parent.verticalCenter }
                                    text: tab.modelData.title + (tab.modelData.dirty ? " *" : "")
                                    elide: Text.ElideMiddle
                                    color: tab.selected ? window.ink : window.muted
                                    font.pixelSize: 12
                                }
                                ToolButton {
                                    id: closeTab
                                    anchors { right: parent.right; rightMargin: 2; verticalCenter: parent.verticalCenter }
                                    width: 27
                                    height: 26
                                    text: "×"
                                    enabled: !tab.modelData.importing
                                    Accessible.name: qsTr("Close %1").arg(tab.modelData.title)
                                    onClicked: {
                                        if (!tab.modelData.dirty) {
                                            const view = tab.modelData.viewIdentity
                                            if (window.sessions.closeTab(tab.index)) {
                                                delete window.savedViewports[view]
                                                delete window.savedMediaFolders[view]
                                            }
                                            return
                                        }
                                        window.sessions.selectTab(tab.index)
                                        window.requestChange("closeTab")
                                    }
                                }
                            }
                        }
                    }
                }
                ToolButton {
                    text: "+"
                    Accessible.name: qsTr("New Tab")
                    onClicked: window.sessions.newTab()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 210
            spacing: 0
            Rectangle {
                Layout.preferredWidth: window.width >= 1100 ? 245 : 203
                Layout.fillHeight: true
                color: window.panel
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 9
                    spacing: 6
                    RowLayout {
                        spacing: 4
                        ToolButton {
                            text: "‹"
                            visible: window.libraryFolder !== ""
                            Layout.preferredWidth: 26
                            Layout.preferredHeight: 26
                            Accessible.name: qsTr("Parent media folder")
                            onClicked: window.openLibraryFolder(window.libraryFolder.slice(0, window.libraryFolder.lastIndexOf("/")))
                        }
                        PanelTitle {
                            text: window.libraryFolder
                                ? window.libraryFolder.split("/").pop() || window.libraryFolder : qsTr("Media")
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                        }
                        Label {
                            visible: window.libraryFolder === ""
                            text: window.backend.assets.length === 1 ? qsTr("1 item")
                                : qsTr("%1 items").arg(window.backend.assets.length)
                            color: window.muted
                            font.pixelSize: 12
                        }
                        ToolButton {
                            text: "⋯"
                            Layout.preferredWidth: 26
                            Layout.preferredHeight: 26
                            Accessible.name: qsTr("Media actions")
                            onClicked: mediaMenu.openFor(window.selectedMedia || window.backend.mediaFolders.find(
                                folder => folder.path === window.libraryFolder))
                        }
                    }
                    TextField {
                        id: search
                        objectName: "mediaSearch"
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        selectByMouse: true
                        placeholderText: qsTr("Search media")
                        font.pixelSize: 13
                        background: Rectangle {
                            radius: 5
                            color: window.raised
                            border.color: search.activeFocus ? window.accent : window.stroke
                        }
                    }
                    ListView {
                        id: library
                        objectName: "mediaList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.minimumHeight: 48
                        clip: true
                        spacing: 2
                        ScrollBar.vertical: ScrollBar {}
                        model: {
                            if (search.text.length)
                                window.backend.sceneIndexRevision
                            return window.backend.assets.length || window.backend.mediaFolders.length
                                ? window.backend.mediaEntries(window.libraryFolder, search.text) : []
                        }
                        delegate: ItemDelegate {
                            id: assetRow
                            required property var modelData
                            readonly property bool isFolder: modelData.kind === "folder"
                            readonly property bool picked: !isFolder && window.backend.selectedAssetId === modelData.id
                            objectName: isFolder ? "mediaFolder_" + modelData.name : "asset_" + modelData.id
                            width: ListView.view.width
                            implicitHeight: 48
                            hoverEnabled: true
                            Accessible.name: modelData.name
                            background: Rectangle {
                                radius: 4
                                color: assetRow.picked ? "#30302d" : assetRow.hovered ? "#222221" : "transparent"
                                border.width: assetRow.visualFocus ? 1 : 0
                                border.color: window.accent
                            }
                            contentItem: ColumnLayout {
                                spacing: 2
                                Label {
                                    text: assetRow.modelData.name
                                    Layout.fillWidth: true
                                    elide: Text.ElideRight
                                    color: window.ink
                                    font.pixelSize: 13
                                }
                                Label {
                                    text: (assetRow.modelData.offline ? qsTr("Offline") + "  ·  " : "")
                                        + (assetRow.isFolder ? qsTr("Folder") : window.kindLabel(assetRow.modelData.kind))
                                        + (assetRow.isFolder || assetRow.modelData.kind === "image"
                                           ? "" : "  ·  " + window.shortTime(assetRow.modelData.duration))
                                    Layout.fillWidth: true
                                    elide: Text.ElideRight
                                    color: assetRow.modelData.offline ? "#f3ad74" : window.muted
                                    font.pixelSize: 11
                                }
                            }
                            onClicked: {
                                if (isFolder)
                                    window.openLibraryFolder(modelData.path)
                                else
                                    window.backend.selectAsset(modelData.id)
                            }
                            onDoubleClicked: {
                                if (!isFolder)
                                    window.place(modelData.id)
                            }
                            TapHandler {
                                acceptedButtons: Qt.RightButton
                                onTapped: mediaMenu.openFor(assetRow.modelData)
                            }
                            ToolTip.visible: hovered
                            ToolTip.delay: 800
                            ToolTip.text: modelData.path
                        }
                        Label {
                            anchors { top: parent.top; topMargin: 13; left: parent.left; right: parent.right }
                            visible: library.count === 0
                            wrapMode: Text.WordWrap
                            text: window.backend.importing ? qsTr("Reading media…")
                                  : search.text.length > 0 ? qsTr("No matching media") : qsTr("Import a video, image, or audio file to start.")
                            color: window.muted
                            font.pixelSize: 13
                        }
                    }
                    CommandButton {
                        Layout.fillWidth: true
                        text: qsTr("Place at Playhead")
                        enabled: window.selectedMedia !== null && !window.backend.importing
                        onClicked: window.place(window.backend.selectedAssetId)
                    }
                }
            }
            Rectangle { Layout.preferredWidth: 1; Layout.fillHeight: true; color: window.stroke }
            ColumnLayout {
                Layout.fillHeight: true
                Layout.fillWidth: true
                spacing: 0
                RowLayout {
                    visible: window.viewingSource
                    Layout.fillWidth: true
                    Layout.leftMargin: 12
                    Layout.rightMargin: 12
                    spacing: 8
                    PanelTitle {
                        Layout.fillWidth: true
                        text: window.viewingSource ? window.sourceViewer.title : ""
                        elide: Text.ElideRight
                    }
                    CommandButton {
                        objectName: "returnToTimelineButton"
                        Layout.preferredHeight: 40
                        text: qsTr("Return to Timeline")
                        onClicked: window.sourceViewer.close()
                    }
                }
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumWidth: 220
                    Image {
                        id: preview
                        objectName: "timelinePreview"
                        anchors { fill: parent; margins: 11 }
                        source: window.viewingSource ? window.sourceViewer.previewSource : window.backend.previewSource
                        cache: false
                        asynchronous: false
                        fillMode: Image.PreserveAspectFit
                    }
                    Label {
                        anchors.centerIn: parent
                        width: Math.max(0, parent.width - 24)
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        visible: preview.status === Image.Null && (window.viewingSource || window.backend.duration === 0)
                        text: window.viewingSource ? (window.sourceViewer.status || qsTr("Loading source…"))
                                                  : qsTr("Timeline preview")
                        color: window.muted
                        font.pixelSize: 14
                    }
                }
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 49
                    color: window.panel
                    RowLayout {
                        anchors { fill: parent; leftMargin: 12; rightMargin: 12 }
                        spacing: 8
                        FrameClock { text: window.timecode(window.viewerDisplayTime, window.viewerFps); color: window.ink; font.pixelSize: 16 }
                        FrameClock { text: "/ " + window.timecode(window.viewerDuration, window.viewerFps); visible: window.width >= 970 }
                        Slider {
                            id: sourcePosition
                            objectName: "sourcePosition"
                            visible: window.viewingSource && window.viewerCanPlay
                            Layout.fillWidth: true
                            Layout.preferredHeight: 40
                            from: 0
                            to: window.viewerDuration
                            Accessible.name: qsTr("Source position")
                            onMoved: { if (window.viewingSource) window.sourceViewer.seek(value) }
                            Binding {
                                target: sourcePosition
                                property: "value"
                                value: window.viewerTime
                                when: !sourcePosition.pressed
                            }
                        }
                        Item { visible: !sourcePosition.visible; Layout.fillWidth: true }
                        CommandButton {
                            text: qsTr("Prev Frame")
                            enabled: window.viewerCanPlay && window.viewerTime > 0
                            onClicked: window.stepViewer(-1)
                        }
                        CommandButton {
                            objectName: "playButton"
                            text: window.viewerPlaying ? qsTr("Pause") : qsTr("Play")
                            prominent: true
                            enabled: window.viewerCanPlay
                            onClicked: window.toggleViewerPlayback()
                        }
                        CommandButton {
                            text: qsTr("Next Frame")
                            enabled: window.viewerCanPlay && window.viewerTime < window.viewerDuration
                            onClicked: window.stepViewer(1)
                        }
                        Item { visible: !sourcePosition.visible; Layout.fillWidth: true }
                        Label {
                            visible: !window.viewingSource && window.backend.playing && window.backend.previewIsProxy
                            text: window.backend.previewIsRendered ? qsTr("Rendered Preview") : qsTr("Proxy")
                            color: window.muted
                            Accessible.name: window.backend.previewIsRendered ? qsTr("Rendered playback preview") : qsTr("Proxy playback")
                        }
                        Row {
                            visible: !window.viewingSource
                            spacing: 2
                            LevelMeter {
                                objectName: "masterLeftMeter"
                                theme: window
                                width: 4
                                height: 24
                                reading: window.backend.audioMeters.left
                                label: qsTr("Output level, left")
                            }
                            LevelMeter {
                                objectName: "masterRightMeter"
                                theme: window
                                width: 4
                                height: 24
                                reading: window.backend.audioMeters.right
                                label: qsTr("Output level, right")
                            }
                        }
                    }
                }
            }
            Rectangle { Layout.preferredWidth: 1; Layout.fillHeight: true; color: window.stroke; visible: inspector.visible }
            Rectangle {
                id: inspector
                Layout.preferredWidth: 211
                Layout.fillHeight: true
                visible: window.width >= 1120
                color: window.panel
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 10
                    PanelTitle {
                        Layout.fillWidth: true
                        text: window.selection === null ? qsTr("Sequence") : window.selection.clip.name
                        elide: Text.ElideRight
                    }
                    Label {
                        Layout.fillWidth: true
                        text: window.selection === null ? qsTr("Select a clip to inspect its timing.")
                            : window.kindLabel(window.selection.clip.kind) + "  ·  " + window.selection.track.label
                        color: window.muted
                        wrapMode: Text.WordWrap
                        font.pixelSize: 13
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 12
                        rowSpacing: 8
                        Repeater {
                            model: {
                                const item = window.selection
                                if (item === null)
                                    return [qsTr("Frame rate"), qsTr("%1 fps").arg(Number(window.backend.fps.toFixed(3))),
                                            qsTr("Length"), window.timecode(window.backend.duration)]
                                return [qsTr("Start"), window.timecode(item.clip.start),
                                        qsTr("End"), window.timecode(item.clip.start + item.clip.duration),
                                        qsTr("Length"), window.timecode(item.clip.duration)]
                            }
                            delegate: Label {
                                required property int index
                                required property string modelData
                                text: modelData
                                color: index % 2 ? window.ink : window.muted
                                font.pixelSize: 12
                                font.family: index % 2 ? "Consolas" : window.font.family
                            }
                        }
                    }
                    CommandButton {
                        Layout.fillWidth: true
                        visible: window.selection !== null
                        action: propertiesAction
                    }
                    Item { Layout.fillHeight: true }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: window.stroke }
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 43
            color: window.panel
            RowLayout {
                anchors { fill: parent; leftMargin: 9; rightMargin: 9 }
                spacing: 6
                CommandButton { action: undoAction }
                CommandButton { action: redoAction }
                Rectangle { Layout.preferredWidth: 1; Layout.preferredHeight: 20; color: window.stroke }
                CommandButton { action: splitAction }
                CommandButton { action: removeAction }
                CommandButton { action: markerAction }
                Item { Layout.fillWidth: true }
                CommandButton { text: "−"; Accessible.name: qsTr("Zoom timeline out"); onClicked: timeline.zoom(1 / 1.35) }
                CommandButton { text: qsTr("Fit"); onClicked: timeline.fit() }
                CommandButton { text: "+"; Accessible.name: qsTr("Zoom timeline in"); onClicked: timeline.zoom(1.35) }
            }
        }
        Timeline {
            id: timeline
            theme: window
            backend: window.backend
            allowSkimming: window.active && window.editingShortcuts && !window.viewingSource
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(173, Math.min(313, window.height * 0.40 - 43))
        }
    }

    NativeDialogs.FileDialog {
        id: openDialog
        title: qsTr("Open Project")
        nameFilters: [qsTr("Editroom projects (*.room *.cutplay)"), qsTr("All files (*)")]
        onAccepted: window.requestChange("open", selectedFile)
    }
    NativeDialogs.FileDialog {
        id: saveAsDialog
        title: qsTr("Save Project")
        fileMode: NativeDialogs.FileDialog.SaveFile
        nameFilters: [qsTr("Editroom project (*.room)")]
        defaultSuffix: "room"
        onAccepted: window.saveThenContinue(selectedFile)
        onRejected: window.pendingCommand = ""
    }
    NativeDialogs.FileDialog {
        id: importDialog
        title: qsTr("Import Media")
        fileMode: NativeDialogs.FileDialog.OpenFiles
        onAccepted: window.backend.importMedia(selectedFiles)
    }
    NativeDialogs.FolderDialog {
        id: folderDialog
        title: qsTr("Import Folder")
        onAccepted: window.backend.importMedia([selectedFolder])
    }

    Menu {
        id: mediaMenu
        property var entry: null
        property var controller: null
        function openFor(item) {
            controller = window.backend
            entry = item || null
            popup()
        }
        MenuItem {
            text: qsTr("Refresh Linked Folders")
            enabled: mediaMenu.controller !== null && mediaMenu.controller.mediaFolders.length > 0
            onTriggered: mediaMenu.controller.refreshMedia()
        }
        MenuItem {
            text: qsTr("Preview Source")
            enabled: mediaMenu.controller !== null && mediaMenu.entry !== null
                && mediaMenu.entry.kind !== "folder" && mediaMenu.controller.sourcePreview !== null
            onTriggered: mediaMenu.controller.openSourcePreview(mediaMenu.entry.id)
        }
        MenuItem {
            text: qsTr("Reload from Disk")
            enabled: mediaMenu.controller !== null && mediaMenu.entry !== null
                && mediaMenu.entry.kind !== "folder" && !mediaMenu.controller.importing
            onTriggered: mediaMenu.controller.reloadMedia(mediaMenu.entry.id)
        }
        MenuItem {
            text: qsTr("Relink Media…")
            enabled: mediaMenu.controller !== null && mediaMenu.entry !== null
                && mediaMenu.entry.kind !== "folder" && !mediaMenu.controller.importing
            onTriggered: {
                relinkAssetDialog.controller = mediaMenu.controller
                relinkAssetDialog.assetId = mediaMenu.entry.id
                relinkAssetDialog.open()
            }
        }
        MenuItem {
            text: qsTr("Relink Folder…")
            enabled: mediaMenu.controller !== null && mediaMenu.entry !== null
                && mediaMenu.entry.linked === true && !mediaMenu.controller.importing
            onTriggered: {
                relinkFolderDialog.controller = mediaMenu.controller
                relinkFolderDialog.previousPath = mediaMenu.entry.path
                relinkFolderDialog.open()
            }
        }
        MenuItem {
            text: qsTr("Show in File Manager")
            enabled: mediaMenu.controller !== null && mediaMenu.entry !== null
            onTriggered: mediaMenu.controller.revealMedia(mediaMenu.entry.path)
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Remove from Project…")
            enabled: mediaMenu.controller !== null && mediaMenu.entry !== null && !mediaMenu.controller.importing
            onTriggered: {
                const id = mediaMenu.entry.id || ""
                const folder = id ? "" : mediaMenu.entry.path
                const uses = mediaMenu.controller.mediaUses(id, folder)
                if (!uses) {
                    mediaMenu.controller.removeMedia(id, folder)
                } else {
                    removeMediaDialog.controller = mediaMenu.controller
                    removeMediaDialog.assetId = id
                    removeMediaDialog.folder = folder
                    removeMediaDialog.uses = uses
                    removeMediaDialog.open()
                }
            }
        }
    }
    NativeDialogs.FileDialog {
        id: relinkAssetDialog
        property var controller: null
        property string assetId: ""
        title: qsTr("Choose Replacement Media")
        onAccepted: { if (controller) controller.relinkMedia(assetId, selectedFile) }
    }
    NativeDialogs.FolderDialog {
        id: relinkFolderDialog
        property var controller: null
        property string previousPath: ""
        title: qsTr("Choose Replacement Folder")
        onAccepted: { if (controller) controller.relinkMediaFolder(previousPath, selectedFolder) }
    }
    Dialog {
        id: removeMediaDialog
        property var controller: null
        property string assetId: ""
        property string folder: ""
        property int uses: 0
        anchors.centerIn: parent
        modal: true
        title: qsTr("Remove Media from Project?")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: { if (controller) controller.removeMedia(assetId, folder) }
        Label { text: qsTr("%n timeline clip(s) will also be removed.", "", removeMediaDialog.uses) }
    }

    Dialog {
        id: unsaved
        anchors.centerIn: parent
        modal: true
        title: qsTr("Save changes?")
        width: 390
        closePolicy: Popup.CloseOnEscape
        onRejected: window.pendingCommand = ""
        Label {
            width: parent.width
            text: qsTr("Save changes to %1 before continuing.").arg(window.backend.title)
            wrapMode: Text.WordWrap
        }
        footer: DialogButtonBox {
            CommandButton {
                text: qsTr("Discard")
                DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole
                onClicked: {
                    unsaved.close()
                    window.executePending()
                }
            }
            CommandButton {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: {
                    window.pendingCommand = ""
                    unsaved.close()
                }
            }
            CommandButton {
                text: qsTr("Save")
                prominent: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                onClicked: {
                    unsaved.close()
                    window.saveCurrent()
                }
            }
        }
    }
    ExportDialog {
        id: exportOptions
        objectName: "exportDialog"
        backend: window.backend
    }
    ExportQueueDialog {
        id: exports
        objectName: "exportQueueDialog"
        queue: window.backend.exportQueue
    }
    Dialog {
        id: closeExports
        anchors.centerIn: parent
        modal: true
        width: 390
        title: qsTr("Cancel outstanding exports?")
        contentItem: Label {
            wrapMode: Text.WordWrap
            text: qsTr("Closing Editroom cancels the active export and the jobs still waiting.")
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Keep Editing")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            Button {
                text: qsTr("Cancel Exports and Close")
                DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole
                onClicked: {
                    closeExports.close()
                    window.backend.discardRecovery()
                    window.allowClosing = true
                    window.close()
                }
            }
        }
    }
    Dialog {
        id: quitWorkspace
        anchors.centerIn: parent
        modal: true
        width: 420
        title: qsTr("Close Editroom?")
        contentItem: Label {
            width: parent.width
            wrapMode: Text.WordWrap
            text: window.backend.exporting
                ? qsTr("Edits in all tabs will be kept for reopening. Unfinished exports will be cancelled.")
                : qsTr("Edits in all tabs will be kept for reopening.")
        }
        footer: DialogButtonBox {
            Button { text: qsTr("Keep Editing"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button {
                text: qsTr("Keep Changes and Quit")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: {
                    quitWorkspace.close()
                    if (window.sessions.prepareQuit()) {
                        window.allowClosing = true
                        window.close()
                    }
                }
            }
        }
    }
    ClipProperties {
        id: clipProperties
        objectName: "clipPropertiesDialog"
        backend: window.backend
    }
    CaptionsDialog {
        id: captionsDialog
        objectName: "captionsDialog"
        backend: window.backend
    }
    SequenceDialog {
        id: sequenceSettings
        objectName: "sequenceDialog"
        backend: window.backend
        selectedMedia: window.selectedMedia
    }
    Loader {
        id: updatePanel
        active: window.updateManager !== null
        sourceComponent: UpdatesDialog {
            objectName: "updatesDialog"
            parent: Overlay.overlay
            manager: window.updateManager
        }
    }
    Connections {
        target: window.updateManager
        function onUpdateFound() {
            if (updatePanel.item && !unsaved.opened && !clipProperties.opened && !exportOptions.opened
                && !exports.opened && !closeExports.opened)
                updatePanel.item.open()
        }
    }
}
