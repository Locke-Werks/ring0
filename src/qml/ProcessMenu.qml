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
    // Main routes this to win.showService(name).
    signal showService(string name)

    // One service action from the menu. Stops that would take running dependents
    // down go through the blast-radius confirm first.
    function serviceAction(action, name) {
        if (action === "start") ServiceActions.start(name)
        else if (action === "restart") ServiceActions.restart(name)
        else if (action === "pause") ServiceActions.pause(name)
        else if (action === "continue") ServiceActions.resume(name)
        else if (action === "open") root.showService(name)
        else if (action === "stop") {
            const radius = ServiceModel.blastRadius(name)
            if (radius.length === 0) ServiceActions.stop(name, true)
            else confirmSvc.ask(name, radius)
        }
    }
    function serviceItems(s) {
        const stopped = s.state === "stopped"
        return [
            { t: "start", a: "start", on: stopped && s.startup !== "disabled" },
            { t: "stop", a: "stop", on: !stopped && s.canStop },
            { t: "restart", a: "restart", on: !stopped && s.canStop },
            { t: s.paused ? "continue" : "pause", a: s.paused ? "continue" : "pause", on: s.canPause || s.paused },
            { t: "open in services", a: "open", on: true }
        ]
    }

    function popup(info) {
        menu.pid = info.pid
        menu.name = info.name || SnapshotBridge.processName(info.pid)
        menu.path = info.path || ""
        menu.cmd = info.cmd || ""
        menu.suspendKnown = info.suspended !== undefined
        menu.suspended = !!info.suspended
        menu.priority = ProcessActions.priority(info.pid)
        // Instantiators append in the order their models are set, so clear all, then fill.
        svcMulti.model = []
        svcStartup.model = []
        svcSingle.model = []
        const svcs = ServiceModel.servicesForPid(info.pid)
        menu.services = svcs
        if (svcs.length === 1) {
            svcSingle.model = [{ t: "service  ·  " + svcs[0].display, a: "", on: false, s: svcs[0].name }]
                .concat(root.serviceItems(svcs[0]).map(x => Object.assign(x, { s: svcs[0].name })))
            svcStartup.model = svcs
        } else if (svcs.length > 1) {
            svcMulti.model = svcs
        }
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
        property var services: []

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
        MenuSeparator {
            visible: menu.services.length > 0
            height: visible ? implicitHeight : 0
            contentItem: Rectangle { implicitHeight: 1; color: Theme.line }
        }
    }

    // Service section, appended after the separator above. One hosted service gets
    // direct items; a shared host gets a submenu per service.
    Instantiator {
        id: svcSingle
        model: []
        delegate: MenuItem {
            required property var modelData
            text: modelData.t
            enabled: modelData.on
            onTriggered: root.serviceAction(modelData.a, modelData.s)
        }
        onObjectAdded: (index, object) => menu.addItem(object)
        onObjectRemoved: (index, object) => menu.removeItem(object)
    }
    Instantiator {
        id: svcStartup
        model: []
        delegate: Menu {
            id: startupMenu
            required property var modelData
            title: "startup type"
            background: Rectangle { implicitWidth: 180; color: Theme.surface2; border.color: Theme.line; radius: Theme.radius }
            Repeater {
                model: ["auto", "delayed", "manual", "disabled"]
                delegate: MenuItem {
                    required property string modelData
                    text: (startupMenu.modelData.startup === modelData ? "•  " : "    ") + modelData
                    onTriggered: ServiceActions.setStartup(startupMenu.modelData.name, modelData)
                }
            }
        }
        onObjectAdded: (index, object) => menu.addMenu(object)
        onObjectRemoved: (index, object) => menu.removeMenu(object)
    }
    Instantiator {
        id: svcMulti
        model: []
        delegate: Menu {
            id: perService
            required property var modelData
            title: "service  ·  " + modelData.display + "  (" + modelData.state + ")"
            background: Rectangle { implicitWidth: 200; color: Theme.surface2; border.color: Theme.line; radius: Theme.radius }
            Repeater {
                model: root.serviceItems(perService.modelData)
                delegate: MenuItem {
                    required property var modelData
                    text: modelData.t
                    enabled: modelData.on
                    onTriggered: root.serviceAction(modelData.a, perService.modelData.name)
                }
            }
            Menu {
                title: "startup type"
                background: Rectangle { implicitWidth: 180; color: Theme.surface2; border.color: Theme.line; radius: Theme.radius }
                Repeater {
                    model: ["auto", "delayed", "manual", "disabled"]
                    delegate: MenuItem {
                        required property string modelData
                        text: (perService.modelData.startup === modelData ? "•  " : "    ") + modelData
                        onTriggered: ServiceActions.setStartup(perService.modelData.name, modelData)
                    }
                }
            }
        }
        onObjectAdded: (index, object) => menu.addMenu(object)
        onObjectRemoved: (index, object) => menu.removeMenu(object)
    }

    // Stopping a service that others depend on names them before anything stops.
    Rectangle {
        id: confirmSvc
        property string service: ""
        property var affected: []
        function ask(s, r) { service = s; affected = r; visible = true }
        visible: false
        anchors.centerIn: parent
        width: 440
        height: svcCol.implicitHeight + 36
        radius: Theme.radius
        color: Theme.surface2
        border.color: Theme.accent
        z: 100
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }
        Column {
            id: svcCol
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.margins: 18
            spacing: 14
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: "stop " + ServiceModel.displayName(confirmSvc.service) + "? this also stops "
                      + confirmSvc.affected.length + " running service" + (confirmSvc.affected.length === 1 ? "" : "s") + ": "
                      + confirmSvc.affected.map(a => a.display || a.name).join(", ")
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
                    TapHandler { onTapped: confirmSvc.visible = false }
                }
                Rectangle {
                    width: 96; height: 32; radius: 16
                    color: Theme.accent
                    Text { anchors.centerIn: parent; text: "stop all"; color: "#ffffff"; font.family: Theme.font; font.pixelSize: 13 }
                    TapHandler { onTapped: { ServiceActions.stop(confirmSvc.service, true); confirmSvc.visible = false } }
                }
            }
        }
    }

    // Ending a process is irreversible, so it always takes an explicit second click.
    Rectangle {
        id: confirmEnd
        property int pid: -1
        property string name: ""
        property var hosted: []
        function ask(p, n) { pid = p; name = n; hosted = ServiceModel.servicesForPid(p); visible = true }
        visible: false
        anchors.centerIn: parent
        width: hosted.length ? 480 : 420
        height: endCol.implicitHeight + 36
        radius: Theme.radius
        color: Theme.surface2
        border.color: Theme.accent
        z: 100
        // Swallow clicks so the view underneath does not react while asking.
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }
        Column {
            id: endCol
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.margins: 18
            spacing: 18
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: "end " + (confirmEnd.name || "process") + " (pid " + confirmEnd.pid + ")? "
                      + (confirmEnd.hosted.length
                         ? "it hosts " + confirmEnd.hosted.map(s => s.display).join(", ") + "; the service manager may restart it."
                         : "unsaved work in it is lost.")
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
                    visible: confirmEnd.hosted.length > 0
                    width: stopInsteadText.implicitWidth + 28; height: 32; radius: 16
                    color: "transparent"; border.color: Theme.accent
                    Text { id: stopInsteadText; anchors.centerIn: parent; text: "stop services instead"; color: Theme.text; font.family: Theme.font; font.pixelSize: 13 }
                    TapHandler {
                        onTapped: {
                            ServiceActions.stopMany(confirmEnd.hosted.map(s => s.name))
                            confirmEnd.visible = false
                        }
                    }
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
