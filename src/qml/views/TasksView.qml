// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Ring0

// Task Scheduler without the folder tree: one flat list, third-party tasks
// first, Microsoft's in-box tasks folded behind a toggle. The week ahead and the
// week behind sit on top because "what fires when" and "what failed" are the two
// questions the stock console makes hardest to answer.
Item {
    id: view
    readonly property color hue: Theme.views[10].hue
    readonly property color alert: Theme.accent
    readonly property color okColor: Theme.views[3].hue

    property string query: ""
    property bool showBuiltin: false
    property bool findingsOnly: false
    property string selectedPath: ""
    property string pendingFocus: ""
    property bool loadedOnce: false
    property string confirmDelete: ""

    readonly property var all: TaskActions.tasks
    readonly property var selected: {
        for (const t of all) if (t.path === selectedPath) return t
        return null
    }
    readonly property int builtinCount: all.filter(t => t.builtin).length

    readonly property var shown: {
        const q = query.trim().toLowerCase()
        const r = all.filter(t => (showBuiltin || !t.builtin || t.maxLevel >= 2 || t.path === selectedPath)
                             && (!findingsOnly || t.maxLevel >= 2)
                             && (q === "" || t.search.indexOf(q) >= 0))
        // Third-party first, then by worst finding, then by name.
        return r.sort((a, b) => (a.builtin - b.builtin) || (b.maxLevel - a.maxLevel) || a.path.localeCompare(b.path))
    }

    function focusTask(path) {
        if (!path) return
        if (!loadedOnce) { pendingFocus = path; load(); return }
        selectedPath = path
        const i = shown.findIndex(t => t.path === path)
        if (i >= 0) list.positionViewAtIndex(i, ListView.Center)
    }

    function load() {
        loadedOnce = true
        TaskActions.refresh()
        TaskActions.refreshHistory()
    }

    onVisibleChanged: if (visible && !loadedOnce) load()
    Component.onCompleted: if (visible && !loadedOnce) load()

    onAllChanged: {
        if (pendingFocus !== "" && all.length) {
            const p = pendingFocus
            pendingFocus = ""
            focusTask(p)
        }
    }

    function when(ms) {
        if (!ms) return "never"
        const d = new Date(ms)
        const diff = ms - Date.now()
        const pad = n => n < 10 ? "0" + n : "" + n
        const clock = pad(d.getHours()) + ":" + pad(d.getMinutes())
        const a = Math.abs(diff) / 1000
        let rel
        if (a < 90) rel = Math.round(a) + "s"
        else if (a < 5400) rel = Math.round(a / 60) + "m"
        else if (a < 172800) rel = Math.round(a / 3600) + "h"
        else rel = Math.round(a / 86400) + "d"
        const day = (d.getMonth() + 1) + "/" + d.getDate()
        return day + " " + clock + "  (" + (diff >= 0 ? "in " + rel : rel + " ago") + ")"
    }
    function dur(ms) {
        const s = Math.round(ms / 1000)
        if (s < 60) return s + "s"
        if (s < 3600) return Math.floor(s / 60) + "m " + (s % 60) + "s"
        return Math.floor(s / 3600) + "h " + Math.round((s % 3600) / 60) + "m"
    }
    function levelColor(l) { return l >= 3 ? view.alert : l === 2 ? Theme.views[5].hue : Theme.dim }
    function runColor(r) { return r.state === "ok" ? view.okColor : r.state === "failed" ? view.alert : r.state === "running" ? view.hue : Theme.dim }

    // ---- timelines ----------------------------------------------------------

    readonly property var aheadLanes: ["time", "boot", "logon", "idle", "event", "session"]
    readonly property var ahead: {
        const now = Date.now()
        const counts = [0, 0, 0, 0, 0, 0]
        const marks = []
        for (const t of all) {
            if (!t.enabled) continue
            for (const ms of t.runTimes) {
                marks.push({ t: ms, lane: 0, level: t.maxLevel >= 3 ? 3 : t.builtin ? 0 : 1, id: t.path })
                counts[0]++
            }
            const seen = {}
            for (const tr of t.triggers) {
                const lane = aheadLanes.indexOf(tr.lane)
                if (lane <= 0 || !tr.enabled || seen[lane]) continue
                seen[lane] = true
                counts[lane]++
                // Not time-placed: stacked at "now" so the lane shows how many wait on it.
                marks.push({ t: now, lane: lane, level: t.maxLevel >= 3 ? 3 : t.builtin ? 0 : 1, id: t.path })
            }
        }
        const labels = ["scheduled", "at boot", "at logon", "on idle", "on event", "session"].map((l, i) => l + "  " + counts[i])
        return { marks: marks, lanes: labels }
    }
    readonly property var behindLanes: ["ok", "failed", "other"]
    readonly property var behind: {
        const marks = []
        const runs = TaskActions.runs
        for (let i = 0; i < runs.length; ++i) {
            const r = runs[i]
            const lane = r.state === "ok" ? 0 : r.state === "failed" ? 1 : 2
            marks.push({ t: r.start, dur: Math.max(r.dur, 1), lane: lane, level: lane === 1 ? 3 : lane === 0 ? 0 : 1, id: i })
        }
        return marks
    }
    readonly property var selectedRuns: selected ? TaskActions.runs.filter(r => r.task.toLowerCase() === selected.path.toLowerCase()).reverse() : []

    Connections {
        target: TaskActions
        function onFailed(action, path, message) { toast.show(action + " failed: " + message, true) }
        function onSucceeded(action, path) {
            toast.show(action + "  " + path.substring(path.lastIndexOf("\\") + 1), false)
            if (action === "delete" && path === view.selectedPath) view.selectedPath = ""
            if (action === "create" || action === "import") view.focusTask(path)
        }
        function onHistoryTurnedOn() { toast.show("task history turned on", false) }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        // Search and toggles.
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 32
                radius: Theme.radius
                color: Theme.surface
                border.color: search.activeFocus ? view.hue : Theme.line
                TextInput {
                    id: search
                    anchors.fill: parent; anchors.leftMargin: 12; anchors.rightMargin: 12
                    verticalAlignment: TextInput.AlignVCenter
                    color: Theme.text; selectionColor: view.hue
                    font.family: Theme.font; font.pixelSize: 13
                    onTextChanged: view.query = text
                    Keys.onEscapePressed: { text = ""; focus = false }
                }
                Text {
                    anchors.fill: search
                    verticalAlignment: Text.AlignVCenter
                    visible: !search.text && !search.activeFocus
                    text: "search  ·  name, path, command line, author"
                    color: Theme.faint; font: search.font
                }
            }
            Chip { label: "microsoft  " + view.builtinCount; on: view.showBuiltin; onClicked: view.showBuiltin = !view.showBuiltin }
            Chip { label: "findings only"; on: view.findingsOnly; onClicked: view.findingsOnly = !view.findingsOnly }
            Chip { label: TaskActions.loading ? "loading…" : "refresh"; onClicked: view.load() }
            Chip { label: "import xml…"; onClicked: TaskActions.importXml() }
            Chip { label: "new task…"; onClicked: editor.openCreate() }
        }

        // Week ahead.
        Panel {
            Layout.fillWidth: true
            Layout.preferredHeight: aheadStrip.implicitHeight + 34
            hue: view.hue
            title: "week ahead"
            PulseStrip {
                id: aheadStrip
                anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                anchors.margins: 8; anchors.topMargin: 0
                hue: view.hue
                from: Date.now() - 3600000
                to: Date.now() + 7 * 86400000
                lanes: view.ahead.lanes
                marks: view.ahead.marks
                onPicked: (m) => { if (m && m.id) view.focusTask(m.id) }
            }
        }

        // Week behind.
        Panel {
            Layout.fillWidth: true
            Layout.preferredHeight: behindStrip.implicitHeight + 34
            hue: view.hue
            title: TaskActions.historyLoading && TaskActions.runs.length === 0 ? "week behind  ·  reading history…"
                 : TaskActions.historyError !== "" ? "week behind  ·  " + TaskActions.historyError
                                                     : "week behind  ·  " + TaskActions.runs.length + " runs"
            PulseStrip {
                id: behindStrip
                anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                anchors.margins: 8; anchors.topMargin: 0
                hue: view.hue
                from: Date.now() - 7 * 86400000
                to: Date.now()
                lanes: view.behindLanes
                marks: view.behind
                onPicked: (m) => {
                    const r = m ? TaskActions.runs[m.id] : null
                    if (r) view.focusTask(r.task)
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12

            // The flat list.
            Panel {
                Layout.preferredWidth: Math.max(360, view.width * 0.42)
                Layout.fillHeight: true
                hue: view.hue
                Text {
                    visible: !TaskActions.loading && view.shown.length === 0
                    anchors.centerIn: parent
                    text: TaskActions.error !== "" ? TaskActions.error : "no tasks match"
                    color: Theme.faint; font.family: Theme.font; font.pixelSize: 13
                }
                ListView {
                    SmoothWheel { flick: list }
                    id: list
                    anchors.fill: parent
                    anchors.margins: 6
                    clip: true
                    spacing: 1
                    model: view.shown
                    ScrollBar.vertical: ScrollBar { contentItem: Rectangle { implicitWidth: 4; radius: 2; color: Theme.faint } }
                    delegate: Rectangle {
                        id: row
                        required property var modelData
                        readonly property bool sel: modelData.path === view.selectedPath
                        width: ListView.view.width
                        height: 44
                        radius: 4
                        color: sel ? Qt.rgba(view.hue.r, view.hue.g, view.hue.b, 0.16) : rowHover.hovered ? Theme.surface2 : "transparent"
                        HoverHandler { id: rowHover }
                        TapHandler { onTapped: view.selectedPath = row.modelData.path }
                        Rectangle {
                            x: 6; anchors.verticalCenter: parent.verticalCenter
                            width: 6; height: 6; radius: 3
                            visible: row.modelData.maxLevel >= 2
                            color: view.levelColor(row.modelData.maxLevel)
                        }
                        Column {
                            x: 18; y: 5
                            width: parent.width - x - stateText.implicitWidth - 18
                            spacing: 2
                            Text {
                                width: parent.width
                                text: row.modelData.name
                                color: row.modelData.enabled ? Theme.text : Theme.dim
                                font.family: Theme.font; font.pixelSize: 13
                                elide: Text.ElideRight
                            }
                            Text {
                                width: parent.width
                                text: row.modelData.folder + "  ·  " + (row.modelData.triggers.length ? row.modelData.triggers[0].text : "no triggers")
                                color: Theme.faint; font.family: Theme.font; font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }
                        Text {
                            id: stateText
                            anchors.right: parent.right; anchors.rightMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            text: !row.modelData.enabled ? "disabled" : row.modelData.state === "running" ? "running"
                                  : row.modelData.lastRun && !row.modelData.lastResultOk ? "last run failed" : ""
                            color: row.modelData.state === "running" ? view.hue : !row.modelData.enabled ? Theme.faint : view.alert
                            font.family: Theme.font; font.pixelSize: 11
                        }
                    }
                }
            }

            // Detail.
            Panel {
                Layout.fillWidth: true
                Layout.fillHeight: true
                hue: view.selected && view.selected.maxLevel >= 3 ? view.alert : view.hue
                heat: view.selected && view.selected.maxLevel >= 3 ? 0.8 : 0

                Text {
                    visible: !view.selected
                    anchors.centerIn: parent
                    text: "select a task"
                    color: Theme.faint; font.family: Theme.font; font.pixelSize: 14
                }

                Flickable {
                    SmoothWheel { flick: detailFlick }
                    id: detailFlick
                    visible: !!view.selected
                    anchors.fill: parent
                    anchors.margins: 14
                    clip: true
                    contentHeight: detail.implicitHeight
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { contentItem: Rectangle { implicitWidth: 4; radius: 2; color: Theme.faint } }

                    ColumnLayout {
                        id: detail
                        width: detailFlick.width
                        spacing: 10
                        readonly property var t: view.selected || ({ actions: [], triggers: [], findings: [], runTimes: [] })

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            Text { text: detail.t.name || ""; color: Theme.text; font.family: Theme.font; font.pixelSize: 20; Layout.fillWidth: true; elide: Text.ElideRight }
                            Text { text: detail.t.state || ""; color: detail.t.state === "running" ? view.hue : Theme.dim; font.family: Theme.font; font.pixelSize: 12 }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: detail.t.path || ""
                            color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11; elide: Text.ElideMiddle
                            TapHandler { onTapped: TaskActions.copyText(detail.t.path) }
                        }

                        // Actions on the task.
                        Flow {
                            Layout.fillWidth: true
                            spacing: 6
                            Chip { label: "run now"; enabled: detail.t.allowDemandStart !== false; onClicked: TaskActions.run(detail.t.path) }
                            Chip { label: "end"; visible: detail.t.state === "running"; onClicked: TaskActions.end(detail.t.path) }
                            Chip { label: detail.t.enabled ? "disable" : "enable"; onClicked: TaskActions.setEnabled(detail.t.path, !detail.t.enabled) }
                            Chip { label: "edit trigger…"; onClicked: editor.openTrigger(detail.t) }
                            Chip { label: "export xml…"; onClicked: TaskActions.exportXml(detail.t.path) }
                            Chip {
                                label: "events"
                                onClicked: win.showEvents({ channel: "Microsoft-Windows-TaskScheduler/Operational", text: detail.t.path })
                            }
                            Chip {
                                label: view.confirmDelete === detail.t.path ? "confirm delete" : "delete…"
                                danger: true
                                hot: view.confirmDelete === detail.t.path
                                onClicked: {
                                    if (view.confirmDelete === detail.t.path) { TaskActions.remove(detail.t.path); view.confirmDelete = "" }
                                    else { view.confirmDelete = detail.t.path; disarm.restart() }
                                }
                            }
                            Timer { id: disarm; interval: 4000; onTriggered: view.confirmDelete = "" }
                        }

                        // Findings.
                        Column {
                            Layout.fillWidth: true
                            spacing: 5
                            visible: detail.t.findings.length > 0 || !TaskActions.trustPending
                            Text {
                                visible: detail.t.findings.length === 0
                                text: TaskActions.trustPending ? "checking signatures…" : "no findings"
                                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                            }
                            Repeater {
                                model: detail.t.findings
                                delegate: Row {
                                    required property var modelData
                                    spacing: 8
                                    Rectangle { width: 6; height: 6; radius: 3; color: view.levelColor(modelData.level); anchors.verticalCenter: parent.verticalCenter }
                                    Text { text: modelData.text; color: modelData.level >= 2 ? Theme.text : Theme.dim; font.family: Theme.font; font.pixelSize: 12 }
                                }
                            }
                        }

                        Section { label: "what it runs" }
                        Repeater {
                            model: detail.t.actions
                            delegate: ColumnLayout {
                                id: act
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 2
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text { text: act.modelData.type; color: view.hue; font.family: Theme.font; font.pixelSize: 11 }
                                    Text {
                                        Layout.fillWidth: true
                                        text: act.modelData.resolved || act.modelData.raw || (act.modelData.type === "com" ? act.modelData.clsid : "")
                                        color: act.modelData.exists ? Theme.text : view.alert
                                        font.family: Theme.mono; font.pixelSize: 11; elide: Text.ElideMiddle
                                    }
                                    Text {
                                        text: !act.modelData.exists ? "missing" : act.modelData.trust === "signed" ? (act.modelData.signer || "signed") : act.modelData.trust
                                        color: !act.modelData.exists || (act.modelData.trust !== "" && act.modelData.trust !== "signed") ? view.alert : Theme.faint
                                        font.family: Theme.font; font.pixelSize: 11
                                    }
                                }
                                Text {
                                    Layout.fillWidth: true
                                    visible: text !== ""
                                    text: act.modelData.type === "com" ? (act.modelData.clsid + (act.modelData.data ? "  " + act.modelData.data : "")) : act.modelData.args
                                    color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11
                                    wrapMode: Text.WrapAnywhere; maximumLineCount: 3; elide: Text.ElideRight
                                }
                            }
                        }

                        Section { label: "triggers" }
                        Text {
                            visible: detail.t.triggers.length === 0
                            text: "none: runs only on demand"
                            color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                        }
                        Repeater {
                            model: detail.t.triggers
                            delegate: Text {
                                required property var modelData
                                text: modelData.text
                                color: modelData.enabled ? Theme.text : Theme.faint
                                font.family: Theme.font; font.pixelSize: 12
                            }
                        }

                        Section { label: "runs" }
                        Repeater {
                            model: [
                                ["last run", view.when(detail.t.lastRun)],
                                ["last result", detail.t.lastRun ? detail.t.lastResultText + "  " + detail.t.lastResult : "n/a"],
                                ["next run", view.when(detail.t.nextRun)],
                                ["missed runs", "" + (detail.t.missedRuns || 0)],
                                ["next 7 days", detail.t.runTimes.length + " scheduled"]
                            ]
                            delegate: Text {
                                required property var modelData
                                text: modelData[0] + "   " + modelData[1]
                                color: modelData[0] === "last result" && detail.t.lastRun && !detail.t.lastResultOk ? view.alert : Theme.dim
                                font.family: Theme.font; font.pixelSize: 12
                            }
                        }
                        Text {
                            visible: view.selectedRuns.length === 0
                            text: TaskActions.historyError !== "" ? "history unavailable: " + TaskActions.historyError : "no runs in the last week"
                            color: Theme.faint; font.family: Theme.font; font.pixelSize: 12
                        }
                        Repeater {
                            model: view.selectedRuns.slice(0, 30)
                            delegate: RowLayout {
                                id: runRow
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 10
                                readonly property bool alive: modelData.pid > 0 && SnapshotBridge.seq >= 0 && SnapshotBridge.processName(modelData.pid) !== ""
                                Rectangle { Layout.preferredWidth: 6; Layout.preferredHeight: 6; radius: 3; color: view.runColor(runRow.modelData) }
                                Text { text: new Date(runRow.modelData.start).toLocaleString(Qt.locale(), "M/d HH:mm:ss"); color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11 }
                                Text { text: view.dur(runRow.modelData.dur); color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11; Layout.preferredWidth: 64 }
                                Text {
                                    Layout.fillWidth: true
                                    text: runRow.modelData.state + (runRow.modelData.hasResult && runRow.modelData.state !== "ok" ? ": " + runRow.modelData.resultText : "")
                                          + (runRow.modelData.trigger ? "  ·  " + runRow.modelData.trigger : "")
                                    color: runRow.modelData.state === "failed" ? view.alert : Theme.text
                                    font.family: Theme.font; font.pixelSize: 11; elide: Text.ElideRight
                                }
                                Text {
                                    visible: runRow.modelData.pid > 0
                                    text: "pid " + runRow.modelData.pid + (runRow.alive ? "  ↗" : "")
                                    color: runRow.alive ? view.hue : Theme.faint
                                    font.family: Theme.mono; font.pixelSize: 11
                                    HoverHandler { cursorShape: runRow.alive ? Qt.PointingHandCursor : Qt.ArrowCursor }
                                    TapHandler { enabled: runRow.alive; onTapped: win.inspectPid(runRow.modelData.pid) }
                                }
                            }
                        }

                        Section { label: "identity" }
                        Repeater {
                            model: [
                                ["runs as", (detail.t.user || "?") + (detail.t.highest ? "  ·  highest privileges" : "") + (detail.t.logonType ? "  ·  " + detail.t.logonType : "")],
                                ["author", detail.t.author || "none"],
                                ["registered", detail.t.registered || "unknown"],
                                ["source", detail.t.source || ""],
                                ["description", detail.t.description || ""],
                                ["settings", [detail.t.hidden ? "hidden" : "",
                                              detail.t.startWhenAvailable ? "catch up missed runs" : "",
                                              detail.t.noStartOnBatteries ? "not on battery" : "",
                                              detail.t.wakeToRun ? "wakes the machine" : "",
                                              detail.t.runOnlyIfIdle ? "only when idle" : "",
                                              detail.t.multipleInstances ? "instances: " + detail.t.multipleInstances : "",
                                              detail.t.timeLimit && detail.t.timeLimit !== "PT0S" ? "limit " + detail.t.timeLimit : ""].filter(s => s).join("  ·  ")]
                            ].filter(r => r[1] !== "")
                            delegate: Text {
                                required property var modelData
                                Layout.fillWidth: true
                                text: modelData[0] + "   " + modelData[1]
                                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                        }
                        Item { Layout.preferredHeight: 8 }
                    }
                }
            }
        }
    }

    // ---- trigger editor and create form ----------------------------------------

    Rectangle {
        id: editor
        property bool creating: false
        property string path: ""
        property string kind: "daily"
        property int days: 2   // monday
        visible: false
        anchors.fill: parent
        color: Qt.rgba(0, 0, 0, 0.6)
        TapHandler { onTapped: editor.visible = false }

        function pad(n) { return n < 10 ? "0" + n : "" + n }
        function stamp(d) { return d.getFullYear() + "-" + pad(d.getMonth() + 1) + "-" + pad(d.getDate()) + " " + pad(d.getHours()) + ":" + pad(d.getMinutes()) }
        function reset() {
            const d = new Date(Date.now() + 3600000)
            d.setMinutes(0, 0, 0)
            startField.text = stamp(d)
            intervalField.text = "1"
            kind = "daily"
            days = 2
        }
        function openTrigger(t) {
            reset()
            creating = false
            path = t.path
            visible = true
        }
        function openCreate() {
            reset()
            creating = true
            path = ""
            nameField.text = ""
            exeField.text = ""
            argsField.text = ""
            systemBox.checked = false
            highestBox.checked = false
            visible = true
            nameField.focusInput()
        }
        function parseStart() {
            const m = startField.text.trim().match(/^(\d{4})-(\d{1,2})-(\d{1,2})[ T](\d{1,2}):(\d{2})$/)
            if (!m) return 0
            return new Date(+m[1], +m[2] - 1, +m[3], +m[4], +m[5], 0).getTime()
        }
        readonly property bool timed: kind === "once" || kind === "daily" || kind === "weekly"
        readonly property bool valid: (!timed || parseStart() > 0)
                                      && (!creating || (nameField.text.trim() !== "" && exeField.text.trim() !== ""))
        function submit() {
            const start = parseStart()
            const interval = Math.max(1, parseInt(intervalField.text) || 1)
            if (creating)
                TaskActions.create({ name: nameField.text, exe: exeField.text, args: argsField.text, kind: kind,
                                     start: start, interval: interval, days: days,
                                     system: systemBox.checked, highest: highestBox.checked })
            else
                TaskActions.setTrigger(path, kind, start, interval, days)
            visible = false
        }

        Panel {
            anchors.centerIn: parent
            width: 520
            height: form.implicitHeight + 36
            hue: view.hue
            TapHandler { onTapped: {} }   // keep clicks inside from closing the overlay

            ColumnLayout {
                id: form
                anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                anchors.margins: 18
                spacing: 10

                Text {
                    text: editor.creating ? "new task" : "edit trigger  ·  " + editor.path.substring(editor.path.lastIndexOf("\\") + 1)
                    color: Theme.text; font.family: Theme.font; font.pixelSize: 16
                }
                Text {
                    visible: !editor.creating
                    Layout.fillWidth: true
                    text: "replaces every existing trigger on this task with the one below"
                    color: Theme.faint; font.family: Theme.font; font.pixelSize: 11; wrapMode: Text.Wrap
                }

                Field { id: nameField; visible: editor.creating; label: "name"; placeholder: "\\folder\\name, or just a name" }
                Field { id: exeField; visible: editor.creating; label: "program"; placeholder: "C:\\path\\to\\program.exe"; mono: true }
                Field { id: argsField; visible: editor.creating; label: "arguments"; placeholder: "optional"; mono: true }

                Flow {
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: ["once", "daily", "weekly", "boot", "logon"]
                        delegate: Chip {
                            required property string modelData
                            label: modelData === "boot" ? "at boot" : modelData === "logon" ? "at logon" : modelData
                            on: editor.kind === modelData
                            onClicked: editor.kind = modelData
                        }
                    }
                }
                Field { id: startField; visible: editor.timed; label: editor.kind === "once" ? "at" : "starting"; placeholder: "yyyy-mm-dd hh:mm"; mono: true }
                Field {
                    id: intervalField
                    visible: editor.kind === "daily" || editor.kind === "weekly"
                    label: editor.kind === "daily" ? "every n days" : "every n weeks"
                    mono: true
                }
                Flow {
                    visible: editor.kind === "weekly"
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: ["sun", "mon", "tue", "wed", "thu", "fri", "sat"]
                        delegate: Chip {
                            required property string modelData
                            required property int index
                            label: modelData
                            on: (editor.days & (1 << index)) !== 0
                            onClicked: editor.days = editor.days ^ (1 << index)
                        }
                    }
                }
                RowLayout {
                    visible: editor.creating
                    spacing: 6
                    Chip { id: systemBox; property bool checked: false; label: checked ? "run as system" : "run as me"; on: checked; onClicked: checked = !checked }
                    Chip { id: highestBox; property bool checked: false; label: "highest privileges"; on: checked; onClicked: checked = !checked }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Item { Layout.fillWidth: true }
                    Chip { label: "cancel"; onClicked: editor.visible = false }
                    Chip { label: editor.creating ? "create" : "save"; hot: editor.valid; enabled: editor.valid; onClicked: editor.submit() }
                }
            }
        }
    }

    Toast { id: toast }

    // ---- local components ---------------------------------------------------------

    component Chip: Rectangle {
        id: chip
        property string label: ""
        property bool on: false
        property bool hot: false
        property bool danger: false
        signal clicked()
        property color hue: Theme.views[10].hue
        readonly property color tint: danger ? Theme.accent : hue
        implicitHeight: 26
        implicitWidth: chipText.implicitWidth + 22
        width: implicitWidth; height: implicitHeight
        radius: 13
        opacity: enabled ? 1 : 0.4
        color: on || hot ? tint : chipHover.hovered ? Theme.surface2 : "transparent"
        border.color: on || hot ? tint : danger ? Theme.accent : Theme.faint
        Text {
            id: chipText
            anchors.centerIn: parent
            text: chip.label
            color: chip.on || chip.hot ? "#000000" : Theme.text
            font.family: Theme.font; font.pixelSize: 12
        }
        HoverHandler { id: chipHover; cursorShape: Qt.PointingHandCursor }
        TapHandler { onTapped: chip.clicked() }
    }

    component Section: Text {
        property string label: ""
        Layout.topMargin: 6
        text: label
        color: Theme.faint
        font.family: Theme.font; font.pixelSize: 11; font.letterSpacing: 0.6
    }

    component Field: RowLayout {
        id: field
        property string label: ""
        property string placeholder: ""
        property bool mono: false
        property alias text: input.text
        property color hue: Theme.views[10].hue
        function focusInput() { input.forceActiveFocus() }
        Layout.fillWidth: true
        spacing: 10
        Text { text: field.label; color: Theme.dim; font.family: Theme.font; font.pixelSize: 12; Layout.preferredWidth: 96 }
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            radius: Theme.radius
            color: Theme.surface2
            border.color: input.activeFocus ? field.hue : Theme.line
            TextInput {
                id: input
                anchors.fill: parent; anchors.leftMargin: 10; anchors.rightMargin: 10
                verticalAlignment: TextInput.AlignVCenter
                color: Theme.text; selectionColor: field.hue
                font.family: field.mono ? Theme.mono : Theme.font; font.pixelSize: 12
                clip: true
            }
            Text {
                anchors.fill: input
                verticalAlignment: Text.AlignVCenter
                visible: !input.text && !input.activeFocus
                text: field.placeholder
                color: Theme.faint; font: input.font
            }
        }
    }
}
