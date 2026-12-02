// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import Ring0

// The one process context menu and end-process confirmation. Main places it over
// the whole window; views reach it through ProcessMenus.open() / askEnd().
Item {
    id: root
    property color hue: Theme.accent
    signal inspect(int pid, var info)

    function popup(info) {
        menu.pid = info.pid
        menu.name = info.name || SnapshotBridge.processName(info.pid)
        menu.path = info.path || ""
        menu.cmd = info.cmd || ""
        menu.suspendKnown = info.suspended !== undefined
        menu.suspended = !!info.suspended
        menu.priority = ProcessActions.priority(info.pid)
        menu.popup()
    }
    function askEnd(pid, name) { confirmEnd.ask(pid, name || SnapshotBridge.processName(pid)) }

    Connections {
        target: ProcessMenus
        function onRequested(info) { root.popup(info) }
        function onEndRequested(pid, name) { root.askEnd(pid, name) }
    }

    Menu {
        id: menu
        property int pid: -1
        property string path
        property string name
        property string cmd
        property bool suspendKnown
        property bool suspended
        property int priority: -1

        background: Rectangle { implicitWidth: 220; color: Theme.surface2; border.color: Theme.line; radius: Theme.radius }
        enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 120 } }
        exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: 90 } }
        delegate: MenuItem {
            id: mi
            contentItem: Text {
                text: mi.text
                color: mi.enabled ? (mi.highlighted ? "#ffffff" : Theme.text) : Theme.faint
                font.family: Theme.font
                font.pixelSize: 13
                leftPadding: 6
            }
            background: Rectangle { color: mi.highlighted ? Qt.rgba(root.hue.r, root.hue.g, root.hue.b, 0.35) : "transparent"; radius: 4 }
        }

        MenuItem { text: "end process…"; onTriggered: confirmEnd.ask(menu.pid, menu.name) }
        // Lists that do not carry the suspended state offer both directions.
        MenuItem {
            text: menu.suspendKnown ? (menu.suspended ? "resume" : "suspend") : "suspend"
            onTriggered: menu.suspendKnown && menu.suspended ? ProcessActions.resume(menu.pid) : ProcessActions.suspend(menu.pid)
        }
        MenuItem {
            text: "resume"
            enabled: !menu.suspendKnown
            height: enabled ? implicitHeight : 0
            visible: enabled
            onTriggered: ProcessActions.resume(menu.pid)
        }
        MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.line } }
        Menu {
            title: "priority"
            background: Rectangle { implicitWidth: 180; color: Theme.surface2; border.color: Theme.line; radius: Theme.radius }
            Repeater {
                model: ["idle", "below normal", "normal", "above normal", "high", "realtime"]
                delegate: MenuItem {
                    required property int index
                    required property string modelData
                    text: (menu.priority === index ? "•  " : "    ") + modelData
                    onTriggered: ProcessActions.setPriority(menu.pid, index)
                }
            }
        }
        MenuItem { text: "restrict to one core"; onTriggered: ProcessActions.singleCore(menu.pid) }
        MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.line } }
        MenuItem { text: "open file location"; enabled: menu.path !== ""; onTriggered: ProcessActions.openLocation(menu.path) }
        MenuItem { text: "copy pid"; onTriggered: ProcessActions.copyText(String(menu.pid)) }
        MenuItem { text: "inspect"; onTriggered: root.inspect(menu.pid, { name: menu.name, path: menu.path, commandLine: menu.cmd }) }
    }

    // Ending a process is irreversible, so it always takes an explicit second click.
    Rectangle {
        id: confirmEnd
        property int pid: -1
        property string name: ""
        function ask(p, n) { pid = p; name = n; visible = true }
        visible: false
        anchors.centerIn: parent
        width: 420; height: 150
        radius: Theme.radius
        color: Theme.surface2
        border.color: Theme.accent
        z: 100
        // Swallow clicks so the view underneath does not react while asking.
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }
        Column {
            anchors.fill: parent
            anchors.margins: 18
            spacing: 18
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: "end " + (confirmEnd.name || "process") + " (pid " + confirmEnd.pid + ")? unsaved work in it is lost."
                color: Theme.text
                font.family: Theme.font
                font.pixelSize: 14
            }
            Row {
                anchors.right: parent.right
                spacing: 10
                Rectangle {
                    width: 96; height: 32; radius: 16
                    color: "transparent"; border.color: Theme.faint
                    Text { anchors.centerIn: parent; text: "cancel"; color: Theme.text; font.family: Theme.font; font.pixelSize: 13 }
                    TapHandler { onTapped: confirmEnd.visible = false }
                }
                Rectangle {
                    width: 96; height: 32; radius: 16
                    color: Theme.accent
                    Text { anchors.centerIn: parent; text: "end it"; color: "#ffffff"; font.family: Theme.font; font.pixelSize: 13 }
                    TapHandler { onTapped: { ProcessActions.terminate(confirmEnd.pid); confirmEnd.visible = false } }
                }
            }
        }
    }
}
