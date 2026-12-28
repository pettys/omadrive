import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Stack View: one stack of photos open for culling. The photo showing is
// large, the whole stack is in the band under it, and every key it answers is
// on screen. It covers the window, so it can't be taken for the grid.
FocusScope {
    id: pane
    objectName: "stackPane"

    property color mutedText
    // Its keys are live: nothing is open on top of it.
    property bool keysLive: true
    readonly property var stack: backend.stack
    readonly property bool live: visible && keysLive
    readonly property color good: theme.colors.green || theme.accent
    readonly property color bad: theme.colors.red || theme.accent
    signal exitRequested()
    signal message(string text)

    function removePhoto() {
        message(stack.remove() ? qsTr("Taken out of the stack. The photo itself is untouched.")
                               : qsTr("This photo is already on its own."))
    }
    function goToStack(by) {
        if (!stack.goToStack(by))
            message(by > 0 ? qsTr("That was the last stack in this folder.") : qsTr("That was the first stack in this folder."))
    }
    function startAdding() {
        if (!stack.startAdding())
            message(qsTr("There are no other photos in this folder to add."))
    }

    Shortcut { sequence: "Left"; enabled: pane.live; onActivated: pane.stack.step(-1) }
    Shortcut { sequence: "Right"; enabled: pane.live; onActivated: pane.stack.step(1) }
    Shortcut { sequence: "Up"; enabled: pane.live && !pane.stack.adding; autoRepeat: false; onActivated: pane.stack.voteUp() }
    Shortcut { sequence: "Down"; enabled: pane.live && !pane.stack.adding; autoRepeat: false; onActivated: pane.stack.voteOut() }
    Shortcut { sequence: "R"; enabled: pane.live && !pane.stack.adding; autoRepeat: false; onActivated: pane.removePhoto() }
    Shortcut { sequence: "A"; enabled: pane.live && !pane.stack.adding; onActivated: pane.startAdding() }
    Shortcut { sequence: "PgDown"; enabled: pane.live; onActivated: pane.stack.adding ? pane.stack.step(10) : pane.goToStack(1) }
    Shortcut { sequence: "PgUp"; enabled: pane.live; onActivated: pane.stack.adding ? pane.stack.step(-10) : pane.goToStack(-1) }
    Shortcut { sequence: "Return"; enabled: pane.live && pane.stack.adding; autoRepeat: false; onActivated: pane.stack.add(false) }
    Shortcut { sequence: "Enter"; enabled: pane.live && pane.stack.adding; autoRepeat: false; onActivated: pane.stack.add(false) }
    Shortcut { sequence: "Shift+Return"; enabled: pane.live && pane.stack.adding; autoRepeat: false; onActivated: pane.stack.add(true) }
    Shortcut { sequence: "Shift+Enter"; enabled: pane.live && pane.stack.adding; autoRepeat: false; onActivated: pane.stack.add(true) }
    Shortcut { sequence: "Escape"; enabled: pane.live; onActivated: pane.stack.adding ? pane.stack.stopAdding() : pane.exitRequested() }

    // Nothing under it answers the mouse.
    Rectangle {
        anchors.fill: parent
        color: theme.background
        MouseArea { anchors.fill: parent; hoverEnabled: true; onWheel: (wheel) => wheel.accepted = true }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // What this is, which stack, where its culling stands, and the way out.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 52
            color: theme.colors.dark_background || theme.background

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 10
                spacing: 14

                Rectangle {
                    implicitWidth: title.implicitWidth + 24
                    implicitHeight: 30
                    radius: Math.min(4, theme.radius)
                    color: theme.accent
                    Label {
                        id: title
                        objectName: "stackTitle"
                        anchors.centerIn: parent
                        text: pane.stack.adding ? qsTr("Stack View: add photos") : qsTr("Stack View")
                        font.pixelSize: 15
                        font.bold: true
                        color: theme.accentForeground
                    }
                }
                Label {
                    Layout.fillWidth: true
                    text: pane.stack.folder
                    elide: Text.ElideMiddle
                    color: pane.mutedText
                    font.pixelSize: 13
                }
                Label {
                    objectName: "stackState"
                    text: pane.stack.adding ? qsTr("%Ln photos in the stack", "", pane.stack.stackSize)
                        : pane.stack.stackSize < 2 ? qsTr("Not a stack yet: add photos to it")
                        : pane.stack.culled ? qsTr("✓ Best photo picked")
                        : qsTr("No best photo yet")
                    font.pixelSize: 13
                    font.bold: true
                    color: pane.stack.culled && !pane.stack.adding ? pane.good : theme.accent
                }
                Button {
                    objectName: "stackExit"
                    text: qsTr("Exit Stack View")
                    flat: true
                    focusPolicy: Qt.NoFocus
                    Material.roundedScale: theme.radius
                    onClicked: pane.exitRequested()
                }
            }
        }

        // The photo. Every one in the stack is loaded and waiting in the same
        // place, so going from one to the next only changes which is shown.
        Item {
            id: stage
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 10
            clip: true

            Repeater {
                model: pane.visible ? pane.stack : null
                delegate: Loader {
                    id: slot
                    required property int index
                    required property string coarse
                    required property string sharp
                    required property string closeUp
                    required property string previewState
                    readonly property bool showing: index === pane.stack.current
                    anchors.fill: parent
                    visible: showing
                    // A long stack, or a folder being added from, keeps only
                    // the photos around this one, to spare the memory.
                    active: Math.abs(index - pane.stack.current) <= (pane.stack.adding ? 3 : 20)
                    sourceComponent: Item {
                        Image {
                            anchors.fill: parent
                            visible: photo.status !== Image.Ready
                            source: slot.sharp || slot.coarse
                            fillMode: Image.PreserveAspectFit
                            asynchronous: true
                        }
                        Image {
                            id: photo
                            objectName: "closeUp" + slot.index
                            anchors.fill: parent
                            source: slot.closeUp
                            fillMode: Image.PreserveAspectFit
                            asynchronous: true
                            mipmap: true
                        }
                        BusyIndicator {
                            anchors.right: parent.right
                            anchors.top: parent.top
                            width: 28
                            height: 28
                            padding: 0
                            running: visible
                            visible: slot.showing && slot.previewState !== "none" && photo.status !== Image.Ready
                        }
                        Label {
                            anchors.centerIn: parent
                            visible: slot.previewState === "none"
                            text: qsTr("OneDrive has no preview of this photo")
                            color: pane.mutedText
                        }
                    }
                }
            }
        }

        Label {
            Layout.alignment: Qt.AlignHCenter
            Layout.maximumWidth: parent.width - 40
            objectName: "stackPhoto"
            readonly property var item: band.currentItem
            text: item ? qsTr("%1 · %2 of %3").arg(item.name).arg(pane.stack.current + 1).arg(pane.stack.count) : ""
            elide: Text.ElideMiddle
            font.pixelSize: 13
        }

        // The band: the whole stack, the best first and those voted out last.
        ListView {
            id: band
            objectName: "stackBand"
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: Math.min(parent.width - 20, count * (128 + spacing) - spacing)
            Layout.preferredHeight: 104
            Layout.topMargin: 6
            Layout.bottomMargin: 6
            orientation: ListView.Horizontal
            spacing: 6
            clip: true
            model: pane.visible ? pane.stack : null
            keyNavigationEnabled: false
            highlightFollowsCurrentItem: false
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.horizontal: ScrollBar { }
            function follow() {
                currentIndex = pane.stack.current
                if (currentIndex >= 0)
                    positionViewAtIndex(currentIndex, ListView.Contain)
            }
            onCountChanged: Qt.callLater(follow)
            Connections {
                target: pane.stack
                function onCurrentChanged() { band.follow() }
            }
            move: Transition { NumberAnimation { properties: "x"; duration: 140; easing.type: Easing.OutCubic } }
            moveDisplaced: Transition { NumberAnimation { properties: "x"; duration: 140; easing.type: Easing.OutCubic } }

            delegate: Rectangle {
                id: thumb
                required property int index
                required property string name
                required property int votes
                required property int others
                required property string coarse
                required property string sharp
                readonly property bool current: index === pane.stack.current
                readonly property bool votedOut: votes < 0 && !pane.stack.adding
                objectName: "thumb" + index
                width: 128
                height: 96
                radius: Math.min(4, theme.radius)
                color: theme.colors.dark_background || Qt.darker(theme.background, 1.2)
                border.width: current ? 3 : 1
                border.color: current ? theme.accent : theme.colors.selection

                Image {
                    anchors.fill: parent
                    anchors.margins: 4
                    source: thumb.sharp || thumb.coarse
                    sourceSize: Qt.size(width * Screen.devicePixelRatio, height * Screen.devicePixelRatio)
                    fillMode: Image.PreserveAspectFit
                    asynchronous: true
                    opacity: thumb.votedOut ? 0.3 : 1
                }
                // Voted out, voted up, or, while adding, in a stack already.
                Rectangle {
                    objectName: "thumbBadge" + thumb.index
                    visible: badge.text !== ""
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 5
                    width: badge.implicitWidth + 10
                    height: 18
                    radius: Math.min(4, theme.radius)
                    color: thumb.votedOut ? pane.bad : pane.stack.adding ? theme.colors.selection : pane.good
                    Label {
                        id: badge
                        anchors.centerIn: parent
                        font.pixelSize: 11
                        font.bold: true
                        color: pane.stack.adding ? theme.foreground : theme.background
                        text: pane.stack.adding ? (thumb.others > 0 ? qsTr("Stack of %1").arg(thumb.others + 1) : "")
                            : thumb.votedOut ? qsTr("Out")
                            : thumb.votes > 0 ? "+" + thumb.votes : ""
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    onClicked: pane.stack.current = thumb.index
                }
            }
        }

        // Every key, always on screen; each works as a button too.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: keys.implicitHeight + 16
            color: theme.colors.dark_background || theme.background

            Flow {
                id: keys
                objectName: "stackKeys"
                x: 14
                y: 8
                width: parent.width - 28
                spacing: 6

                Repeater {
                    model: pane.stack.adding ? [
                        { keys: "← →", action: qsTr("Browse"), run: () => pane.stack.step(1) },
                        { keys: "PgUp PgDn", action: qsTr("Jump by 10"), run: () => pane.stack.step(10) },
                        { keys: "↵", action: qsTr("Add this photo"), run: () => pane.stack.add(false) },
                        { keys: "Shift+↵", action: qsTr("Add its whole stack"), run: () => pane.stack.add(true) },
                        { keys: "Esc", action: qsTr("Done adding"), run: () => pane.stack.stopAdding() }
                    ] : [
                        { keys: "← →", action: qsTr("Switch photo"), run: () => pane.stack.step(1) },
                        { keys: "↑", action: qsTr("Vote up"), run: () => pane.stack.voteUp() },
                        { keys: "↓", action: qsTr("Vote out"), run: () => pane.stack.voteOut() },
                        { keys: "R", action: qsTr("Remove from stack"), run: () => pane.removePhoto() },
                        { keys: "A", action: qsTr("Add photos"), run: () => pane.startAdding() },
                        { keys: "PgUp PgDn", action: qsTr("Previous or next stack"), run: () => pane.goToStack(1) },
                        { keys: "Esc", action: qsTr("Exit"), run: () => pane.exitRequested() }
                    ]
                    delegate: AbstractButton {
                        id: key
                        required property var modelData
                        focusPolicy: Qt.NoFocus
                        padding: 6
                        onClicked: modelData.run()
                        Accessible.name: modelData.action
                        background: Rectangle {
                            radius: Math.min(4, theme.radius)
                            color: key.hovered ? theme.colors.selection : "transparent"
                        }
                        contentItem: Row {
                            spacing: 6
                            Label { text: key.modelData.keys; color: theme.accent; font.bold: true; font.pixelSize: 13 }
                            Label { text: key.modelData.action; font.pixelSize: 13 }
                        }
                    }
                }
            }
        }
    }
}
