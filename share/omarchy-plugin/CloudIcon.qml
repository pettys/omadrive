import QtQuick
import QtQuick.Shapes
import qs.Commons
import qs.Commons as Commons

// Omadrive's mark in the bar: a cloud outline. While it syncs or checks
// OneDrive an arc turns inside it, and a dot on its shoulder marks what needs
// you (a conflict, held-back deletions, an error).
Item {
  id: root

  property real iconSize: Style.font.icon
  property color color: Commons.Color.foreground
  property color alertColor: Commons.Color.urgent
  property bool working: false
  property bool alert: false

  // The outline is drawn on a 24 by 18 grid.
  readonly property real aspectRatio: 24 / 18
  readonly property real unit: height / 18

  width: iconSize * aspectRatio
  height: iconSize
  implicitWidth: width
  implicitHeight: height

  Shape {
    anchors.fill: parent
    antialiasing: true
    preferredRendererType: Shape.CurveRenderer

    ShapePath {
      scale: Qt.size(root.unit, root.unit)
      strokeColor: root.color
      strokeWidth: 1.8
      fillColor: "transparent"
      joinStyle: ShapePath.RoundJoin
      capStyle: ShapePath.RoundCap
      PathSvg { path: "M 7 16 A 4 4 0 1 1 7.09 8 A 5.5 5.5 0 0 1 18 9 A 3.5 3.5 0 0 1 18 16 Z" }
    }
  }

  // The arc that turns while Omadrive works.
  Shape {
    id: spinner
    visible: root.working
    width: 7 * root.unit
    height: width
    x: 12.25 * root.unit - width / 2
    y: 11.5 * root.unit - height / 2
    antialiasing: true
    preferredRendererType: Shape.CurveRenderer

    ShapePath {
      scale: Qt.size(root.unit, root.unit)
      strokeColor: root.color
      strokeWidth: 1.6
      fillColor: "transparent"
      capStyle: ShapePath.RoundCap
      // Three quarters of a circle of radius 2.6 around (3.5, 3.5).
      PathSvg { path: "M 3.5 0.9 A 2.6 2.6 0 1 1 0.9 3.5" }
    }

    RotationAnimator on rotation {
      from: 0
      to: 360
      duration: 1100
      loops: Animation.Infinite
      // Constant motion, so linear; still when animations are off.
      running: root.working && root.visible && Style.duration(1000) > 0
    }
  }

  Rectangle {
    visible: root.alert
    width: 6.5 * root.unit
    height: width
    radius: width / 2
    x: root.width - width * 0.85
    y: 0
    color: root.alertColor
  }
}
