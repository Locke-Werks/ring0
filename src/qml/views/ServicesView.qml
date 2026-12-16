// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Ring0

// Services as a living list: what runs, what it costs, what keeps crashing and
// what should not be set to auto. The detail pane answers "what happens if I
// stop this" before the stop happens.
Item {
    id: view
    readonly property color hue: Theme.views[8].hue
    readonly property color alert: Theme.accent
    readonly property color warn: "#f0a030"
    property string selected: ""
    readonly property var d: selected !== "" ? (ServiceModel.tick, ServiceModel.detail(selected)) : ({})
    readonly property bool busy: ServiceActions.busy.indexOf(selected) >= 0

    function focusService(name) {
        if (!name) return
        if (ServiceModel.indexOf(name) < 0) { search.text = ""; ServiceModel.filter = "" }
        selected = name
        Qt.callLater(() => {
            const i = ServiceModel.indexOf(name)
            if (i >= 0) { list.positionViewAtIndex(i, ListView.Center); list.currentIndex = i }
        })
    }

    function stateColor(s) {
        if (s === "running") return view.hue
        if (s === "stopped") return Theme.faint
        if (s === "paused") return Theme.dim
        return view.warn
    }
    function ago(ms) {
        if (!ms) return ""
        const s = Math.max(0, (Date.now() - ms) / 1000)
        if (s < 120) return Math.round(s) + "s ago"
        if (s < 7200) return Math.round(s / 60) + "m ago"
        if (s < 172800) return Math.round(s / 3600) + "h ago"
        return Math.round(s / 86400) + "d ago"
    }
    function span(s) {
        if (s < 0) return ""
        if (s < 120) return Math.round(s) + "s"
        if (s < 7200) return Math.round(s / 60) + "m"
        if (s < 172800) return (s / 3600).toFixed(1) + "h"
        return (s / 86400).toFixed(1) + "d"
    }
    function stamp(ms) {
        const t = new Date(ms)
        return Qt.formatDateTime(t, "MMM d  hh:mm")
    }
    // Stopping with running dependents shows the blast radius first.
    function askStop(name) {
        const radius = ServiceModel.blastRadius(name)
        if (radius.length === 0) { ServiceActions.stop(name, true); return }
        confirm.ask("stop", name, radius)
    }

    Connections {
        target: ServiceActions
        function onFailed(action, name, message) { toast.show(action + " " + name + ": " + message, true) }
        function onSucceeded(action, name) { toast.show(action + " " + ServiceModel.displayName(name) + ": done", false) }
    }

    component Pill: Rectangle {
        id: pill
        property string label
        property bool active: false
        property bool danger: false
        property bool enabledPill: true
        property color tint: Theme.views[8].hue
        signal clicked()
        implicitHeight: 24
        implicitWidth: pillText.implicitWidth + 20
        radius: 12
        opacity: enabledPill ? 1 : 0.35
        color: active ? Qt.rgba(tint.r, tint.g, tint.b, 0.22)
             : pillHover.hovered && enabledPill ? (danger ? Theme.accent : Theme.surface2) : "transparent"
        border.color: danger ? Theme.accent : active ? tint : Theme.line
        Behavior on color { ColorAnimation { duration: 120 } }
        Text {
            id: pillText
            anchors.centerIn: parent
            text: pill.label
            color: pill.danger && pillHover.hovered && pill.enabledPill ? "#ffffff" : pill.active ? Theme.text : Theme.dim
            font.family: Theme.font; font.pixelSize: 12
        }
        HoverHandler { id: pillHover; cursorShape: pill.enabledPill ? Qt.PointingHandCursor : Qt.ArrowCursor }
        TapHandler { enabled: pill.enabledPill; onTapped: pill.clicked() }
    }

    component Caption: Text {
        color: Theme.dim; font.family: Theme.font; font.pixelSize: 12; font.letterSpacing: 0.4
    }

    // What a service needs (left) and what needs it (right), wired to the service in
    // the middle. `hot` names go down with it and are drawn in the alert color.
    component DepGraph: Item {
        id: g
        property var needs: []
        property var neededBy: []
        property string center: ""
        property var hot: []
        signal picked(string name)
        readonly property color hue: Theme.views[8].hue
        readonly property int rows: Math.max(needs.length, neededBy.length, 1)
        readonly property real colW: (width - 40) / 3
        implicitHeight: rows * 28 + 8
        function nodeY(i, n) { return (height - n * 28) / 2 + i * 28 + 3 }
        function isHot(n) { return hot.indexOf(String(n).toLowerCase()) >= 0 }

        onNeedsChanged: wires.requestPaint()
        onNeededByChanged: wires.requestPaint()
        onHotChanged: wires.requestPaint()
        onWidthChanged: wires.requestPaint()
        onHeightChanged: wires.requestPaint()

        Canvas {
            id: wires
            anchors.fill: parent
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                ctx.lineWidth = 1.25
                const cy = g.height / 2
                const cx0 = g.colW + 20, cx1 = 2 * g.colW + 20
                for (let i = 0; i < g.needs.length; ++i) {
                    const y = g.nodeY(i, g.needs.length) + 11
                    ctx.strokeStyle = String(Theme.line)
                    ctx.beginPath(); ctx.moveTo(g.colW, y)
                    ctx.bezierCurveTo(g.colW + 12, y, cx0 - 12, cy, cx0, cy); ctx.stroke()
                }
                for (let j = 0; j < g.neededBy.length; ++j) {
                    const y2 = g.nodeY(j, g.neededBy.length) + 11
                    ctx.strokeStyle = g.isHot(g.neededBy[j].name) ? String(Theme.accent) : String(Theme.line)
                    ctx.beginPath(); ctx.moveTo(cx1, cy)
                    ctx.bezierCurveTo(cx1 + 12, cy, cx1 + 28, y2, cx1 + 40, y2); ctx.stroke()
                }
            }
        }

        Repeater {
            model: g.needs
            delegate: DepNode {
                required property var modelData
                required property int index
                entry: modelData
                graph: g
                x: 0; y: g.nodeY(index, g.needs.length); width: g.colW
            }
        }
        Rectangle {
            x: g.colW + 20; y: g.height / 2 - 13
            width: g.colW; height: 26; radius: 5
            color: Qt.rgba(g.hue.r, g.hue.g, g.hue.b, 0.3)
            border.color: g.hue
            Text {
                anchors.fill: parent; anchors.leftMargin: 8; anchors.rightMargin: 8
                verticalAlignment: Text.AlignVCenter; horizontalAlignment: Text.AlignHCenter
                text: g.center; color: Theme.text; font.family: Theme.font; font.pixelSize: 11; elide: Text.ElideRight
            }
        }
        Repeater {
            model: g.neededBy
            delegate: DepNode {
                required property var modelData
                required property int index
                entry: modelData
                graph: g
                hotNode: g.isHot(modelData.name)
                x: 2 * g.colW + 40; y: g.nodeY(index, g.neededBy.length); width: g.colW
            }
        }
        Text {
            visible: g.needs.length === 0
            x: 0; y: g.height / 2 - 8
            text: "needs nothing"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11
        }
        Text {
            visible: g.neededBy.length === 0
            x: 2 * g.colW + 40; y: g.height / 2 - 8
            text: "nothing needs it"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11
        }
    }

    component DepNode: Rectangle {
        id: node
        property Item graph
        property var entry: ({})
        property bool hotNode: false
        height: 22; radius: 4
        readonly property bool up: entry.state && entry.state !== "stopped" && entry.state !== "missing"
        color: hotNode ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.3)
             : up ? Qt.rgba(Theme.views[8].hue.r, Theme.views[8].hue.g, Theme.views[8].hue.b, 0.14) : Theme.surface2
        border.color: entry.state === "missing" ? Theme.accent : hotNode ? Theme.accent : "transparent"
        Behavior on color { ColorAnimation { duration: 160 } }
        Text {
            anchors.fill: parent; anchors.leftMargin: 8; anchors.rightMargin: 8
            verticalAlignment: Text.AlignVCenter
            text: node.entry.name || ""
            color: node.up || node.hotNode ? Theme.text : Theme.dim
            font.family: Theme.mono; font.pixelSize: 10; elide: Text.ElideRight
        }
        HoverHandler { cursorShape: node.entry.group ? Qt.ArrowCursor : Qt.PointingHandCursor }
        TapHandler { onTapped: if (!node.entry.group && node.entry.state !== "missing") node.graph.picked(node.entry.name) }
    }


    // First, second and later failure responses plus the reset window. Restart is the
    // only action offered for editing; reboot and run-command entries show as they are.
    component RecoveryEditor: ColumnLayout {
        id: rec
        property string service: ""
        property var actions: []
        property real resetDays: 0
        property bool dirty: false
        property var types: [0, 0, 0]
        property var delays: [60, 60, 60]
        property string resetText: "1"
        readonly property color hue: Theme.views[8].hue
        spacing: 6

        function load() {
            const t = [0, 0, 0], dl = [60, 60, 60]
            for (let i = 0; i < 3; ++i) {
                const a = actions[Math.min(i, actions.length - 1)]
                if (a) { t[i] = a.type; dl[i] = Math.round(a.delayS) }
            }
            types = t; delays = dl
            resetText = String(Math.round(resetDays * 100) / 100)
            dirty = false
        }
        onServiceChanged: load()
        onActionsChanged: if (!dirty) load()
        onResetDaysChanged: if (!dirty) load()

        Text { text: "recovery"; color: Theme.dim; font.family: Theme.font; font.pixelSize: 12; font.letterSpacing: 0.4 }
        Repeater {
            model: ["first failure", "second failure", "after that"]
            delegate: RowLayout {
                id: arow
                required property string modelData
                required property int index
                spacing: 6
                Text { Layout.preferredWidth: 96; text: arow.modelData; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
                Repeater {
                    model: rec.types[arow.index] >= 2 ? [rec.types[arow.index] === 2 ? "reboot" : "run command"] : ["none", "restart"]
                    delegate: Pill {
                        required property string modelData
                        required property int index
                        label: modelData
                        active: rec.types[arow.index] >= 2 || rec.types[arow.index] === index
                        enabledPill: rec.enabled && rec.types[arow.index] < 2
                        onClicked: { const t = rec.types.slice(); t[arow.index] = index; rec.types = t; rec.dirty = true }
                    }
                }
                Text {
                    visible: rec.types[arow.index] === 1
                    text: "after"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11
                }
                Rectangle {
                    visible: rec.types[arow.index] === 1
                    Layout.preferredWidth: 48; Layout.preferredHeight: 22; radius: 4; color: Theme.surface2
                    border.color: delayIn.activeFocus ? rec.hue : Theme.line
                    TextInput {
                        id: delayIn
                        anchors.fill: parent; anchors.margins: 4
                        horizontalAlignment: TextInput.AlignRight
                        text: String(rec.delays[arow.index])
                        validator: IntValidator { bottom: 0; top: 86400 }
                        color: Theme.text; font.family: Theme.mono; font.pixelSize: 11
                        onTextEdited: { const d = rec.delays.slice(); d[arow.index] = Number(text) || 0; rec.delays = d; rec.dirty = true }
                    }
                }
                Text {
                    visible: rec.types[arow.index] === 1
                    text: "s"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11
                }
            }
        }
        RowLayout {
            spacing: 6
            Text { Layout.preferredWidth: 96; text: "reset count after"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
            Rectangle {
                Layout.preferredWidth: 48; Layout.preferredHeight: 22; radius: 4; color: Theme.surface2
                border.color: resetIn.activeFocus ? rec.hue : Theme.line
                TextInput {
                    id: resetIn
                    anchors.fill: parent; anchors.margins: 4
                    horizontalAlignment: TextInput.AlignRight
                    text: rec.resetText
                    validator: DoubleValidator { bottom: 0; top: 365 }
                    color: Theme.text; font.family: Theme.mono; font.pixelSize: 11
                    onTextEdited: { rec.resetText = text; rec.dirty = true }
                }
            }
            Text { text: "days"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
            Item { Layout.fillWidth: true }
            Pill {
                label: "revert"; visible: rec.dirty
                onClicked: rec.load()
            }
            Pill {
                label: "apply"; visible: rec.dirty; active: true
                enabledPill: rec.enabled
                onClicked: {
                    const out = []
                    for (let i = 0; i < 3; ++i) out.push({ type: rec.types[i], delayS: rec.delays[i] })
                    // Trailing "none" entries add nothing, and an all-none list clears recovery.
                    while (out.length && out[out.length - 1].type === 0) out.pop()
                    ServiceActions.setRecovery(rec.service, Number(rec.resetText) || 0, out)
                    rec.dirty = false
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        // Header: counts, search, sort lenses.
        RowLayout {
            Layout.fillWidth: true
            spacing: 14
            Text { text: "services"; color: Theme.text; font.family: Theme.font; font.pixelSize: 22 }
            Text {
                text: ServiceModel.loading ? "reading the service manager…" : ServiceModel.running + " running of " + ServiceModel.total
                color: Theme.dim; font.family: Theme.font; font.pixelSize: 13
                Layout.alignment: Qt.AlignBaseline
            }
            Item { Layout.fillWidth: true }
            Rectangle {
                Layout.preferredWidth: 240; Layout.preferredHeight: 28
                radius: 14; color: Theme.surface; border.color: search.activeFocus ? view.hue : Theme.line
                TextInput {
                    id: search
                    anchors.fill: parent; anchors.leftMargin: 14; anchors.rightMargin: 14
                    verticalAlignment: TextInput.AlignVCenter
                    color: Theme.text; font.family: Theme.font; font.pixelSize: 13
                    selectByMouse: true
                    onTextChanged: ServiceModel.filter = text
                    Keys.onEscapePressed: text = ""
                }
                Text {
                    visible: search.text === "" && !search.activeFocus
                    anchors.verticalCenter: parent.verticalCenter; x: 14
                    text: "filter services"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 13
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Repeater {
                model: [
                    { k: "state", t: "state" }, { k: "name", t: "name" }, { k: "cpu", t: "cpu" },
                    { k: "memory", t: "memory" }, { k: "failures", t: "failures" },
                    { k: "audit", t: "startup audit" }, { k: "trust", t: "trust" }, { k: "startup", t: "startup type" }
                ]
                delegate: Pill {
                    required property var modelData
                    label: modelData.t
                    active: ServiceModel.sortKey === modelData.k
                    onClicked: ServiceModel.sortKey = modelData.k
                }
            }
            Item { Layout.fillWidth: true }
            Pill {
                visible: ServiceModel.flapping.length > 0
                label: ServiceModel.flapping.length + " flapping"
                tint: view.alert; active: true
                onClicked: ServiceModel.sortKey = "failures"
            }
            Pill {
                visible: ServiceModel.auditCount > 0
                label: ServiceModel.auditCount + " auto but idle"
                onClicked: ServiceModel.sortKey = "audit"
            }
            Pill {
                visible: ServiceModel.findingCount > 0
                label: ServiceModel.findingCount + " with findings"
                tint: view.warn; active: true
                onClicked: ServiceModel.sortKey = "trust"
            }
        }

        // Flapping services lead: a crash loop is the one thing worth seeing first.
        Panel {
            Layout.fillWidth: true
            Layout.preferredHeight: 44
            visible: ServiceModel.flapping.length > 0
            hue: view.alert
            heat: 0.8
            Row {
                anchors.fill: parent; anchors.leftMargin: 14
                spacing: 10
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: "crash loops, last 30 days"
                    color: view.alert; font.family: Theme.font; font.pixelSize: 12
                }
                Repeater {
                    model: ServiceModel.flapping.slice(0, 6)
                    delegate: Pill {
                        required property var modelData
                        anchors.verticalCenter: parent.verticalCenter
                        label: modelData.display + "  ·  " + modelData.crashes + "×, last " + view.ago(modelData.lastCrash)
                        tint: view.alert
                        active: view.selected === modelData.name
                        onClicked: view.focusService(modelData.name)
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            // The list.
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 26
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 34; anchors.rightMargin: 10
                        spacing: 0
                        Caption { text: "service"; Layout.fillWidth: true }
                        Caption { text: "startup"; Layout.preferredWidth: 92 }
                        Caption { text: "host cpu"; Layout.preferredWidth: 150 }
                        Caption { text: "memory"; Layout.preferredWidth: 78; horizontalAlignment: Text.AlignRight }
                        Caption { text: "up"; Layout.preferredWidth: 58; horizontalAlignment: Text.AlignRight }
                        Caption { text: ""; Layout.preferredWidth: 64 }
                    }
                    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.line }
                }

                ListView {
                    SmoothWheel { flick: list }
                    id: list
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: ServiceModel
                    boundsBehavior: Flickable.StopAtBounds
                    cacheBuffer: 400
                    highlightFollowsCurrentItem: false
                    ScrollBar.vertical: ScrollBar {
                        policy: ScrollBar.AsNeeded
                        contentItem: Rectangle { implicitWidth: 4; radius: 2; color: Theme.faint }
                    }

                    delegate: Item {
                        id: row
                        required property int index
                        required property string name
                        required property string display
                        required property string status
                        required property string startup
                        required property bool trigger
                        required property int pid
                        required property double cpu
                        required property double memory
                        required property double uptime
                        required property int crashes
                        required property bool flapping
                        required property bool audit
                        required property int findings
                        required property string trust
                        required property int cohosted
                        required property double share
                        readonly property bool isSel: view.selected === name
                        readonly property bool rowBusy: ServiceActions.busy.indexOf(name) >= 0

                        width: list.width
                        height: 40

                        Rectangle {
                            anchors.fill: parent; anchors.leftMargin: 2; anchors.rightMargin: 2
                            radius: 4
                            color: row.isSel ? Qt.rgba(view.hue.r, view.hue.g, view.hue.b, 0.13)
                                 : rowHover.hovered ? "#101010" : "transparent"
                            Behavior on color { ColorAnimation { duration: 120 } }
                        }
                        Rectangle {
                            x: 2; width: 3; radius: 1.5
                            anchors.verticalCenter: parent.verticalCenter
                            height: row.isSel ? 22 : 0
                            color: view.hue
                            Behavior on height { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
                        }

                        RowLayout {
                            anchors.fill: parent; anchors.leftMargin: 14; anchors.rightMargin: 10
                            spacing: 0

                            // State dot; pending states and actions in flight breathe.
                            Rectangle {
                                Layout.preferredWidth: 8; Layout.preferredHeight: 8
                                Layout.rightMargin: 12
                                radius: 4
                                color: row.flapping ? view.alert : view.stateColor(row.status)
                                SequentialAnimation on opacity {
                                    running: row.rowBusy || (row.status !== "running" && row.status !== "stopped" && row.status !== "paused")
                                    loops: Animation.Infinite
                                    alwaysRunToEnd: true
                                    NumberAnimation { to: 0.25; duration: 450 }
                                    NumberAnimation { to: 1; duration: 450 }
                                }
                            }
                            Column {
                                Layout.fillWidth: true
                                spacing: 1
                                Text {
                                    width: parent.width
                                    text: row.display
                                    color: row.status === "stopped" ? Theme.dim : Theme.text
                                    font.family: Theme.font; font.pixelSize: 13
                                    elide: Text.ElideRight
                                }
                                Text {
                                    width: parent.width
                                    text: row.name + (row.pid > 0 ? "  ·  pid " + row.pid : "")
                                          + (row.cohosted > 1 ? "  ·  shares host with " + (row.cohosted - 1) : "")
                                    color: Theme.faint; font.family: Theme.mono; font.pixelSize: 10
                                    elide: Text.ElideRight
                                }
                            }
                            Text {
                                Layout.preferredWidth: 92
                                text: row.startup + (row.trigger ? " · trig" : "")
                                color: row.audit ? view.warn : row.startup === "disabled" ? Theme.faint : Theme.dim
                                font.family: Theme.font; font.pixelSize: 12
                            }
                            Item {
                                Layout.preferredWidth: 150; Layout.fillHeight: true
                                visible: row.pid > 0
                                Sparkline {
                                    anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter
                                    width: 90; height: 22
                                    values: (ServiceModel.tick, row.pid > 0 ? ServiceModel.cpuSeries(row.pid, 60) : [])
                                    samples: 60
                                    color: view.hue
                                    maxValue: -1
                                    minScale: 2
                                    lineWidth: 1.25
                                }
                                // In a shared host, the busy service's slice of the host.
                                Text {
                                    anchors.right: parent.right; anchors.rightMargin: 6
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: row.share >= 0 && row.cohosted > 1
                                          ? (row.cpu * row.share).toFixed(1) + "%"
                                          : row.cpu.toFixed(1) + "%"
                                    color: row.share > 0.5 && row.cpu > 1 ? view.hue : Theme.dim
                                    font.family: Theme.mono; font.pixelSize: 11
                                }
                            }
                            Item { Layout.preferredWidth: 150; visible: row.pid <= 0 }
                            Text {
                                Layout.preferredWidth: 78
                                horizontalAlignment: Text.AlignRight
                                text: row.pid > 0 ? Theme.bytes(row.memory) : ""
                                color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11
                            }
                            Text {
                                Layout.preferredWidth: 58
                                horizontalAlignment: Text.AlignRight
                                text: view.span(row.uptime)
                                color: Theme.faint; font.family: Theme.mono; font.pixelSize: 11
                            }
                            Row {
                                Layout.preferredWidth: 64
                                layoutDirection: Qt.RightToLeft
                                spacing: 4
                                Rectangle {
                                    visible: row.crashes > 0
                                    width: crashText.implicitWidth + 10; height: 18; radius: 9
                                    color: Qt.rgba(view.alert.r, view.alert.g, view.alert.b, row.flapping ? 0.35 : 0.15)
                                    Text { id: crashText; anchors.centerIn: parent; text: row.crashes + "×"; color: Theme.text; font.family: Theme.mono; font.pixelSize: 10 }
                                }
                                Rectangle {
                                    visible: row.findings > 0
                                    width: 18; height: 18; radius: 9
                                    color: "transparent"; border.color: view.warn
                                    Text { anchors.centerIn: parent; text: "!"; color: view.warn; font.family: Theme.font; font.pixelSize: 11; font.bold: true }
                                }
                            }
                        }

                        HoverHandler { id: rowHover }
                        TapHandler { onTapped: { view.selected = row.name; list.currentIndex = row.index } }
                        TapHandler {
                            acceptedButtons: Qt.RightButton
                            onTapped: {
                                view.selected = row.name
                                if (row.pid > 0) ProcessMenus.open({ pid: row.pid, name: SnapshotBridge.processName(row.pid) })
                            }
                        }
                    }

                    Text {
                        anchors.centerIn: parent
                        visible: list.count === 0 && !ServiceModel.loading
                        text: ServiceModel.error !== "" ? ServiceModel.error : "no services match"
                        color: Theme.dim; font.family: Theme.font; font.pixelSize: 14
                    }
                }
            }

            // Detail.
            Panel {
                Layout.preferredWidth: 480
                Layout.fillHeight: true
                hue: view.hue
                heat: (view.d.findings || []).length ? 0.5 : 0.15

                Text {
                    anchors.centerIn: parent
                    visible: view.selected === ""
                    text: "select a service"
                    color: Theme.dim; font.family: Theme.font; font.pixelSize: 14
                }

                Flickable {
                    SmoothWheel { flick: detailFlick }
                    id: detailFlick
                    anchors.fill: parent
                    anchors.margins: 16
                    visible: view.selected !== "" && view.d.name !== undefined
                    clip: true
                    contentHeight: dcol.implicitHeight
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {
                        policy: ScrollBar.AsNeeded
                        contentItem: Rectangle { implicitWidth: 4; radius: 2; color: Theme.faint }
                    }

                    ColumnLayout {
                        id: dcol
                        width: detailFlick.width - 8
                        spacing: 14

                        // Identity and controls.
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            RowLayout {
                                spacing: 10
                                Rectangle {
                                    Layout.preferredWidth: 10; Layout.preferredHeight: 10; radius: 5
                                    color: view.stateColor(view.d.state || "")
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: view.d.display || view.d.name || ""
                                    color: Theme.text; font.family: Theme.font; font.pixelSize: 18
                                    elide: Text.ElideRight
                                }
                            }
                            Text {
                                text: (view.d.name || "") + "  ·  " + (view.d.state || "") + (view.busy ? "  ·  working…" : "")
                                      + (view.d.uptime >= 0 ? "  ·  up " + view.span(view.d.uptime) : "")
                                color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: (view.d.exitText || "") !== ""
                                text: view.d.exitText || ""
                                color: view.warn; font.family: Theme.font; font.pixelSize: 12
                            }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 6
                            readonly property bool stopped: view.d.state === "stopped"
                            Pill { label: "start"; visible: parent.stopped; enabledPill: !view.busy && view.d.startup !== "disabled"; onClicked: ServiceActions.start(view.selected) }
                            Pill { label: "stop"; visible: !parent.stopped; enabledPill: !view.busy && view.d.canStop; onClicked: view.askStop(view.selected) }
                            Pill { label: "restart"; visible: !parent.stopped; enabledPill: !view.busy && view.d.canStop; onClicked: ServiceActions.restart(view.selected) }
                            Pill {
                                label: view.d.state === "paused" ? "continue" : "pause"
                                visible: view.d.canPause || view.d.state === "paused"
                                enabledPill: !view.busy
                                onClicked: view.d.state === "paused" ? ServiceActions.resume(view.selected) : ServiceActions.pause(view.selected)
                            }
                            Pill { label: "host process"; visible: view.d.pid > 0; onClicked: win.inspectPid(view.d.pid) }
                            Pill {
                                label: "events"
                                onClicked: win.showEvents({ service: view.selected, provider: "Service Control Manager" })
                            }
                            Pill { label: "open location"; visible: (view.d.judged || "") !== ""; onClicked: ServiceActions.openLocation(view.d.judged) }
                        }

                        Text {
                            Layout.fillWidth: true
                            visible: text !== ""
                            text: view.d.description || ""
                            color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }

                        // Findings first among the facts: they are why anyone looks.
                        Repeater {
                            model: view.d.findings || []
                            delegate: RowLayout {
                                required property string modelData
                                Layout.fillWidth: true
                                spacing: 8
                                Rectangle { Layout.preferredWidth: 4; Layout.preferredHeight: 14; radius: 2; color: view.warn }
                                Text { Layout.fillWidth: true; text: parent.modelData; color: Theme.text; font.family: Theme.font; font.pixelSize: 12; wrapMode: Text.WrapAnywhere }
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: view.d.audit === true
                            text: view.d.auditNote || ""
                            color: view.warn; font.family: Theme.font; font.pixelSize: 12; wrapMode: Text.WordWrap
                        }

                        // Startup type, delayed auto included. Disabling takes a second click.
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Caption { text: "startup" + (view.d.trigger ? "  ·  also trigger-started" : "") }
                            Row {
                                spacing: 6
                                Repeater {
                                    model: ["auto", "delayed", "manual", "disabled"]
                                    delegate: Pill {
                                        required property string modelData
                                        label: modelData
                                        active: view.d.startup === modelData
                                        enabledPill: !view.busy
                                        onClicked: {
                                            if (view.d.startup === modelData) return
                                            if (modelData === "disabled") confirm.ask("disable", view.selected, ServiceModel.blastRadius(view.selected))
                                            else ServiceActions.setStartup(view.selected, modelData)
                                        }
                                    }
                                }
                            }
                        }

                        // Host load.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: view.d.pid > 0
                            spacing: 6
                            Caption {
                                text: "host " + (SnapshotBridge.processName(view.d.pid) || "") + "  ·  pid " + view.d.pid
                                      + "  ·  " + (view.d.cpu || 0).toFixed(1) + "% cpu  ·  " + Theme.bytes(view.d.memory || 0)
                            }
                            Item {
                                Layout.fillWidth: true; Layout.preferredHeight: 46
                                Sparkline {
                                    anchors.fill: parent
                                    values: (ServiceModel.tick, view.d.pid > 0 ? ServiceModel.cpuSeries(view.d.pid, 120) : [])
                                    samples: 120; color: view.hue; maxValue: -1; minScale: 2; lineWidth: 1.5
                                }
                            }
                            Item {
                                Layout.fillWidth: true; Layout.preferredHeight: 28
                                Sparkline {
                                    anchors.fill: parent
                                    values: (ServiceModel.tick, view.d.pid > 0 ? ServiceModel.memSeries(view.d.pid, 120) : [])
                                    samples: 120; color: Theme.dim; maxValue: -1; fill: false; lineWidth: 1.25
                                }
                            }
                        }

                        // Shared host split, from per-thread service tags.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: (view.d.cohosts || []).length > 1
                            spacing: 5
                            Caption { text: "inside this host, by thread service tag" }
                            Repeater {
                                model: (view.d.cohosts || []).slice().sort((a, b) => b.share - a.share)
                                delegate: RowLayout {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text {
                                        Layout.preferredWidth: 160
                                        text: modelData.name
                                        color: modelData.name === view.selected ? view.hue : Theme.text
                                        font.family: Theme.mono; font.pixelSize: 11; elide: Text.ElideRight
                                        TapHandler { onTapped: view.focusService(parent.modelData.name) }
                                    }
                                    Rectangle {
                                        Layout.fillWidth: true; Layout.preferredHeight: 6; radius: 3
                                        color: Theme.surface2
                                        Rectangle {
                                            width: parent.width * Math.max(0, Math.min(1, modelData.share)); height: parent.height; radius: 3
                                            color: view.hue
                                            Behavior on width { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
                                        }
                                    }
                                    Text {
                                        Layout.preferredWidth: 44; horizontalAlignment: Text.AlignRight
                                        text: modelData.share >= 0 ? Math.round(modelData.share * 100) + "%" : "?"
                                        color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11
                                    }
                                }
                            }
                        }

                        // Triggers in plain words.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: (view.d.triggers || []).length > 0
                            spacing: 4
                            Caption { text: "triggers" }
                            Repeater {
                                model: view.d.triggers || []
                                delegate: Text {
                                    required property string modelData
                                    Layout.fillWidth: true
                                    text: modelData
                                    color: Theme.text; font.family: Theme.font; font.pixelSize: 12; wrapMode: Text.WrapAnywhere
                                }
                            }
                        }

                        // Dependency graph: what it needs on the left, what needs it on the right.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: (view.d.dependsOn || []).length + (view.d.dependents || []).length > 0
                            spacing: 6
                            Caption { text: "dependencies" + (confirm.visible ? "  ·  highlighted: goes down with it" : "") }
                            DepGraph {
                                Layout.fillWidth: true
                                needs: view.d.dependsOn || []
                                neededBy: view.d.dependents || []
                                center: view.d.display || view.d.name || ""
                                hot: confirm.visible ? confirm.affected.map(r => r.name.toLowerCase()) : []
                                onPicked: name => view.focusService(name)
                            }
                        }

                        // Recovery and history.
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Caption {
                                text: "failures, last 30 days  ·  " + (view.d.crashes || 0) + " crash" + (view.d.crashes === 1 ? "" : "es")
                                      + (view.d.startFailures ? ", " + view.d.startFailures + " start failure" + (view.d.startFailures === 1 ? "" : "s") : "")
                                      + (view.d.lastCrash ? "  ·  last " + view.ago(view.d.lastCrash) : "")
                            }
                            Repeater {
                                model: (view.d.events || []).slice(0, 12)
                                delegate: RowLayout {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Rectangle {
                                        Layout.preferredWidth: 6; Layout.preferredHeight: 6; radius: 3
                                        color: modelData.level >= 3 ? view.alert : modelData.level === 2 ? view.warn : Theme.faint
                                    }
                                    Text { text: view.stamp(modelData.t); color: Theme.faint; font.family: Theme.mono; font.pixelSize: 11 }
                                    Text { Layout.fillWidth: true; text: modelData.text; color: Theme.text; font.family: Theme.font; font.pixelSize: 12; elide: Text.ElideRight }
                                }
                            }
                            RecoveryEditor {
                                Layout.fillWidth: true
                                service: view.selected
                                actions: view.d.actions || []
                                resetDays: view.d.resetDays || 0
                                enabled: !view.busy
                            }
                        }

                        // Identity facts.
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Caption { text: "identity" }
                            Repeater {
                                model: [
                                    { k: "runs as", v: view.d.account || "" },
                                    { k: "sid type", v: view.d.sidType || "" },
                                    { k: "group", v: view.d.group || "" },
                                    { k: "command", v: view.d.command || "" },
                                    { k: "service dll", v: view.d.serviceDll || "" },
                                    { k: "signature", v: view.d.trust === "signed" ? "signed · " + (view.d.signer || "unknown signer") : (view.d.trust || "checking…") },
                                    { k: "privileges", v: (view.d.privileges || []).join(", ") }
                                ].filter(x => x.v !== "")
                                delegate: RowLayout {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 10
                                    Text { Layout.preferredWidth: 80; text: modelData.k; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.v
                                        color: modelData.k === "signature" && view.d.trust !== "signed" && view.d.trust ? view.alert : Theme.dim
                                        font.family: modelData.k === "privileges" || modelData.k === "runs as" ? Theme.font : Theme.mono
                                        font.pixelSize: 11; wrapMode: Text.WrapAnywhere
                                    }
                                }
                            }
                        }

                        Pill {
                            label: "delete service…"
                            danger: true
                            enabledPill: !view.busy
                            onClicked: confirm.ask("delete", view.selected, ServiceModel.blastRadius(view.selected))
                        }
                        Item { Layout.preferredHeight: 8 }
                    }
                }
            }
        }
    }

    // One confirm for every irreversible or wide-reaching service action. It names
    // the blast radius so the cost is read before the click.
    Rectangle {
        id: confirm
        property string action: ""
        property string service: ""
        property var affected: []
        function ask(a, s, r) { action = a; service = s; affected = r || []; visible = true }
        visible: false
        anchors.centerIn: parent
        width: 460
        height: confirmCol.implicitHeight + 36
        radius: Theme.radius
        color: Theme.surface2
        border.color: Theme.accent
        z: 100
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }
        Column {
            id: confirmCol
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.margins: 18
            spacing: 14
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                color: Theme.text; font.family: Theme.font; font.pixelSize: 14
                text: {
                    const n = ServiceModel.displayName(confirm.service)
                    const k = confirm.affected.length
                    const also = k ? " this also stops " + k + " running service" + (k === 1 ? "" : "s") + ":" : ""
                    if (confirm.action === "stop") return "stop " + n + "?" + also
                    if (confirm.action === "disable") return "disable " + n + "? it will not start again until re-enabled." + (k ? " " + k + " running service" + (k === 1 ? " depends" : "s depend") + " on it." : "")
                    return "delete " + n + " from the service manager? this cannot be undone; the binary stays on disk." + (k ? " " + k + " running service" + (k === 1 ? " depends" : "s depend") + " on it." : "")
                }
            }
            Flow {
                width: parent.width
                spacing: 6
                visible: confirm.affected.length > 0
                Repeater {
                    model: confirm.affected
                    delegate: Rectangle {
                        required property var modelData
                        height: 22; width: rt.implicitWidth + 16; radius: 4
                        color: Qt.rgba(view.alert.r, view.alert.g, view.alert.b, 0.2)
                        Text { id: rt; anchors.centerIn: parent; text: parent.modelData.display || parent.modelData.name; color: Theme.text; font.family: Theme.font; font.pixelSize: 11 }
                    }
                }
            }
            Row {
                anchors.right: parent.right
                spacing: 10
                Rectangle {
                    width: 96; height: 32; radius: 16
                    color: "transparent"; border.color: Theme.faint
                    Text { anchors.centerIn: parent; text: "cancel"; color: Theme.text; font.family: Theme.font; font.pixelSize: 13 }
                    TapHandler { onTapped: confirm.visible = false }
                }
                Rectangle {
                    width: 120; height: 32; radius: 16
                    color: Theme.accent
                    Text {
                        anchors.centerIn: parent
                        text: confirm.action === "stop" ? (confirm.affected.length ? "stop all" : "stop")
                            : confirm.action === "disable" ? "disable" : "delete it"
                        color: "#ffffff"; font.family: Theme.font; font.pixelSize: 13
                    }
                    TapHandler {
                        onTapped: {
                            if (confirm.action === "stop") ServiceActions.stop(confirm.service, true)
                            else if (confirm.action === "disable") ServiceActions.setStartup(confirm.service, "disabled")
                            else ServiceActions.remove(confirm.service)
                            confirm.visible = false
                        }
                    }
                }
            }
        }
    }

    Toast { id: toast }
}
