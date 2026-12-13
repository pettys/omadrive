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
    readonly property bool browsing: list.focus && !popupOpen
    readonly property bool typing: search.focus && !popupOpen
    readonly property color mutedText: theme.colors.light_foreground || theme.foreground
    property string noticeText: ""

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
    function focusList(row) {
        if (list.count === 0)
            return
        list.currentIndex = Math.max(0, Math.min(row === undefined ? 0 : row, list.count - 1))
        list.forceActiveFocus()
    }
    function select(row) {
        if (row < 0)
            return
        list.currentIndex = Math.min(row, list.count - 1)
        list.positionViewAtIndex(list.currentIndex, ListView.Contain)
    }
    function move(by) {
        if (list.count === 0)
            return
        if (by < 0 && list.currentIndex === 0) {
            focusSearch()
            return
        }
        select(Math.max(0, Math.min(list.currentIndex + by, list.count - 1)))
    }
    readonly property int pageRows: Math.max(1, Math.floor(list.height / 44) - 1)

    function ask(title, text, acceptText, action) {
        confirm.title = title
        confirm.text = text
        confirm.acceptText = acceptText
        confirm.action = action
        confirm.open()
    }

    // S: start or stop syncing the selected file or folder.
    function toggleSync() {
        const row = list.currentIndex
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
        const row = list.currentIndex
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
    Shortcut { sequence: "F1"; onActivated: help.opened ? help.close() : help.open() }
    // F10 opens the menu, as on most desktops.
    Shortcut { sequence: "F10"; enabled: !win.popupOpen; onActivated: menu.open() }
    Shortcut { sequence: "Ctrl+L"; enabled: !win.popupOpen; onActivated: win.focusSearch() }
    Shortcut { sequence: "Ctrl+R"; enabled: !win.popupOpen; onActivated: backend.syncNow() }

    // In the search bar.
    Shortcut { sequence: "Down"; enabled: win.typing; onActivated: win.focusList(0) }
    Shortcut { sequence: "Return"; enabled: win.typing; onActivated: win.focusList(0) }
    Shortcut { sequence: "Enter"; enabled: win.typing; onActivated: win.focusList(0) }
    Shortcut { sequence: "Escape"; enabled: win.typing && search.text !== ""; onActivated: { search.clear(); backend.query = "" } }

    // In the list: moving, opening, and the commands.
    Shortcut { sequence: "Down"; enabled: win.browsing; onActivated: win.move(1) }
    Shortcut { sequence: "Up"; enabled: win.browsing; onActivated: win.move(-1) }
    Shortcut { sequence: "PgDown"; enabled: win.browsing; onActivated: win.move(win.pageRows) }
    Shortcut { sequence: "PgUp"; enabled: win.browsing; onActivated: win.move(-win.pageRows) }
    Shortcut { sequence: "Return"; enabled: win.browsing; onActivated: win.select(backend.open(list.currentIndex)) }
    Shortcut { sequence: "Enter"; enabled: win.browsing; onActivated: win.select(backend.open(list.currentIndex)) }
    Shortcut { sequence: "Right"; enabled: win.browsing; onActivated: win.select(backend.open(list.currentIndex)) }
    Shortcut { sequence: "Left"; enabled: win.browsing && !win.searching; onActivated: win.select(backend.up()) }
    Shortcut { sequence: "Backspace"; enabled: win.browsing && !win.searching; onActivated: win.select(backend.up()) }
    Shortcut { sequence: "Escape"; enabled: win.browsing; onActivated: win.focusSearch() }
    Shortcut { sequence: "S"; enabled: win.browsing; onActivated: win.toggleSync() }
    Shortcut { sequence: "D"; enabled: win.browsing; onActivated: win.download() }
    Shortcut { sequence: "C"; enabled: win.browsing && backend.conflicts.length > 0; onActivated: conflictsDialog.open() }
    Shortcut { sequence: "A"; enabled: win.browsing || (win.typing && backend.accounts.length === 0); onActivated: accountDialog.open() }
    Shortcut { sequence: "?"; enabled: win.browsing; onActivated: help.open() }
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
                                list.count > 0 && !search.focus ? list.forceActiveFocus() : search.forceActiveFocus()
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
                    text: list.count >= 300 ? qsTr("The first %Ln matches", "", list.count)
                                            : qsTr("%Ln matches", "", list.count)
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
                    visible: !win.browsing && list.count > 0 && !win.popupOpen
                    color: win.mutedText
                    font.pixelSize: 12
                    text: qsTr("↓ to browse")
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
                    model: backend.entries
                    // Keys come through the Shortcuts above, so only the
                    // ones the list should answer do anything.
                    keyNavigationEnabled: false
                    highlightMoveDuration: 0
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { }
                    onCountChanged: if (currentIndex >= count) currentIndex = count - 1
                    onCurrentIndexChanged: backend.currentRow = currentIndex
                    Connections {
                        target: backend
                        function onReselect(row) { list.currentIndex = row }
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

                // The empty states: what to do, never a blank pane.
                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 64, 520)
                    visible: list.count === 0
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
        onClosed: { action = null; list.forceActiveFocus() }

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
        onClosed: list.forceActiveFocus()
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
        onClosed: list.count > 0 ? list.forceActiveFocus() : win.focusSearch()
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
        onClosed: list.count > 0 && !search.activeFocus ? list.forceActiveFocus() : win.focusSearch()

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
