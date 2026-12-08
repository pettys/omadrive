import QtQuick

// A folder or a page, drawn rather than taken from an icon font, so it needs
// nothing installed and follows the theme's colors.
Item {
    id: icon
    property bool dir: false
    property color color: theme.foreground
    implicitWidth: 18
    implicitHeight: 16

    // Folder: a tab and a body.
    Rectangle {
        visible: icon.dir
        x: 1; y: 1
        width: 8; height: 4
        radius: 1
        color: icon.color
    }
    Rectangle {
        visible: icon.dir
        x: 1; y: 3
        width: 16; height: 12
        radius: 2
        color: icon.color
    }

    // Page: an outline with a folded corner.
    Rectangle {
        visible: !icon.dir
        x: 3; y: 0
        width: 12; height: 16
        radius: 1
        color: "transparent"
        border.color: icon.color
        border.width: 1.5
    }
    Rectangle {
        visible: !icon.dir
        x: 6; y: 5
        width: 6; height: 1.5
        color: icon.color
    }
    Rectangle {
        visible: !icon.dir
        x: 6; y: 8.5
        width: 6; height: 1.5
        color: icon.color
    }
}
