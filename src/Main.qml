import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1040
    height: 720
    minimumWidth: 640
    minimumHeight: 460
    visible: true
    title: "Omadrive"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property bool searching: backend.query.trim() !== ""
    readonly property bool popupOpen: help.opened || confirm.opened || conflictsDialog.opened || accountDialog.opened || menu.opened
    // The list has the keyboard: its single-key commands are live. (focus,
    // not activeFocus, so they follow the item even while the window is
    // briefly inactive.)
    readonly property bool browsing: win.view.focus && !popupOpen && !culling
    readonly property bool typing: search.focus && !popupOpen && !culling
    // Stack View is open, and has the keyboard to itself.
    readonly property bool culling: backend.stack.opened
    readonly property color mutedText: theme.colors.light_foreground || theme.foreground
    property string noticeText: ""

    // Files lists the folder; Preview shows it as thumbnails, tileSize wide.
    property bool previewMode: false
    property int tileSize: 192
    readonly property int minTileSize: 96
    readonly property int maxTileSize: 384
    readonly property Item view: previewMode ? grid : list
    // How far Up and Down move: a row of tiles in the grid.
    readonly property int stepRows: previewMode ? grid.columns : 1
    // Kept in ~/.config/omadrive/view.conf. (Named, since Settings would
    // otherwise want an organization, which would move the app's data.)
    Settings {
        location: StandardPaths.writableLocation(StandardPaths.AppConfigLocation) + "/view.conf"
        category: "view"
        property alias previewMode: win.previewMode
        property alias tileSize: win.tileSize
    }

    // Files lists every photo; Preview shows a stack as its best one.
    onPreviewModeChanged: backend.showStacks(previewMode)
    Component.onCompleted: { backend.stack.close(); backend.showStacks(previewMode) }

    onActiveChanged: backend.setActive(active)

    function fmtSize(bytes) { return Qt.locale(translator.language).formattedDataSize(bytes) }
    function fmtDate(ms) {
        return ms > 0 ? new Date(ms).toLocaleString(Qt.locale(translator.language), Locale.ShortFormat) : ""
    }
    function stateText(state) {
        switch (state) {
        case "synced": return qsTr("Synced")
        case "pending": return qsTr("Syncing")
        case "partial": return qsTr("Partly synced")
        case "conflict": return qsTr("Conflict")
        }
        return ""
    }
    function stateColor(state) {
        switch (state) {
        case "synced": return theme.colors.green || theme.accent
        case "pending": return theme.colors.yellow || theme.accent
        case "partial": return theme.colors.green || theme.accent
        case "conflict": return theme.colors.red || theme.accent
        }
        return "transparent"
    }
    function notify(text) { noticeText = text; noticeTimer.restart() }
    // Q: started in the background, the window closes and syncing goes on;
    // otherwise Omadrive quits.
    function quitOrClose() { backend.keepsRunning ? win.close() : Qt.quit() }
    // What `omadrive --conflicts` (and the bar widget) opens on.
    function showConflicts() {
        if (backend.conflicts.length > 0)
            conflictsDialog.open()
    }

    function focusSearch() { search.forceActiveFocus(); search.selectAll() }
    // Gives the keyboard back once a dialog closes.
    function focusMain() { culling ? stackPane.forceActiveFocus() : win.view.forceActiveFocus() }

    // Enter: a stack opens in Stack View, anything else as it always has.
    function openRow(row) {
        if (previewMode && grid.itemAtIndex(row) && grid.itemAtIndex(row).stackCount > 1)
            openStack(row)
        else
            select(backend.open(row))
    }
    // V: Stack View on the selected photo, stacked or not.
    function openStack(row) {
        if (backend.openStack(row))
            stackPane.forceActiveFocus()
        else
            notify(qsTr("Stack View is for photos"))
    }
    function closeStack() {
        backend.stack.close()
        win.view.forceActiveFocus()
        // Laid out first, as a changed stack may have refilled the grid.
        Qt.callLater(function() {
            select(backend.stackRow())
            if (previewMode)
                reportPreviewView(false)
        })
    }
    function focusList(row) {
        if (win.view.count === 0)
            return
        win.view.currentIndex = Math.max(0, Math.min(row === undefined ? 0 : row, win.view.count - 1))
        win.view.forceActiveFocus()
    }
    function select(row) {
        if (row < 0)
            return
        win.view.currentIndex = Math.min(row, win.view.count - 1)
        win.view.positionViewAtIndex(win.view.currentIndex, ListView.Contain)
    }
    function move(by) {
        if (win.view.count === 0)
            return
        // Up from the top row, or back from the first item, is the search bar.
        if (by < 0 && (win.view.currentIndex === 0 || (by <= -stepRows && win.view.currentIndex < stepRows))) {
            focusSearch()
            return
        }
        select(Math.max(0, Math.min(win.view.currentIndex + by, win.view.count - 1)))
    }
    readonly property int pageRows: previewMode ? Math.max(1, Math.floor(grid.height / grid.cellHeight)) * grid.columns
                                                : Math.max(1, Math.floor(list.height / 44) - 1)

    // P: between the list and the thumbnails, keeping the selection.
    function setPreviewMode(on) {
        if (on === previewMode)
            return
        const hadKeyboard = win.view.focus
        // A stack is one tile but many rows, so the selection's row changes.
        const row = backend.showStacks(on)
        previewMode = on
        if (!on)
            backend.stopPreviews()
        Qt.callLater(function() {
            if (row >= 0 && win.view.count > 0) {
                win.view.currentIndex = Math.min(row, win.view.count - 1)
                backend.currentRow = win.view.currentIndex
                win.view.positionViewAtIndex(win.view.currentIndex, ListView.Contain)
            }
            if (hadKeyboard)
                win.view.forceActiveFocus()
        })
        if (on)
            grid.refill()
    }
    function resizeTiles(by) {
        tileSize = Math.max(minTileSize, Math.min(maxTileSize, tileSize + by))
    }

    // Tells the backend which tiles are on screen and which are the two rows
    // either side, for it to load in that order. scrolled: the view moved
    // under the user's hand, so new tiles wait a moment before loading.
    function reportPreviewView(scrolled) {
        if (!previewMode || grid.count === 0) {
            backend.stopPreviews()
            return
        }
        const columns = grid.columns
        const top = grid.contentY - grid.originY
        const firstRow = Math.max(0, Math.floor(top / grid.cellHeight))
        const lastRow = Math.max(firstRow, Math.floor((top + grid.height - 1) / grid.cellHeight))
        backend.previewTileSize(Math.round(grid.cellWidth * Screen.devicePixelRatio))
        backend.previewView(firstRow * columns, (lastRow + 1) * columns - 1,
                            (firstRow - 2) * columns, (lastRow + 3) * columns - 1, scrolled)
    }

    function ask(title, text, acceptText, action) {
        confirm.title = title
        confirm.text = text
        confirm.acceptText = acceptText
        confirm.action = action
        confirm.open()
    }

    // S: start or stop syncing the selected file or folder.
    function toggleSync() {
        const row = win.view.currentIndex
        const d = backend.describe(row)
        if (d.name === undefined)
            return
        if (d.via !== "") {
            notify(qsTr("%1 syncs as part of %2. Select that folder to stop syncing it.").arg(d.name).arg(d.via))
            return
        }
        if (d.synced) {
            ask(qsTr("Stop syncing %1?").arg(d.name),
                d.localFiles > 0
                    ? qsTr("Unsync and delete %Ln local files in %1? Deleted files go to the trash; OneDrive keeps its copies.", "", d.localFiles).arg(d.localDisplay)
                    : qsTr("Nothing is on this computer yet; OneDrive keeps its copies."),
                qsTr("Unsync"),
                function() { backend.setSynced(row, false) })
        } else {
            ask(qsTr("Sync %1?").arg(d.name),
                d.dir ? qsTr("Keep %Ln files (%2) in step with OneDrive in %1.", "", d.files).arg(d.localDisplay).arg(d.sizeText)
                      : qsTr("Keep this file (%1) in step with OneDrive at %2.").arg(d.sizeText).arg(d.localDisplay),
                qsTr("Sync"),
                function() { backend.setSynced(row, true) })
        }
    }

    // D: download a copy to ~/Downloads, asking first when it is a lot.
    function download() {
        const row = win.view.currentIndex
        const d = backend.describe(row)
        if (d.name === undefined)
            return
        if (d.dir && (d.files > 12 || d.bytes > 100 * 1024 * 1024))
            ask(qsTr("Download %1?").arg(d.name),
                qsTr("Download %Ln files (%1) to Downloads?", "", d.files).arg(d.sizeText),
                qsTr("Download"),
                function() { backend.download(row) })
        else
            backend.download(row)
    }

    Connections {
        target: backend
        function onNotice(text) { win.notify(text) }
    }
    Timer { id: noticeTimer; interval: 6000; onTriggered: win.noticeText = "" }

    // Everywhere.
    Shortcut { sequence: "Ctrl+Q"; onActivated: win.quitOrClose() }
    Shortcut { sequence: "F1"; enabled: !win.culling; onActivated: help.opened ? help.close() : help.open() }
    // F10 opens the menu, as on most desktops.
    Shortcut { sequence: "F10"; enabled: !win.popupOpen && !win.culling; onActivated: menu.open() }
    Shortcut { sequence: "Ctrl+L"; enabled: !win.popupOpen && !win.culling; onActivated: win.focusSearch() }
    Shortcut { sequence: "Ctrl+R"; enabled: !win.popupOpen; onActivated: backend.syncNow() }

    // In the search bar.
    Shortcut { sequence: "Down"; enabled: win.typing; onActivated: win.focusList(0) }
    Shortcut { sequence: "Return"; enabled: win.typing; onActivated: win.focusList(0) }
    Shortcut { sequence: "Enter"; enabled: win.typing; onActivated: win.focusList(0) }
    Shortcut { sequence: "Escape"; enabled: win.typing && search.text !== ""; onActivated: { search.clear(); backend.query = "" } }

    // In the list: moving, opening, and the commands.
    Shortcut { sequence: "Down"; enabled: win.browsing; onActivated: win.move(win.stepRows) }
    Shortcut { sequence: "Up"; enabled: win.browsing; onActivated: win.move(-win.stepRows) }
    Shortcut { sequence: "PgDown"; enabled: win.browsing; onActivated: win.move(win.pageRows) }
    Shortcut { sequence: "PgUp"; enabled: win.browsing; onActivated: win.move(-win.pageRows) }
    Shortcut { sequence: "Return"; enabled: win.browsing; onActivated: win.openRow(win.view.currentIndex) }
    Shortcut { sequence: "Enter"; enabled: win.browsing; onActivated: win.openRow(win.view.currentIndex) }
    Shortcut {
        sequence: "Right"
        enabled: win.browsing
        onActivated: win.previewMode ? win.move(1) : win.select(backend.open(win.view.currentIndex))
    }
    Shortcut {
        sequence: "Left"
        enabled: win.browsing && (win.previewMode || !win.searching)
        onActivated: win.previewMode ? win.move(-1) : win.select(backend.up())
    }
    Shortcut { sequence: "Backspace"; enabled: win.browsing && !win.searching; onActivated: win.select(backend.up()) }
    Shortcut { sequence: "Escape"; enabled: win.browsing; onActivated: win.focusSearch() }
    Shortcut { sequence: "S"; enabled: win.browsing; onActivated: win.toggleSync() }
    Shortcut { sequence: "D"; enabled: win.browsing; onActivated: win.download() }
    Shortcut { sequence: "C"; enabled: win.browsing && backend.conflicts.length > 0; onActivated: conflictsDialog.open() }
    Shortcut { sequence: "A"; enabled: win.browsing || (win.typing && backend.accounts.length === 0); onActivated: accountDialog.open() }
    Shortcut { sequence: "?"; enabled: win.browsing; onActivated: help.open() }
    Shortcut { sequence: "V"; enabled: win.browsing; onActivated: win.openStack(win.view.currentIndex) }
    Shortcut { sequence: "P"; enabled: win.browsing; onActivated: win.setPreviewMode(!win.previewMode) }
    Shortcut { sequence: "+"; enabled: win.browsing && win.previewMode; onActivated: win.resizeTiles(32) }
    Shortcut { sequence: "="; enabled: win.browsing && win.previewMode; onActivated: win.resizeTiles(32) }
    Shortcut { sequence: "-"; enabled: win.browsing && win.previewMode; onActivated: win.resizeTiles(-32) }
    Shortcut { sequence: "Q"; enabled: win.browsing; onActivated: win.quitOrClose() }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // The search bar, which has the keyboard when the window opens,
            // and the menu beside it.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 72
                color: theme.colors.dark_background || theme.background

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 20
                    anchors.rightMargin: 12
                    anchors.topMargin: 12
                    anchors.bottomMargin: 8
                    spacing: 8

                    TextField {
                        id: search
                        objectName: "search"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        focus: true
                        font.pixelSize: 18
                        // Room for the clear button inside the field, on the
                        // side mirroring puts it.
                        rightPadding: clearButton.visible && !win.rightToLeft ? 48 : 16
                        leftPadding: clearButton.visible && win.rightToLeft ? 48 : 16
                        placeholderText: backend.itemCount > 0
                            ? qsTr("Search %Ln files and folders", "", backend.itemCount)
                            : qsTr("Search")
                        Material.roundedScale: theme.radius
                        onTextEdited: backend.query = text
                        Connections {
                            target: backend
                            function onQueryChanged() { if (search.text !== backend.query) search.text = backend.query }
                        }
                        Component.onCompleted: { text = backend.query; forceActiveFocus() }

                        // An X that clears the search and leaves the keyboard here.
                        ToolButton {
                            id: clearButton
                            objectName: "clearButton"
                            visible: search.text !== ""
                            anchors.right: parent.right
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            width: 40
                            height: 40
                            focusPolicy: Qt.NoFocus
                            Material.roundedScale: theme.radius
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Clear the search")
                            onClicked: {
                                search.clear()
                                backend.query = ""
                                search.forceActiveFocus()
                            }
                            contentItem: Item {
                                Repeater {
                                    model: [45, -45]
                                    Rectangle {
                                        required property int modelData
                                        anchors.centerIn: parent
                                        width: 16
                                        height: 2
                                        radius: 1
                                        rotation: modelData
                                        color: clearButton.hovered ? theme.foreground : win.mutedText
                                    }
                                }
                            }
                        }
                    }

                    // The menu: accounts, conflicts, shortcuts, quit.
                    ToolButton {
                        id: menuButton
                        objectName: "menuButton"
                        Layout.preferredWidth: 44
                        Layout.preferredHeight: 44
                        Layout.alignment: Qt.AlignVCenter
                        Layout.topMargin: 4
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        ToolTip.visible: hovered && !menu.opened
                        ToolTip.text: qsTr("Menu")
                        onClicked: menu.opened ? menu.close() : menu.open()
                        contentItem: Item {
                            Column {
                                anchors.centerIn: parent
                                spacing: 3
                                Repeater {
                                    model: 3
                                    Rectangle {
                                        width: 4
                                        height: 4
                                        radius: 2
                                        color: menuButton.hovered || menu.opened ? theme.foreground : win.mutedText
                                    }
                                }
                            }
                        }

                        Menu {
                            id: menu
                            objectName: "menu"
                            y: menuButton.height
                            x: win.rightToLeft ? 0 : menuButton.width - width
                            Material.roundedScale: theme.radius
                            // Give the keyboard back, unless the item chosen
                            // opened a dialog that has it now.
                            onClosed: {
                                if (win.popupOpen)
                                    return
                                win.view.count > 0 && !search.focus ? win.view.forceActiveFocus() : search.forceActiveFocus()
                            }

                            MenuItem {
                                objectName: "menuAddAccount"
                                text: qsTr("Add an account")
                                onTriggered: accountDialog.open()
                            }
                            MenuItem {
                                objectName: "menuConflicts"
                                text: backend.conflicts.length > 0
                                    ? qsTr("Show %Ln conflicts", "", backend.conflicts.length)
                                    : qsTr("Show conflicts")
                                enabled: backend.conflicts.length > 0
                                onTriggered: conflictsDialog.open()
                            }
                            MenuItem {
                                objectName: "menuShortcuts"
                                text: qsTr("Show shortcuts")
                                onTriggered: help.open()
                            }
                            MenuSeparator { }
                            MenuItem {
                                objectName: "menuQuit"
                                text: backend.keepsRunning ? qsTr("Close the window") : qsTr("Quit")
                                onTriggered: win.quitOrClose()
                            }
                            // In the background, closing the window keeps the
                            // sync going; this is how to stop it.
                            MenuItem {
                                objectName: "menuStop"
                                visible: backend.keepsRunning
                                height: visible ? implicitHeight : 0
                                text: qsTr("Stop syncing and quit")
                                onTriggered: Qt.quit()
                            }
                        }
                    }
                }
            }

            // Where the list is: the folder's path, whose parts go there when
            // clicked, or how many results.
            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                Layout.leftMargin: 14
                Layout.rightMargin: 20
                spacing: 6

                Label {
                    objectName: "matches"
                    visible: win.searching
                    Layout.leftMargin: 6
                    Layout.fillWidth: true
                    color: win.mutedText
                    text: win.view.count >= 300 ? qsTr("The first %Ln matches", "", win.view.count)
                                            : qsTr("%Ln matches", "", win.view.count)
                }

                ListView {
                    id: crumbs
                    objectName: "crumbs"
                    visible: !win.searching
                    Layout.fillWidth: true
                    // A fixed height: filling it would make this whole row
                    // fill the window and squeeze the list out.
                    Layout.preferredHeight: 34
                    orientation: ListView.Horizontal
                    interactive: contentWidth > width
                    boundsBehavior: Flickable.StopAtBounds
                    clip: true
                    // Each crumb: its label and how deep it goes (-1 is the
                    // list of accounts, shown only with more than one).
                    model: {
                        const parts = []
                        if (backend.accounts.length > 1 || backend.crumbs.length === 0)
                            parts.push({ label: qsTr("Accounts"), depth: -1 })
                        for (let i = 0; i < backend.crumbs.length; ++i)
                            parts.push({ label: backend.crumbs[i], depth: i })
                        return parts
                    }
                    // A deep path keeps its end, where you are, in view.
                    onCountChanged: Qt.callLater(positionViewAtEnd)
                    onWidthChanged: Qt.callLater(positionViewAtEnd)

                    delegate: Row {
                        id: crumb
                        required property int index
                        required property var modelData
                        readonly property bool last: index === crumbs.count - 1
                        height: crumbs.height

                        Label {
                            visible: crumb.index > 0
                            anchors.verticalCenter: parent.verticalCenter
                            leftPadding: 2
                            rightPadding: 2
                            text: win.rightToLeft ? "‹" : "›"
                            color: win.mutedText
                        }
                        Label {
                            objectName: "crumb" + crumb.index
                            anchors.verticalCenter: parent.verticalCenter
                            leftPadding: 6
                            rightPadding: 6
                            topPadding: 4
                            bottomPadding: 4
                            text: crumb.modelData.label
                            color: crumb.last ? theme.foreground
                                 : crumbMouse.containsMouse ? theme.accent : win.mutedText
                            font.underline: !crumb.last && crumbMouse.containsMouse
                            background: Rectangle {
                                radius: Math.min(4, theme.radius)
                                color: !crumb.last && crumbMouse.containsMouse
                                    ? Qt.rgba(theme.colors.selection.r, theme.colors.selection.g, theme.colors.selection.b, 0.5)
                                    : "transparent"
                            }
                            MouseArea {
                                id: crumbMouse
                                anchors.fill: parent
                                enabled: !crumb.last
                                hoverEnabled: true
                                cursorShape: crumb.last ? Qt.ArrowCursor : Qt.PointingHandCursor
                                onClicked: {
                                    // Going there rebuilds the crumbs and with
                                    // them this delegate, so take what it needs
                                    // before it goes.
                                    const window = win
                                    const row = backend.goTo(crumb.modelData.depth)
                                    if (row >= 0)
                                        window.focusList(row)
                                }
                            }
                        }
                    }
                }

                Label {
                    visible: !win.browsing && win.view.count > 0 && !win.popupOpen
                    color: win.mutedText
                    font.pixelSize: 12
                    text: qsTr("↓ to browse")
                }

                // What opens Stack View, whenever a photo is selected.
                Label {
                    objectName: "stackHint"
                    visible: win.browsing && win.previewMode && grid.currentItem !== null && grid.currentItem.previewable
                    color: grid.currentItem && grid.currentItem.stackCount > 1 ? theme.accent : win.mutedText
                    font.pixelSize: 12
                    text: !grid.currentItem || grid.currentItem.stackCount < 2 ? qsTr("V: Stack View")
                        : grid.currentItem.stackCulled ? qsTr("↵ or V: open this stack")
                        : qsTr("↵ or V: pick the best of this stack")
                }

                // How big the thumbnails are, in Preview.
                Slider {
                    id: tileSlider
                    objectName: "tileSize"
                    visible: win.previewMode
                    Layout.preferredWidth: 130
                    Layout.maximumHeight: 34
                    focusPolicy: Qt.NoFocus
                    from: win.minTileSize
                    to: win.maxTileSize
                    stepSize: 16
                    value: win.tileSize
                    onMoved: win.tileSize = value
                    ToolTip.visible: hovered || pressed
                    ToolTip.text: qsTr("Preview size")
                }

                // Files or Preview: exactly one is on.
                Row {
                    spacing: 2
                    Repeater {
                        model: [
                            { name: "filesMode", label: qsTr("Files"), preview: false },
                            { name: "previewMode", label: qsTr("Preview"), preview: true }
                        ]
                        delegate: AbstractButton {
                            id: modeButton
                            required property var modelData
                            readonly property bool on: win.previewMode === modelData.preview
                            objectName: modelData.name
                            focusPolicy: Qt.NoFocus
                            checkable: false
                            checked: on
                            implicitWidth: modeLabel.implicitWidth + 24
                            implicitHeight: 26
                            onClicked: win.setPreviewMode(modelData.preview)
                            Accessible.role: Accessible.RadioButton
                            Accessible.name: modelData.label
                            background: Rectangle {
                                radius: Math.min(4, theme.radius)
                                color: modeButton.on ? theme.colors.selection
                                     : modeButton.hovered ? Qt.rgba(theme.colors.selection.r, theme.colors.selection.g, theme.colors.selection.b, 0.35)
                                     : "transparent"
                                border.width: 1
                                border.color: theme.colors.selection
                            }
                            contentItem: Label {
                                id: modeLabel
                                text: modeButton.modelData.label
                                font.pixelSize: 12
                                color: modeButton.on ? theme.foreground : win.mutedText
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: theme.colors.selection
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                ListView {
                    id: list
                    objectName: "list"
                    anchors.fill: parent
                    anchors.margins: 6
                    clip: true
                    visible: !win.previewMode
                    model: win.previewMode ? null : backend.entries
                    // Keys come through the Shortcuts above, so only the
                    // ones the list should answer do anything.
                    keyNavigationEnabled: false
                    highlightMoveDuration: 0
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { }
                    onCountChanged: if (currentIndex >= count) currentIndex = count - 1
                    onCurrentIndexChanged: if (!win.previewMode) backend.currentRow = currentIndex
                    Connections {
                        target: backend
                        function onReselect(row) { if (!win.previewMode) list.currentIndex = row }
                    }

                    delegate: Rectangle {
                        id: row
                        required property int index
                        required property string name
                        required property string folder
                        required property bool dir
                        required property double size
                        required property double mtime
                        required property string syncState
                        readonly property bool current: ListView.isCurrentItem
                        width: ListView.view.width
                        height: 44
                        radius: Math.min(4, theme.radius)
                        color: current && list.activeFocus ? theme.colors.selection
                             : current ? Qt.rgba(theme.colors.selection.r, theme.colors.selection.g, theme.colors.selection.b, 0.45)
                             : hover.hovered ? Qt.rgba(theme.colors.selection.r, theme.colors.selection.g, theme.colors.selection.b, 0.25)
                             : "transparent"

                        HoverHandler { id: hover }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: { list.currentIndex = row.index; list.forceActiveFocus() }
                            onDoubleClicked: win.select(backend.open(row.index))
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            anchors.rightMargin: 14
                            spacing: 14

                            EntryIcon {
                                dir: row.dir
                                color: row.dir ? theme.accent : win.mutedText
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0
                                Label {
                                    Layout.fillWidth: true
                                    text: row.name
                                    elide: Text.ElideMiddle
                                    font.pixelSize: 14
                                }
                                Label {
                                    Layout.fillWidth: true
                                    visible: win.searching && row.folder !== ""
                                    text: row.folder
                                    elide: Text.ElideMiddle
                                    font.pixelSize: 11
                                    color: win.mutedText
                                }
                            }
                            Label {
                                Layout.preferredWidth: 150
                                text: win.fmtDate(row.mtime)
                                color: win.mutedText
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                            Label {
                                Layout.preferredWidth: 80
                                horizontalAlignment: Text.AlignRight
                                text: win.fmtSize(row.size)
                                color: win.mutedText
                                font.pixelSize: 12
                            }
                            // Sync state: a dot and a word, or nothing.
                            RowLayout {
                                // A fixed width: a layout with a filling child
                                // fills too, and would share the name's space.
                                Layout.preferredWidth: 112
                                Layout.maximumWidth: 112
                                spacing: 6
                                opacity: row.syncState === "" ? 0 : 1
                                Rectangle {
                                    implicitWidth: 8
                                    implicitHeight: 8
                                    radius: 4
                                    color: row.syncState === "partial" ? "transparent" : win.stateColor(row.syncState)
                                    border.width: row.syncState === "partial" ? 1.5 : 0
                                    border.color: win.stateColor(row.syncState)
                                }
                                Label {
                                    Layout.preferredWidth: 98
                                    text: win.stateText(row.syncState)
                                    font.pixelSize: 12
                                    color: win.stateColor(row.syncState)
                                    elide: Text.ElideRight
                                }
                            }
                        }
                    }
                }

                // Preview: the folder as thumbnails. What loads, and when, is
                // the backend's: this tells it what is on screen.
                GridView {
                    id: grid
                    objectName: "grid"
                    anchors.fill: parent
                    anchors.margins: 6
                    visible: win.previewMode
                    clip: true
                    model: win.previewMode ? backend.entries : null
                    // As many tiles as fit at about tileSize, stretched to
                    // fill the width.
                    readonly property int columns: Math.max(1, Math.floor(width / (win.tileSize + 8)))
                    cellWidth: Math.floor(width / columns)
                    cellHeight: cellWidth + 26
                    keyNavigationEnabled: false
                    highlightMoveDuration: 0
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { }
                    // A wheel notch moves as many rows here as in the list,
                    // whose rows are 44 pixels.
                    readonly property real wheelGear: cellHeight / 44
                    Component.onCompleted: {
                        backend.gearWheel(grid)
                        if (win.previewMode)
                            refill()
                    }
                    // Set while the grid is filled anew (Preview turned on,
                    // another folder, a search), so its first tiles load at
                    // once; tiles scrolled into view after that wait.
                    property bool fresh: true
                    function refill() {
                        fresh = true
                        Qt.callLater(reportFresh)
                    }
                    function reportFresh() {
                        win.reportPreviewView(false)
                        fresh = false
                    }
                    onCountChanged: if (currentIndex >= count) currentIndex = count - 1
                    onCurrentIndexChanged: if (win.previewMode) backend.currentRow = currentIndex
                    onContentYChanged: win.reportPreviewView(!fresh)
                    onCellWidthChanged: Qt.callLater(win.reportPreviewView, true)
                    onHeightChanged: Qt.callLater(win.reportPreviewView, true)
                    Connections {
                        target: backend
                        function onReselect(row) { if (win.previewMode) grid.currentIndex = row }
                    }
                    Connections {
                        target: backend.entries
                        function onModelReset() { if (win.previewMode) grid.refill() }
                    }

                    delegate: Item {
                        id: tile
                        required property int index
                        required property string name
                        required property bool dir
                        required property bool previewable
                        required property string coarse
                        required property string sharp
                        required property string previewState
                        required property string syncState
                        required property int stackCount
                        required property bool stackCulled
                        readonly property bool stacked: stackCount > 1
                        readonly property bool current: GridView.isCurrentItem
                        width: GridView.view.cellWidth
                        height: GridView.view.cellHeight

                        HoverHandler { id: tileHover }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: { grid.currentIndex = tile.index; grid.forceActiveFocus() }
                            onDoubleClicked: win.openRow(tile.index)
                        }

                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 3
                            radius: Math.min(6, theme.radius)
                            color: tile.current && grid.activeFocus ? theme.colors.selection
                                 : tile.current ? Qt.rgba(theme.colors.selection.r, theme.colors.selection.g, theme.colors.selection.b, 0.45)
                                 : tileHover.hovered ? Qt.rgba(theme.colors.selection.r, theme.colors.selection.g, theme.colors.selection.b, 0.25)
                                 : "transparent"
                        }

                        // A stack shows the edges of the photos under the top
                        // one: bright while its best is still to be picked.
                        Repeater {
                            model: tile.stacked ? [8, 4] : []
                            Rectangle {
                                required property int modelData
                                x: frame.x + modelData
                                y: frame.y - modelData
                                width: frame.width
                                height: frame.height
                                radius: frame.radius
                                color: theme.colors.dark_background || Qt.darker(theme.background, 1.2)
                                border.width: tile.stackCulled ? 1 : 2
                                border.color: tile.stackCulled ? win.mutedText : theme.accent
                                opacity: tile.stackCulled ? 0.5 : 1
                            }
                        }

                        // The picture: the coarse thumbnail at once, the sharp
                        // one fading in over it when it comes.
                        Rectangle {
                            id: frame
                            x: 8
                            y: tile.stacked ? 16 : 8
                            width: parent.width - (tile.stacked ? 24 : 16)
                            height: parent.height - (tile.stacked ? 42 : 34)
                            border.width: tile.stacked && !tile.stackCulled ? 2 : 0
                            border.color: theme.accent
                            radius: Math.min(4, theme.radius)
                            color: theme.colors.dark_background || Qt.darker(theme.background, 1.2)
                            clip: true

                            EntryIcon {
                                anchors.centerIn: parent
                                visible: coarseImage.status !== Image.Ready && sharpImage.status !== Image.Ready
                                scale: Math.min(3, frame.width / 48)
                                dir: tile.dir
                                color: tile.dir ? theme.accent : win.mutedText
                                opacity: tile.dir ? 1 : 0.6
                            }
                            Image {
                                id: coarseImage
                                anchors.fill: parent
                                source: tile.coarse
                                fillMode: Image.PreserveAspectFit
                                asynchronous: true
                                smooth: true
                                visible: sharpImage.status !== Image.Ready
                            }
                            Image {
                                id: sharpImage
                                objectName: "sharp" + tile.index
                                anchors.fill: parent
                                source: tile.sharp
                                fillMode: Image.PreserveAspectFit
                                asynchronous: true
                                smooth: true
                                sourceSize: Qt.size(frame.width * Screen.devicePixelRatio, frame.height * Screen.devicePixelRatio)
                                opacity: status === Image.Ready ? 1 : 0
                                Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                            }
                        }

                        // How many are in the stack: solid with a question
                        // while undecided, quiet with a tick once picked.
                        Rectangle {
                            objectName: "stackBadge" + tile.index
                            visible: tile.stacked
                            anchors.right: frame.right
                            anchors.top: frame.top
                            anchors.margins: 6
                            width: stackLabel.implicitWidth + 14
                            height: 22
                            radius: Math.min(4, theme.radius)
                            color: tile.stackCulled ? Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.8) : theme.accent
                            Label {
                                id: stackLabel
                                anchors.centerIn: parent
                                text: tile.stackCulled ? "✓ " + tile.stackCount : tile.stackCount + " ?"
                                font.pixelSize: 13
                                font.bold: true
                                color: tile.stackCulled ? theme.foreground : theme.accentForeground
                            }
                            HoverHandler { id: badgeHover }
                            ToolTip.visible: badgeHover.hovered
                            ToolTip.text: tile.stackCulled ? qsTr("A stack of %Ln photos, with the best picked", "", tile.stackCount)
                                                           : qsTr("A stack of %Ln photos, with no best picked yet", "", tile.stackCount)
                        }

                        // The name, and what is under way for its picture.
                        RowLayout {
                            x: 10
                            y: frame.y + frame.height + 4
                            width: parent.width - 20
                            spacing: 6
                            Label {
                                Layout.fillWidth: true
                                text: tile.name
                                elide: Text.ElideMiddle
                                font.pixelSize: 12
                                color: tile.current ? theme.foreground : win.mutedText
                            }
                            // "I'm getting it": a grey spinner. "I'm working
                            // on enhancing": one in the accent colour.
                            BusyIndicator {
                                objectName: "previewState" + tile.index
                                readonly property string state: tile.previewState
                                visible: state === "loading" || state === "enhancing"
                                running: visible
                                padding: 0
                                Layout.preferredWidth: 14
                                Layout.preferredHeight: 14
                                Material.accent: state === "enhancing" ? theme.accent : win.mutedText
                                ToolTip.visible: tileHover.hovered && visible
                                ToolTip.text: state === "enhancing" ? qsTr("Sharpening the preview") : qsTr("Getting the preview")
                            }
                            Rectangle {
                                visible: tile.syncState !== ""
                                implicitWidth: 7
                                implicitHeight: 7
                                radius: 3.5
                                color: tile.syncState === "partial" ? "transparent" : win.stateColor(tile.syncState)
                                border.width: tile.syncState === "partial" ? 1.5 : 0
                                border.color: win.stateColor(tile.syncState)
                            }
                        }
                    }
                }

                // The empty states: what to do, never a blank pane.
                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 64, 520)
                    visible: win.view.count === 0
                    spacing: 12
                    Label {
                        objectName: "empty"
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        color: win.mutedText
                        font.pixelSize: 15
                        text: !backend.ready ? qsTr("Loading…")
                            : backend.problem !== "" && backend.accounts.length === 0 ? backend.problem
                            : backend.accounts.length === 0 ? qsTr("No OneDrive accounts yet. Press A to sign in to one; rclone opens your browser.")
                            : win.searching ? (backend.indexing ? qsTr("Nothing matches yet. The index is still being built.")
                                                                : qsTr("Nothing matches “%1”").arg(backend.query))
                            : backend.indexing || backend.itemCount === 0 ? qsTr("Indexing your OneDrive. Folders appear here as they're found, and search works as soon as they do.")
                            : qsTr("This folder is empty")
                    }
                    BusyIndicator {
                        Layout.alignment: Qt.AlignHCenter
                        visible: backend.ready && backend.accounts.length > 0 && backend.itemCount === 0
                        running: visible
                    }
                }
            }

            // The status bar: sync state, downloads, notices, and conflicts.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                color: theme.colors.dark_background || theme.background

                Rectangle {
                    anchors.top: parent.top
                    width: parent.width
                    height: 1
                    color: theme.colors.selection
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 14
                    anchors.rightMargin: 8
                    spacing: 14

                    BusyIndicator {
                        Layout.preferredWidth: 18
                        Layout.preferredHeight: 18
                        padding: 0
                        running: backend.busy
                        visible: backend.busy
                    }
                    Label {
                        objectName: "status"
                        text: backend.status
                        font.pixelSize: 12
                        color: win.mutedText
                        elide: Text.ElideRight
                        Layout.maximumWidth: parent.width * 0.45
                    }
                    Label {
                        visible: text !== ""
                        text: backend.downloadStatus
                        font.pixelSize: 12
                        color: win.mutedText
                        elide: Text.ElideRight
                        Layout.maximumWidth: parent.width * 0.3
                    }
                    Label {
                        objectName: "notice"
                        Layout.fillWidth: true
                        text: win.noticeText
                        font.pixelSize: 12
                        color: theme.foreground
                        elide: Text.ElideRight
                    }
                    Label {
                        visible: backend.accounts.length > 1
                        text: qsTr("%Ln accounts", "", backend.accounts.length)
                        font.pixelSize: 12
                        color: win.mutedText
                    }
                    // The conflict alert, in the lower right corner.
                    Button {
                        id: conflictButton
                        objectName: "conflictButton"
                        visible: backend.conflicts.length > 0
                        flat: true
                        focusPolicy: Qt.NoFocus
                        Layout.preferredHeight: 30
                        topInset: 2
                        bottomInset: 2
                        Material.roundedScale: theme.radius
                        text: qsTr("⚠ %Ln conflicts", "", backend.conflicts.length)
                        onClicked: conflictsDialog.open()
                        contentItem: Label {
                            text: conflictButton.text
                            font.pixelSize: 12
                            font.bold: true
                            color: theme.colors.red || theme.accent
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }
        }

        // Over everything but the status bar, which shows its notices.
        StackPane {
            id: stackPane
            anchors.fill: parent
            anchors.bottomMargin: 34
            visible: win.culling
            keysLive: !win.popupOpen
            mutedText: win.mutedText
            onExitRequested: win.closeStack()
            onMessage: (text) => win.notify(text)
        }
    }

    // ---- Dialogs ----------------------------------------------------------

    Dialog {
        id: confirm
        objectName: "confirm"
        property string text: ""
        property string acceptText: ""
        property var action: null
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onAccepted: if (action) action()
        onClosed: { action = null; win.focusMain() }

        Shortcut { sequence: "Return"; enabled: confirm.opened; onActivated: confirm.accept() }
        Shortcut { sequence: "Enter"; enabled: confirm.opened; onActivated: confirm.accept() }

        width: Math.min(win.width - 80, 480)

        ColumnLayout {
            width: parent.width
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Label {
                objectName: "confirmText"
                Layout.fillWidth: true
                text: confirm.text
                wrapMode: Text.Wrap
            }
        }

        footer: DialogButtonBox {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            background: Item { }
            Button {
                text: qsTr("Cancel")
                flat: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                Material.roundedScale: theme.radius
            }
            Button {
                id: acceptButton
                text: confirm.acceptText
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                Material.roundedScale: theme.radius
                // Inside a dialog Material draws a highlighted button in a
                // grey that reads as disabled; paint it in the accent.
                background: Rectangle {
                    implicitWidth: 88
                    implicitHeight: 36
                    radius: Math.min(4, theme.radius)
                    color: acceptButton.down ? Qt.darker(theme.accent, 1.15) : theme.accent
                }
                contentItem: Label {
                    text: acceptButton.text
                    font: acceptButton.font
                    color: theme.accentForeground
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }

    Dialog {
        id: conflictsDialog
        objectName: "conflicts"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("Conflicts")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onClosed: win.focusMain()
        onOpened: if (backend.conflicts.length === 0) close()

        Connections {
            target: backend
            function onConflictsChanged() { if (backend.conflicts.length === 0) conflictsDialog.close() }
        }

        // A fixed width: the long explanation would otherwise widen the
        // dialog past the window rather than wrap.
        width: Math.min(win.width - 80, 680)

        ColumnLayout {
            width: parent.width
            spacing: 6
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: win.mutedText
                text: qsTr("These files changed both here and on OneDrive since they last synced. Pick the copy to keep; the other goes to the trash here, or to the file's version history on OneDrive.")
            }

            ListView {
                id: conflictList
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 380)
                clip: true
                model: backend.conflicts
                spacing: 4
                ScrollBar.vertical: ScrollBar { }
                delegate: Rectangle {
                    id: conflictRow
                    required property int index
                    required property var modelData
                    readonly property bool localNewer: modelData.localTime >= modelData.remoteTime
                    width: ListView.view.width
                    implicitHeight: conflictColumn.implicitHeight + 20
                    radius: Math.min(4, theme.radius)
                    color: theme.colors.lighter_background || theme.colors.selection

                    ColumnLayout {
                        id: conflictColumn
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 4
                        Label {
                            Layout.fillWidth: true
                            text: conflictRow.modelData.name
                            font.bold: true
                            elide: Text.ElideMiddle
                        }
                        Label {
                            Layout.fillWidth: true
                            text: conflictRow.modelData.account + " › " + conflictRow.modelData.path.replace(/\//g, " › ")
                            font.pixelSize: 11
                            color: win.mutedText
                            elide: Text.ElideMiddle
                        }
                        GridLayout {
                            Layout.fillWidth: true
                            columns: 3
                            columnSpacing: 14
                            rowSpacing: 2
                            Label { Layout.preferredWidth: 130; text: qsTr("This computer"); color: win.mutedText; elide: Text.ElideRight }
                            Label {
                                Layout.preferredWidth: 170
                                text: win.fmtDate(conflictRow.modelData.localTime)
                                font.bold: conflictRow.localNewer
                            }
                            Button {
                                text: qsTr("Keep this one")
                                flat: true
                                Material.roundedScale: theme.radius
                                onClicked: backend.resolveConflict(conflictRow.index, true)
                            }
                            Label { Layout.preferredWidth: 130; text: qsTr("OneDrive"); color: win.mutedText; elide: Text.ElideRight }
                            Label {
                                Layout.preferredWidth: 170
                                text: win.fmtDate(conflictRow.modelData.remoteTime)
                                font.bold: !conflictRow.localNewer
                            }
                            Button {
                                text: qsTr("Keep this one")
                                flat: true
                                Material.roundedScale: theme.radius
                                onClicked: backend.resolveConflict(conflictRow.index, false)
                            }
                        }
                    }
                }
            }
        }
        standardButtons: Dialog.Close
    }

    Dialog {
        id: accountDialog
        objectName: "accountDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Add a OneDrive account")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: { accountName.text = ""; accountName.forceActiveFocus() }
        onClosed: win.view.count > 0 ? win.view.forceActiveFocus() : win.focusSearch()
        onAccepted: {
            if (!backend.addAccount(accountName.text.trim()))
                win.notify(qsTr("Pick a new name made of letters, digits, - and _"))
            else
                win.notify(qsTr("Sign in in the terminal that opened; the account appears here when it's done."))
        }

        ColumnLayout {
            implicitWidth: 400
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: win.mutedText
                text: qsTr("rclone signs in through your browser in a terminal. The name is how the account shows here and under ~/omadrive.")
            }
            TextField {
                id: accountName
                Layout.fillWidth: true
                placeholderText: qsTr("Name, such as work")
                Material.roundedScale: theme.radius
                onAccepted: accountDialog.accept()
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onClosed: win.view.count > 0 && !search.activeFocus ? win.view.forceActiveFocus() : win.focusSearch()

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: qsTr("Type"), action: qsTr("Search every account") },
                    { keys: "↓  ↵", action: qsTr("Go from the search bar to the list") },
                    { keys: "↑ ↓  PgUp PgDn", action: qsTr("Move through the list") },
                    { keys: "↵  →", action: qsTr("Open a folder, or show a result where it lives") },
                    { keys: "←  ⌫", action: qsTr("Go up a folder") },
                    { keys: "S", action: qsTr("Sync or unsync under ~/omadrive") },
                    { keys: "D", action: qsTr("Download a copy to ~/Downloads") },
                    { keys: "P", action: qsTr("Switch between the list and previews") },
                    { keys: "+  −", action: qsTr("Make previews bigger or smaller") },
                    { keys: "V", action: qsTr("Open Stack View, to pick the best of similar photos") },
                    { keys: "C", action: qsTr("Show conflicts") },
                    { keys: "A", action: qsTr("Add a OneDrive account") },
                    { keys: "Esc", action: qsTr("Back to the search bar") },
                    { keys: "Ctrl+R", action: qsTr("Check OneDrive now") },
                    { keys: "F10", action: qsTr("Open the menu") },
                    { keys: "? F1", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: backend.keepsRunning ? qsTr("Close the window") : qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 130
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: modelData.action }
                }
            }
        }
    }
}
