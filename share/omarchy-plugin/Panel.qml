import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "Model.js" as Model

// Omadrive in the bar. The app syncs in the background and writes what it is
// doing to a small status file; this widget only reads that file. The icon
// turns while it syncs and is marked when something needs you; the panel
// shows the last sync, anything to settle, and the files that went up or down
// lately, grouped into three-minute blocks.
Panel {
  id: root
  moduleName: "omadrive.panel"
  ipcTarget: "omadrive.panel"
  manageIpc: false

  readonly property Item panelFlick: panel.loadedContent ? panel.loadedContent.panelFlick : null
  readonly property Item rowColumn: panel.loadedContent ? panel.loadedContent.rowColumn : null

  Commons.Translations { id: strings; directory: Qt.resolvedUrl("i18n") }

  readonly property color foreground: bar ? bar.foreground : Commons.Color.foreground
  readonly property color urgent: bar ? bar.urgent : Commons.Color.urgent
  readonly property color dim: Qt.darker(foreground, 1.55)
  readonly property string fontFamily: bar ? bar.fontFamily : Style.font.family

  // ---- The status file -----------------------------------------------------

  readonly property string statusPath: (Quickshell.env("XDG_STATE_HOME") || (Quickshell.env("HOME") || "") + "/.local/state")
                                       + "/omadrive/status.json"
  property var status: null
  property double now: Date.now()
  property bool starting: false

  readonly property bool running: Model.running(status, now)
  readonly property bool working: running && status.activity !== "idle"
  readonly property string alert: running ? String(status.alert || "") : ""
  readonly property var recent: running && Array.isArray(status.recent) ? status.recent : []
  readonly property int conflictCount: running ? Number(status.conflicts || 0) : 0
  readonly property int heldCount: running ? Number(status.held || 0) : 0
  readonly property color barIconColor: running ? barForeground : Qt.darker(barForeground, 1.55)

  FileView {
    id: statusFile
    path: root.statusPath
    watchChanges: true
    printErrors: false
    onFileChanged: reload()
    onLoaded: {
      root.status = Model.parse(text())
      root.now = Date.now()
      if (root.running) root.starting = false
    }
    onLoadFailed: root.status = null
  }

  // The app replaces the file rather than writing into it, which can leave
  // the watch on the old one; reading it again now and then covers that, and
  // moves "5 min ago" along.
  Timer {
    interval: root.opened ? 15000 : 30000
    running: true
    repeat: true
    onTriggered: {
      root.now = Date.now()
      statusFile.reload()
    }
  }

  function agoText(ms) {
    var a = Model.ago(Number(ms || 0), now)
    if (a.key === "time.justNow") return strings.t(a.key)
    return strings.tn(a.key, a.count).arg(Commons.I18n.formatNumber(a.value, a.value % 1 === 0 ? 0 : 1))
  }

  // ---- Actions -------------------------------------------------------------

  function openApp(args) {
    Quickshell.execDetached(["omadrive"].concat(args || []))
    close()
  }

  function syncNow() { Quickshell.execDetached(["omadrive", "--sync"]) }

  function start() {
    if (starting) return
    starting = true
    // The login service when it is installed, the app itself when not.
    Quickshell.execDetached(["sh", "-c", "systemctl --user start omadrive.service 2>/dev/null || exec omadrive --background"])
    startTimeout.restart()
  }

  Timer { id: startTimeout; interval: 15000; onTriggered: root.starting = false }

  function openRecent(group) {
    if (!group) return
    Quickshell.execDetached(["xdg-open", String(Model.groupIsFile(group) ? group.local : group.folder)])
    close()
  }

  // ---- Keyboard cursor -----------------------------------------------------

  // The rows the cursor walks, top to bottom.
  readonly property var rows: {
    var list = []
    if (!running) list.push({ kind: "start" })
    if (conflictCount > 0) list.push({ kind: "resolve" })
    for (var i = 0; i < recent.length; i++) list.push({ kind: "recent", index: i })
    list.push({ kind: "open" })
    return list
  }
  property int cursor: 0
  property bool cursorActive: false
  readonly property var cursorRow: cursorActive ? rows[Math.max(0, Math.min(cursor, rows.length - 1))] : null

  function hasCursor(kind, index) {
    return cursorRow !== null && cursorRow.kind === kind && (index === undefined || cursorRow.index === index)
  }

  function setCursor(kind, index) {
    for (var i = 0; i < rows.length; i++)
      if (rows[i].kind === kind && (index === undefined || rows[i].index === index)) {
        cursor = i
        cursorActive = true
        return
      }
  }

  function moveCursor(dy) {
    if (!cursorActive) { cursorActive = true; cursor = 0; return }
    cursor = Math.max(0, Math.min(rows.length - 1, cursor + dy))
    scrollCursorIntoView()
  }

  function activate() {
    var row = cursorRow
    if (!row) return
    if (row.kind === "start") start()
    else if (row.kind === "resolve") openApp(["--conflicts"])
    else if (row.kind === "recent") openRecent(recent[row.index])
    else if (row.kind === "open") openApp()
  }

  function scrollCursorIntoView() {
    if (!panelFlick || !rowColumn) return
    Qt.callLater(function() {
      var item = null
      for (var i = 0; i < rowColumn.children.length; i++)
        if (rowColumn.children[i].rowKey === cursor) item = rowColumn.children[i]
      if (!item) return
      var top = item.mapToItem(panelFlick.contentItem, 0, 0).y
      var margin = Style.space(6)
      if (top < panelFlick.contentY + margin) panelFlick.contentY = Math.max(0, top - margin)
      else if (top + item.height > panelFlick.contentY + panelFlick.height - margin)
        panelFlick.contentY = Math.min(Math.max(0, panelFlick.contentHeight - panelFlick.height),
                                       top + item.height + margin - panelFlick.height)
    })
  }

  onOpenedChanged: if (opened) {
    cursorActive = false
    cursor = 0
    now = Date.now()
    statusFile.reload()
    if (panelFlick) panelFlick.contentY = 0
    Qt.callLater(function() { if (panel.loadedContent) panel.loadedContent.forceActiveFocus() })
  }

  ShellIpc {
    target: root.ipcTarget
    function open(): void { root.open() }
    function close(): void { root.close() }
    function show(): void { root.open() }
    function hide(): void { root.close() }
    function toggle(): void { root.toggle() }
  }

  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  // ---- The bar icon ----------------------------------------------------------

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    iconComponent: Component {
      Item {
        CloudIcon {
          x: (parent.width - width) / 2
          y: (parent.height - height) / 2
          iconSize: button.iconSize / aspectRatio
          color: root.barIconColor
          alertColor: root.urgent
          working: root.working
          alert: root.alert !== ""
        }
      }
    }
    onPressed: function(buttonCode) {
      if (buttonCode === Qt.RightButton) root.syncNow()
      else if (buttonCode === Qt.MiddleButton) root.openApp()
      else root.toggle()
    }
  }

  // ---- The panel -------------------------------------------------------------

  KeyboardPanel {
    id: panel
    anchorItem: button
    owner: root
    bar: root.bar
    open: root.opened
    focusTarget: panel.loadedContent
    contentWidth: panel.fittedContentWidth(Style.space(340))
    contentHeight: panel.fittedContentHeight(panel.loadedContentHeight, Style.space(520))

    content: PanelKeyCatcher {
      property alias panelFlick: panelFlick
      property alias rowColumn: rowColumn
      implicitHeight: column.implicitHeight
      anchors.fill: parent
      onMoveRequested: function(dx, dy) { if (dy !== 0) root.moveCursor(dy) }
      onActivateRequested: root.activate()
      onCloseRequested: root.close()
      onTabRequested: function(direction) { root.switchPanel(direction) }
      onTextKey: function(t) {
        if (t === "o" || t === "O") root.openApp()
        else if (t === "r" || t === "R") root.syncNow()
      }

      Flickable {
        id: panelFlick
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        interactive: contentHeight > height
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        Column {
          id: column
          width: panelFlick.width
          spacing: Style.space(12)

          PanelHero {
            width: parent.width
            title: strings.t("title")
            meta: root.running ? String(root.status.status || "") : strings.t("notRunning")
            detail: !root.running ? ""
                  : Number(root.status.lastSynced || 0) > 0 ? strings.t("lastSynced").arg(root.agoText(root.status.lastSynced))
                  : strings.t("notSyncedYet")
            foreground: root.foreground
            fontFamily: root.fontFamily
            iconOpacity: root.running ? 1.0 : 0.5
            iconComponent: Component {
              CloudIcon {
                iconSize: Style.font.display
                color: root.foreground
                alertColor: root.urgent
                working: root.working
                alert: root.alert !== ""
              }
            }
          }

          // Rows the cursor can reach, each tagged with its place in rows.
          Column {
            id: rowColumn
            width: parent.width
            spacing: Style.space(6)

            ActionRow {
              visible: !root.running
              rowKey: 0
              kind: "start"
              glyph: "▶"
              label: root.starting ? strings.t("starting") : strings.t("start")
              sublabel: strings.t("notRunningHelp")
              onActivated: root.start()
            }

            ActionRow {
              visible: root.conflictCount > 0
              rowKey: root.rows.findIndex(function(r) { return r.kind === "resolve" })
              kind: "resolve"
              glyph: "!"
              glyphColor: root.urgent
              label: strings.tn("conflicts", root.conflictCount).arg(Commons.I18n.formatNumber(root.conflictCount))
              sublabel: strings.t("resolve")
              onActivated: root.openApp(["--conflicts"])
            }

            Text {
              visible: root.heldCount > 0
              width: parent.width
              textFormat: Text.PlainText
              wrapMode: Text.WordWrap
              text: strings.tn("held", root.heldCount).arg(Commons.I18n.formatNumber(root.heldCount))
              color: root.urgent
              font.family: root.fontFamily
              font.pixelSize: Style.font.bodySmall
            }

            PanelSeparator {
              visible: root.running
              foreground: root.foreground
            }

            PanelSectionHeader {
              visible: root.running
              text: strings.t("recent")
              foreground: root.foreground
              fontFamily: root.fontFamily
            }

            Text {
              visible: root.running && root.recent.length === 0
              width: parent.width
              textFormat: Text.PlainText
              text: strings.t("nothingRecent")
              color: root.dim
              font.family: root.fontFamily
              font.pixelSize: Style.font.body
              horizontalAlignment: Text.AlignHCenter
            }

            Repeater {
              model: root.recent
              RecentRow {
                required property var modelData
                required property int index
                width: rowColumn.width
                group: modelData
                groupIndex: index
                rowKey: root.rows.findIndex(function(r) { return r.kind === "recent" && r.index === index })
              }
            }

            PanelSeparator { foreground: root.foreground }

            ActionRow {
              rowKey: root.rows.length - 1
              kind: "open"
              glyph: "↗"
              label: strings.t("openApp")
              sublabel: ""
              onActivated: root.openApp()
            }
          }
        }
      }
    }
  }

  // A row that does one thing: start Omadrive, settle conflicts, open it.
  component ActionRow: CursorSurface {
    id: actionRow
    property int rowKey: -1
    property string kind: ""
    property string glyph: ""
    property color glyphColor: root.foreground
    property string label: ""
    property string sublabel: ""
    signal activated()

    width: parent ? parent.width : 0
    hasCursor: root.hasCursor(kind)
    foreground: root.foreground
    implicitHeight: actionContent.implicitHeight + Style.spacing.rowPaddingX

    MouseArea {
      anchors.fill: parent
      hoverEnabled: true
      cursorShape: Qt.PointingHandCursor
      onEntered: root.setCursor(actionRow.kind)
      onClicked: actionRow.activated()
    }

    RowLayout {
      anchors.left: parent.left
      anchors.right: parent.right
      anchors.verticalCenter: parent.verticalCenter
      anchors.leftMargin: Style.space(10)
      anchors.rightMargin: Style.space(10)
      spacing: Style.space(10)

      Text {
        textFormat: Text.PlainText
        text: actionRow.glyph
        color: actionRow.glyphColor
        font.family: root.fontFamily
        font.pixelSize: Style.font.body
        font.bold: true
        Layout.preferredWidth: Style.space(14)
        horizontalAlignment: Text.AlignHCenter
      }

      ColumnLayout {
        id: actionContent
        Layout.fillWidth: true
        spacing: Style.space(1)

        Text {
          textFormat: Text.PlainText
          Layout.fillWidth: true
          text: actionRow.label
          color: root.foreground
          font.family: root.fontFamily
          font.pixelSize: Style.font.body
          elide: Text.ElideRight
        }
        Text {
          textFormat: Text.PlainText
          visible: actionRow.sublabel !== ""
          Layout.fillWidth: true
          text: actionRow.sublabel
          color: root.dim
          font.family: root.fontFamily
          font.pixelSize: Style.font.caption
          wrapMode: Text.WordWrap
        }
      }
    }
  }

  // A file that went up or down, or several in the same few minutes.
  component RecentRow: CursorSurface {
    id: recentRow
    property var group: null
    property int groupIndex: 0
    property int rowKey: -1
    readonly property bool single: Model.groupIsFile(group)
    readonly property bool up: !!group && group.up === true

    hasCursor: root.hasCursor("recent", groupIndex)
    foreground: root.foreground
    implicitHeight: recentContent.implicitHeight + Style.spacing.rowPaddingX

    MouseArea {
      anchors.fill: parent
      hoverEnabled: true
      cursorShape: Qt.PointingHandCursor
      onEntered: root.setCursor("recent", recentRow.groupIndex)
      onClicked: root.openRecent(recentRow.group)
    }

    RowLayout {
      id: recentContent
      anchors.left: parent.left
      anchors.right: parent.right
      anchors.verticalCenter: parent.verticalCenter
      anchors.leftMargin: Style.space(10)
      anchors.rightMargin: Style.space(10)
      spacing: Style.space(10)

      Text {
        textFormat: Text.PlainText
        text: recentRow.up ? "↑" : "↓"
        color: root.foreground
        font.family: root.fontFamily
        font.pixelSize: Style.font.body
        font.bold: true
        Layout.preferredWidth: Style.space(14)
        horizontalAlignment: Text.AlignHCenter

        PanelToolTip {
          visible: arrowMouse.containsMouse
          text: recentRow.up ? strings.t("uploaded") : strings.t("downloaded")
          fontFamily: root.fontFamily
        }
        MouseArea { id: arrowMouse; anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.NoButton }
      }

      Text {
        textFormat: Text.PlainText
        Layout.fillWidth: true
        text: !recentRow.group ? ""
            : recentRow.single ? String(recentRow.group.name || "")
            : strings.tn("files", recentRow.group.count).arg(Commons.I18n.formatNumber(recentRow.group.count))
        color: root.foreground
        font.family: root.fontFamily
        font.pixelSize: Style.font.body
        elide: Text.ElideMiddle
      }

      Text {
        textFormat: Text.PlainText
        text: recentRow.group ? root.agoText(recentRow.group.time) : ""
        color: root.dim
        font.family: root.fontFamily
        font.pixelSize: Style.font.caption
      }
    }
  }
}
