// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Ring0

// Every channel at once, storms folded, noise dimmed, crashes told as stories
// and boots as a ledger. The live window and any opened .evtx share one UI.
Item {
    id: view
    readonly property color hue: Theme.views[9].hue
    readonly property color good: "#a6e3a1"
    readonly property color warn: "#fab387"
    readonly property color bad: "#f38ba8"
    property int tab: 0               // 0 stream, 1 crash stories, 2 boots
    property var sel: null            // selected row
    property var det: ({})            // detail for the selected row
    property bool detLoading: false
    property bool showXml: false
    property string fittedFor: ""

    // Cross-view entry point: { provider?, eventIds?, text?, channel?, pid?, service?, from?, to? }.
    function applyFilter(filter) {
        const f = {}
        const src = filter || {}
        for (const k of ["provider", "eventIds", "text", "channel", "pid", "service", "from", "to", "levels"]) {
            const v = src[k]
            if (v === undefined || v === null || v === "" || (Array.isArray(v) && v.length === 0)) continue
            f[k] = v
        }
        EventLog.filter = f
        searchInput.text = f.text || ""
        providerInput.text = f.provider || ""
        idInput.text = f.eventIds ? f.eventIds.join(", ") : ""
        channelInput.text = f.channel || ""
        tab = 0
        if (EventLog.source !== "live") EventLog.setSource("live")
        if (!EventLog.started) EventLog.reload()
        if (f.from && f.to) strip.setRange(f.from - (f.to - f.from) * 0.1, f.to + (f.to - f.from) * 0.1)
    }

    function setKey(k, v) {
        const f = Object.assign({}, EventLog.filter)
        if (v === undefined || v === null || v === "" || (Array.isArray(v) && v.length === 0)) delete f[k]
        else f[k] = v
        EventLog.filter = f
    }
    function hasLevel(l) { return (EventLog.filter.levels || []).indexOf(l) >= 0 }
    function toggleLevel(l) {
        const cur = (EventLog.filter.levels || []).slice()
        const i = cur.indexOf(l)
        if (i >= 0) cur.splice(i, 1); else cur.push(l)
        setKey("levels", cur)
    }
    function levelColor(l) {
        switch (l) {
        case 1: return Theme.accent
        case 2: return bad
        case 3: return warn
        case 5: return Theme.faint
        default: return Theme.dim
        }
    }
    function levelWord(l) { return ["info", "critical", "error", "warning", "info", "verbose"][Math.min(5, Math.max(0, l))] }
    function pad2(n) { return n < 10 ? "0" + n : "" + n }
    function clock(t) {
        const d = new Date(t)
        const now = new Date()
        const hms = pad2(d.getHours()) + ":" + pad2(d.getMinutes()) + ":" + pad2(d.getSeconds())
        if (d.toDateString() === now.toDateString()) return hms
        return (d.getMonth() + 1) + "/" + d.getDate() + " " + hms
    }
    function dur(ms) {
        const s = Math.max(0, ms / 1000)
        if (s < 90) return s.toFixed(s < 10 ? 1 : 0) + "s"
        if (s < 5400) return Math.round(s / 60) + "m"
        if (s < 172800) return (s / 3600).toFixed(1) + "h"
        return Math.round(s / 86400) + "d"
    }
    function count(n) { return Number(n).toLocaleString(Qt.locale(), "f", 0) }
    function openRow(r) {
        sel = r
        det = {}
        showXml = false
        detLoading = true
        EventLog.detail(r.src, r.channel, r.rid)
    }

    onVisibleChanged: if (visible && !EventLog.started) EventLog.reload()
    Component.onCompleted: if (visible && !EventLog.started) EventLog.reload()

    Connections {
        target: EventLog
        function onDetailReady(d) {
            if (!view.sel || d.rid !== view.sel.rid || d.channel !== view.sel.channel) return
            // A timeline mark only knows where the record lives; fill in the rest.
            if (d.row) view.sel = Object.assign({}, d.row, view.sel)
            view.det = d
            view.detLoading = false
        }
        function onFailed(action, message) { toast.show(action + ": " + message, true) }
        function onSucceeded(action, message) { toast.show(message, false) }
        // Fit the strip once per source after the span is computed. stateChanged
        // fires before recompute, when the span is still 0..0.
        function onRowsChanged() {
            const key = EventLog.source + "|" + EventLog.windowHours
            if (EventLog.spanTo > 0 && view.fittedFor !== key) {
                view.fittedFor = key
                strip.setRange(EventLog.spanFrom, EventLog.spanTo)
            }
        }
    }

    // Drop .evtx files anywhere on the view.
    DropArea {
        id: drop
        anchors.fill: parent
        keys: ["text/uri-list"]
        onDropped: (ev) => {
            for (const u of ev.urls) {
                const s = u.toString()
                if (s.toLowerCase().endsWith(".evtx")) EventLog.openFile(s)
            }
            ev.acceptProposedAction()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 10

        // Sources, window and actions.
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text { text: "events"; color: Theme.text; font.family: Theme.font; font.pixelSize: 22 }
            Rectangle {
                Layout.preferredWidth: 8; Layout.preferredHeight: 8; radius: 4
                color: EventLog.live ? view.good : Theme.faint
                ToolTip.visible: liveHover.hovered
                ToolTip.text: EventLog.live ? "live tail running" : "not tailing"
                HoverHandler { id: liveHover }
            }
            Text {
                text: EventLog.loading ? "loading…" : EventLog.status
                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                Layout.maximumWidth: 360; elide: Text.ElideRight
            }
            Item { Layout.fillWidth: true }
            Repeater {
                model: EventLog.sources
                delegate: Row {
                    id: srcItem
                    required property var modelData
                    spacing: 2
                    Pill {
                        text: srcItem.modelData.label
                        on: EventLog.source === srcItem.modelData.key
                        onClicked: EventLog.setSource(srcItem.modelData.key)
                    }
                    Pill {
                        visible: srcItem.modelData.file
                        text: "×"
                        small: true
                        anchors.verticalCenter: parent.verticalCenter
                        onClicked: EventLog.closeSource(srcItem.modelData.key)
                    }
                }
            }
            Pill { text: "open log file…"; onClicked: EventLog.openFileDialog() }
            Rectangle { Layout.preferredWidth: 1; Layout.preferredHeight: 20; color: Theme.line }
            Repeater {
                model: [[6, "6h"], [24, "24h"], [72, "3d"], [168, "7d"]]
                delegate: Pill {
                    required property var modelData
                    text: modelData[1]
                    on: EventLog.windowHours === modelData[0]
                    onClicked: EventLog.windowHours = modelData[0]
                }
            }
            Pill { text: "reload"; onClicked: EventLog.reload() }
            Pill { text: "export .evtx"; onClicked: EventLog.exportEvtx() }
            Pill { text: "export json"; onClicked: EventLog.exportJson() }
        }

        // Filters.
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Field {
                id: searchInput
                Layout.fillWidth: true
                placeholder: "search messages, providers, event ids"
                onTextChanged: view.setKey("text", text)
            }
            Field {
                id: providerInput
                Layout.preferredWidth: 170
                placeholder: "provider"
                onTextChanged: view.setKey("provider", text)
            }
            Field {
                id: idInput
                Layout.preferredWidth: 110
                placeholder: "event ids"
                onTextChanged: {
                    const ids = text.split(/[\s,]+/).filter(s => s.length && !isNaN(s)).map(s => parseInt(s))
                    view.setKey("eventIds", ids)
                }
            }
            Field {
                id: channelInput
                Layout.preferredWidth: 170
                placeholder: "channel"
                onTextChanged: view.setKey("channel", text)
            }
            Repeater {
                model: [[1, "crit"], [2, "error"], [3, "warn"], [4, "info"], [5, "verbose"]]
                delegate: Pill {
                    required property var modelData
                    text: modelData[1]
                    on: view.hasLevel(modelData[0])
                    tint: view.levelColor(modelData[0])
                    onClicked: view.toggleLevel(modelData[0])
                }
            }
            Pill { text: "fold storms"; on: EventLog.fold; onClicked: EventLog.fold = !EventLog.fold }
            Pill { text: "hide noise"; on: EventLog.hideNoise; onClicked: EventLog.hideNoise = !EventLog.hideNoise }
        }

        // Active cross-view and timeline filters, plus busiest channels as chips.
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Pill {
                visible: !!EventLog.filter.pid
                text: "pid " + EventLog.filter.pid + "  ×"
                on: true
                onClicked: view.setKey("pid", 0)
            }
            Pill {
                visible: !!EventLog.filter.service
                text: "service " + (EventLog.filter.service || "") + "  ×"
                on: true
                onClicked: view.setKey("service", "")
            }
            Pill {
                visible: !!EventLog.filter.from || !!EventLog.filter.to
                text: (EventLog.filter.from ? view.clock(EventLog.filter.from) : "…") + " to " + (EventLog.filter.to ? view.clock(EventLog.filter.to) : "now") + "  ×"
                on: true
                onClicked: {
                    const f = Object.assign({}, EventLog.filter)
                    delete f.from; delete f.to
                    EventLog.filter = f
                    strip.clearSelection()
                }
            }
            Pill {
                visible: Object.keys(EventLog.filter).length > 0
                text: "clear all"
                onClicked: view.applyFilter({})
            }
            ListView {
                id: eventsViewScroll1
                SmoothWheel { flick: eventsViewScroll1 }
                Layout.fillWidth: true
                Layout.preferredHeight: 26
                orientation: ListView.Horizontal
                spacing: 6
                clip: true
                model: EventLog.channels
                delegate: Pill {
                    required property var modelData
                    text: modelData.name + "  " + view.count(modelData.count)
                    on: (EventLog.filter.channel || "").toLowerCase() === modelData.name.toLowerCase()
                    small: true
                    onClicked: channelInput.text = on ? "" : modelData.name
                }
            }
        }

        // Timeline.
        Panel {
            Layout.fillWidth: true
            Layout.preferredHeight: strip.implicitHeight + 20
            hue: view.hue
            PulseStrip {
                id: strip
                anchors.fill: parent
                anchors.margins: 10
                anchors.rightMargin: 90
                hue: view.hue
                lanes: EventLog.lanes
                marks: EventLog.marks
                laneHeight: EventLog.laneMode === 1 ? 14 : 18
                onRangeSelected: (f, t) => { view.setKey("from", Math.round(f)); view.setKey("to", Math.round(t)) }
                onSelectionCleared: {
                    const f = Object.assign({}, EventLog.filter)
                    delete f.from; delete f.to
                    EventLog.filter = f
                }
                onPicked: (m) => {
                    if (m && m.id && m.id.rid !== undefined) view.openRow({ src: m.id.src, channel: m.id.channel, rid: m.id.rid, t: m.t })
                    else if (m && m.dur) { view.setKey("from", Math.round(m.t)); view.setKey("to", Math.round(m.t + m.dur)) }
                }
            }
            Column {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.rightMargin: 10
                spacing: 6
                Pill { text: EventLog.laneMode === 1 ? "by channel" : "by level"; small: true; onClicked: EventLog.laneMode = EventLog.laneMode === 1 ? 0 : 1 }
                Pill { text: "fit"; small: true; onClicked: strip.setRange(EventLog.spanFrom, EventLog.spanTo) }
            }
        }

        // Tabs.
        RowLayout {
            spacing: 6
            Pill { text: "stream  " + view.count(EventLog.shown) + (EventLog.shown !== EventLog.total ? " of " + view.count(EventLog.total) : ""); on: view.tab === 0; onClicked: view.tab = 0 }
            Pill { text: "crash stories  " + EventLog.crashes.length; on: view.tab === 1; tint: EventLog.crashes.length ? Theme.accent : view.hue; onClicked: view.tab = 1 }
            Pill { text: "boots  " + EventLog.boots.length; on: view.tab === 2; onClicked: view.tab = 2 }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: view.tab

            // ---------------------------------------------------------------- stream
            RowLayout {
                spacing: 12
                Panel {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    hue: view.hue
                    ListView {
                        SmoothWheel { flick: list }
                        id: list
                        anchors.fill: parent
                        anchors.margins: 6
                        clip: true
                        model: EventLog.rows
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {}
                        delegate: Rectangle {
                            id: rowItem
                            required property var modelData
                            required property int index
                            readonly property var r: modelData
                            readonly property bool picked: view.sel && view.sel.rid === r.rid && view.sel.channel === r.channel
                            width: ListView.view.width
                            height: r.noise ? 40 : 28
                            radius: 4
                            color: picked ? Theme.surface2 : rowHover.hovered ? "#121212" : "transparent"
                            opacity: r.noise ? 0.5 : 1

                            HoverHandler { id: rowHover }
                            TapHandler { onTapped: view.openRow(rowItem.r) }

                            Rectangle { x: 0; y: 6; width: 3; height: 16; radius: 1.5; color: view.levelColor(rowItem.r.level) }
                            Text {
                                id: tText
                                x: 10; y: 6; width: 98
                                text: view.clock(rowItem.r.t)
                                color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11
                            }
                            Rectangle {
                                id: countBadge
                                visible: rowItem.r.count > 1
                                x: 110; y: 5
                                width: visible ? countText.implicitWidth + 12 : 0
                                height: 18; radius: 9
                                color: "transparent"
                                border.color: rowItem.r.count >= 100 ? view.hue : Theme.faint
                                Text {
                                    id: countText
                                    anchors.centerIn: parent
                                    text: "×" + view.count(rowItem.r.count)
                                    color: rowItem.r.count >= 100 ? view.hue : Theme.dim
                                    font.family: Theme.mono; font.pixelSize: 10
                                }
                            }
                            // Storm shape across the window.
                            Row {
                                id: spark
                                visible: !!rowItem.r.spark
                                x: countBadge.x + countBadge.width + 6
                                y: 6
                                height: 16
                                spacing: 1
                                width: visible ? 24 * 3 : 0
                                readonly property real peak: rowItem.r.spark ? Math.max.apply(null, rowItem.r.spark) : 1
                                Repeater {
                                    model: rowItem.r.spark || []
                                    Rectangle {
                                        required property real modelData
                                        width: 2
                                        height: Math.max(1, 16 * modelData / Math.max(1, spark.peak))
                                        anchors.bottom: parent.bottom
                                        color: view.hue
                                        opacity: modelData > 0 ? 0.9 : 0.15
                                    }
                                }
                            }
                            Text {
                                id: srcText
                                x: spark.x + spark.width + 8; y: 6
                                width: 230
                                text: rowItem.r.provider + "  " + rowItem.r.id
                                elide: Text.ElideRight
                                color: Theme.text; font.family: Theme.font; font.pixelSize: 12
                            }
                            Text {
                                x: srcText.x + srcText.width + 8; y: 6
                                width: rowItem.width - x - 8
                                text: rowItem.r.message
                                elide: Text.ElideRight
                                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                            }
                            Text {
                                visible: !!rowItem.r.noise
                                x: srcText.x; y: 23
                                width: rowItem.width - x - 8
                                text: "noise: " + rowItem.r.noise
                                elide: Text.ElideRight
                                color: Theme.faint; font.family: Theme.font; font.pixelSize: 11; font.italic: true
                            }
                        }
                    }
                    Text {
                        anchors.centerIn: parent
                        visible: list.count === 0
                        text: EventLog.loading ? "reading every enabled channel…" : (EventLog.total === 0 ? "no events loaded" : "nothing matches")
                        color: Theme.faint; font.family: Theme.font; font.pixelSize: 14
                    }
                }

                // Detail.
                Panel {
                    Layout.preferredWidth: Math.min(480, view.width * 0.38)
                    Layout.fillHeight: true
                    hue: view.hue
                    visible: view.sel !== null
                    Flickable {
                        SmoothWheel { flick: detFlick }
                        id: detFlick
                        anchors.fill: parent
                        anchors.margins: 14
                        clip: true
                        contentHeight: detCol.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {}
                        ColumnLayout {
                            id: detCol
                            width: detFlick.width
                            spacing: 8
                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    Layout.fillWidth: true
                                    text: view.sel ? (view.sel.provider || "") + "  " + (view.sel.id !== undefined ? view.sel.id : "") : ""
                                    color: Theme.text; font.family: Theme.font; font.pixelSize: 16
                                    wrapMode: Text.WrapAnywhere
                                }
                                Pill { text: "×"; small: true; onClicked: view.sel = null }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: view.sel ? [view.clock(view.sel.t), view.sel.level !== undefined ? view.levelWord(view.sel.level) : "", view.sel.channel, view.sel.file ? "from " + view.sel.file : ""].filter(s => s).join("  ·  ") : ""
                                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                            Text {
                                visible: view.sel && view.sel.count > 1
                                text: view.sel ? "×" + view.count(view.sel.count) + " between " + view.clock(view.sel.first) + " and " + view.clock(view.sel.last) : ""
                                color: view.hue; font.family: Theme.font; font.pixelSize: 12
                            }
                            TextEdit {
                                Layout.fillWidth: true
                                readOnly: true
                                selectByMouse: true
                                wrapMode: TextEdit.Wrap
                                text: view.det.message || (view.sel ? view.sel.message || "" : "")
                                color: Theme.text; font.family: Theme.font; font.pixelSize: 13
                                selectionColor: view.hue
                            }
                            // Noise marking.
                            RowLayout {
                                Layout.fillWidth: true
                                visible: !!view.sel && view.sel.provider !== undefined
                                readonly property string reason: view.sel ? (EventLog.filter, EventLog.rows, EventLog.noiseReason(view.sel.provider, view.sel.id)) : ""
                                readonly property bool mine: view.sel ? (EventLog.rows, EventLog.userNoise(view.sel.provider, view.sel.id)) : false
                                Text {
                                    Layout.fillWidth: true
                                    text: parent.reason ? "noise: " + parent.reason : ""
                                    color: Theme.faint; font.family: Theme.font; font.pixelSize: 11; font.italic: true
                                    wrapMode: Text.Wrap
                                }
                                Field { id: reasonInput; visible: !parent.reason; Layout.preferredWidth: 160; placeholder: "why it is harmless" }
                                Pill {
                                    visible: !parent.reason || parent.mine
                                    small: true
                                    text: parent.mine ? "unmark noise" : "mark as noise"
                                    onClicked: {
                                        if (parent.mine) EventLog.unmarkNoise(view.sel.provider, view.sel.id)
                                        else { EventLog.markNoise(view.sel.provider, view.sel.id, reasonInput.text); reasonInput.text = "" }
                                    }
                                }
                            }
                            RowLayout {
                                spacing: 6
                                Pill { text: "fields"; small: true; on: !view.showXml; onClicked: view.showXml = false }
                                Pill { text: "xml"; small: true; on: view.showXml; onClicked: view.showXml = true }
                                Pill { text: "copy"; small: true; onClicked: EventLog.copyText(view.showXml ? (view.det.xml || "") : (view.det.message || "") + "\n\n" + (view.det.data || []).map(f => f.name + ": " + f.value).join("\n")) }
                                Pill {
                                    visible: !!view.sel
                                    text: "same event"
                                    small: true
                                    onClicked: view.applyFilter({ provider: view.sel.provider, eventIds: [view.sel.id] })
                                }
                                Text { visible: view.detLoading; text: "loading…"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
                            }
                            Text {
                                visible: !!view.det.error
                                Layout.fillWidth: true
                                text: view.det.error || ""
                                color: Theme.accent; font.family: Theme.font; font.pixelSize: 12; wrapMode: Text.Wrap
                            }
                            // Typed fields.
                            Repeater {
                                model: view.showXml ? [] : (view.det.data || []).concat(view.det.system ? [{ name: "", value: "", kind: "sep" }] : []).concat(view.det.system || [])
                                delegate: RowLayout {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Rectangle { visible: modelData.kind === "sep"; Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.line }
                                    Text {
                                        visible: modelData.kind !== "sep"
                                        Layout.preferredWidth: 130
                                        text: modelData.name
                                        elide: Text.ElideRight
                                        color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                                    }
                                    Text {
                                        visible: modelData.kind !== "sep"
                                        Layout.fillWidth: true
                                        text: modelData.value
                                        wrapMode: Text.WrapAnywhere
                                        color: modelData.kind === "pid" || modelData.kind === "service" ? view.hue : Theme.text
                                        font.family: Theme.mono; font.pixelSize: 12
                                        font.underline: (modelData.kind === "pid" || modelData.kind === "service") && linkHover.hovered
                                        HoverHandler { id: linkHover; cursorShape: modelData.kind === "pid" || modelData.kind === "service" ? Qt.PointingHandCursor : Qt.ArrowCursor }
                                        TapHandler {
                                            onTapped: {
                                                if (modelData.kind === "pid") win.inspectPid(modelData.pid)
                                                else if (modelData.kind === "service") win.showService(modelData.value)
                                            }
                                        }
                                    }
                                }
                            }
                            TextEdit {
                                visible: view.showXml
                                Layout.fillWidth: true
                                readOnly: true
                                selectByMouse: true
                                wrapMode: TextEdit.WrapAnywhere
                                text: view.det.xml || ""
                                color: Theme.text; font.family: Theme.mono; font.pixelSize: 11
                                selectionColor: view.hue
                            }
                        }
                    }
                }
            }

            // ---------------------------------------------------------------- crash stories
            Panel {
                hue: view.hue
                ListView {
                    SmoothWheel { flick: crashList }
                    id: crashList
                    anchors.fill: parent
                    anchors.margins: 10
                    clip: true
                    spacing: 10
                    model: EventLog.crashes
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Rectangle {
                        id: card
                        required property var modelData
                        readonly property var c: modelData
                        width: ListView.view.width
                        height: cardCol.implicitHeight + 24
                        radius: Theme.radius
                        color: Theme.surface2
                        border.color: c.kind === "system" || c.kind === "hardware" ? Theme.accent : Theme.line
                        ColumnLayout {
                            id: cardCol
                            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                            anchors.margins: 12
                            spacing: 6
                            RowLayout {
                                spacing: 10
                                Rectangle {
                                    Layout.preferredHeight: 20
                                    Layout.preferredWidth: kindText.implicitWidth + 16
                                    radius: 10
                                    color: "transparent"
                                    border.color: card.c.kind === "system" || card.c.kind === "hardware" ? Theme.accent : view.hue
                                    Text { id: kindText; anchors.centerIn: parent; text: card.c.kind; color: Theme.dim; font.family: Theme.font; font.pixelSize: 11 }
                                }
                                Text { text: card.c.what; color: Theme.text; font.family: Theme.font; font.pixelSize: 17 }
                                Text { visible: card.c.count > 1; text: "×" + card.c.count; color: view.hue; font.family: Theme.mono; font.pixelSize: 12 }
                                Item { Layout.fillWidth: true }
                                Text { text: view.clock(card.c.t) + (card.c.count > 1 ? " to " + view.clock(card.c.last) : ""); color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11 }
                            }
                            Text { Layout.fillWidth: true; text: card.c.how; color: Theme.text; font.family: Theme.font; font.pixelSize: 13; wrapMode: Text.Wrap }
                            Text {
                                visible: !!card.c.detail
                                Layout.fillWidth: true
                                text: card.c.detail
                                color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11; wrapMode: Text.WrapAnywhere
                            }
                            Text {
                                text: "came back: " + card.c.backText
                                color: card.c.back === "yes" ? view.good : card.c.back === "no" ? Theme.accent : card.c.back === "again" ? view.warn : Theme.dim
                                font.family: Theme.font; font.pixelSize: 12
                            }
                            Text {
                                visible: card.c.before.length > 0
                                text: card.c.kind === "system" ? "last thing logged before it went down" : "in the 60 s before"
                                color: Theme.faint; font.family: Theme.font; font.pixelSize: 11
                            }
                            Repeater {
                                model: card.c.before
                                delegate: RowLayout {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Rectangle { Layout.preferredWidth: 3; Layout.preferredHeight: 12; color: view.levelColor(modelData.level) }
                                    Text { text: view.clock(modelData.t); color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11 }
                                    Text { text: modelData.provider + " " + modelData.id; color: Theme.text; font.family: Theme.font; font.pixelSize: 11; Layout.preferredWidth: 220; elide: Text.ElideRight }
                                    Text { Layout.fillWidth: true; text: modelData.message; elide: Text.ElideRight; color: Theme.dim; font.family: Theme.font; font.pixelSize: 11 }
                                    TapHandler { onTapped: { view.tab = 0; view.openRow({ src: card.c.src, channel: modelData.channel, rid: modelData.rid, t: modelData.t, provider: modelData.provider, id: modelData.id, level: modelData.level, message: modelData.message }) } }
                                }
                            }
                            RowLayout {
                                spacing: 6
                                Pill {
                                    text: "events around it"
                                    small: true
                                    onClicked: view.applyFilter({ from: card.c.t - 120000, to: card.c.last + 60000 })
                                }
                                Pill {
                                    text: "open event"
                                    small: true
                                    onClicked: { view.tab = 0; view.openRow({ src: card.c.src, channel: card.c.channel, rid: card.c.rid, t: card.c.t, provider: card.c.provider, id: card.c.id, message: card.c.how }) }
                                }
                                Pill { visible: card.c.kind === "service"; text: "open service"; small: true; onClicked: win.showService(card.c.what) }
                                Pill { visible: card.c.pid > 0; text: "inspect pid " + card.c.pid; small: true; onClicked: win.inspectPid(card.c.pid) }
                            }
                        }
                    }
                }
                Text {
                    anchors.centerIn: parent
                    visible: crashList.count === 0
                    text: "no crashes, hangs, blue screens or service deaths in this window"
                    color: Theme.faint; font.family: Theme.font; font.pixelSize: 14
                }
            }

            // ---------------------------------------------------------------- boots
            Panel {
                hue: view.hue
                ListView {
                    SmoothWheel { flick: bootList }
                    id: bootList
                    anchors.fill: parent
                    anchors.margins: 10
                    clip: true
                    spacing: 6
                    model: EventLog.boots
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Rectangle {
                        id: boot
                        required property var modelData
                        readonly property var b: modelData
                        width: ListView.view.width
                        height: bootCol.implicitHeight + 16
                        radius: Theme.radius
                        color: bootHover.hovered ? Theme.surface2 : "transparent"
                        border.color: Theme.line
                        HoverHandler { id: bootHover }
                        TapHandler { onTapped: view.applyFilter({ from: boot.b.start, to: boot.b.end || Date.now() }) }
                        ColumnLayout {
                            id: bootCol
                            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                            anchors.margins: 8
                            spacing: 4
                            RowLayout {
                                spacing: 14
                                Text {
                                    Layout.preferredWidth: 150
                                    text: (boot.b.partial ? "before " : "") + view.clock(boot.b.start)
                                    color: Theme.text; font.family: Theme.mono; font.pixelSize: 12
                                }
                                Text {
                                    Layout.preferredWidth: 90
                                    text: boot.b.end > boot.b.start ? "up " + view.dur(boot.b.end - boot.b.start) : ""
                                    color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                                }
                                Text {
                                    Layout.preferredWidth: 110
                                    text: boot.b.bootMs > 0 ? "boot " + (boot.b.bootMs / 1000).toFixed(1) + " s" : ""
                                    color: boot.b.bootMs > 60000 ? view.warn : Theme.dim
                                    font.family: Theme.font; font.pixelSize: 12
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: boot.b.ending
                                    color: boot.b.endingKey === "clean" || boot.b.endingKey === "running" ? view.good
                                         : boot.b.endingKey === "unknown" ? Theme.dim : Theme.accent
                                    font.family: Theme.font; font.pixelSize: 12
                                }
                            }
                            Repeater {
                                model: boot.b.slow
                                delegate: Text {
                                    required property var modelData
                                    leftPadding: 164
                                    text: "slow " + modelData.kind + ": " + modelData.name + "  " + (modelData.ms / 1000).toFixed(1) + " s"
                                    color: Theme.dim; font.family: Theme.font; font.pixelSize: 11
                                }
                            }
                        }
                    }
                }
                Text {
                    anchors.centerIn: parent
                    visible: bootList.count === 0
                    text: "no boots in this window"
                    color: Theme.faint; font.family: Theme.font; font.pixelSize: 14
                }
            }
        }
    }

    // Drop hint.
    Rectangle {
        anchors.fill: parent
        visible: drop.containsDrag
        color: Qt.rgba(0, 0, 0, 0.6)
        border.color: view.hue
        border.width: 2
        radius: Theme.radius
        Text { anchors.centerIn: parent; text: "drop .evtx to open"; color: view.hue; font.family: Theme.font; font.pixelSize: 20 }
    }

    Toast { id: toast }

    // Small local controls kept inline so this view does not add shared files.
    component Pill: Rectangle {
        id: pill
        property string text: ""
        property bool on: false
        property bool small: false
        property color tint: view.hue
        signal clicked()
        signal secondary()
        implicitWidth: pillText.implicitWidth + (small ? 14 : 20)
        implicitHeight: small ? 22 : 26
        Layout.preferredWidth: implicitWidth
        Layout.preferredHeight: implicitHeight
        radius: height / 2
        color: on ? Qt.rgba(tint.r, tint.g, tint.b, 0.22) : pillHover.hovered ? Theme.surface2 : "transparent"
        border.color: on ? tint : Theme.faint
        Behavior on color { ColorAnimation { duration: 120 } }
        Text {
            id: pillText
            anchors.centerIn: parent
            text: pill.text
            color: pill.on ? Theme.text : Theme.dim
            font.family: Theme.font
            font.pixelSize: pill.small ? 11 : 12
        }
        HoverHandler { id: pillHover; cursorShape: Qt.PointingHandCursor }
        TapHandler { acceptedButtons: Qt.LeftButton; onTapped: pill.clicked() }
        TapHandler { acceptedButtons: Qt.RightButton | Qt.MiddleButton; onTapped: pill.secondary() }
    }

    component Field: Rectangle {
        id: field
        property alias text: input.text
        property string placeholder: ""
        Layout.preferredHeight: 28
        implicitHeight: 28
        radius: Theme.radius
        color: Theme.surface
        border.color: input.activeFocus ? view.hue : Theme.line
        TextInput {
            id: input
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            verticalAlignment: TextInput.AlignVCenter
            clip: true
            color: Theme.text
            selectionColor: view.hue
            font.family: Theme.font
            font.pixelSize: 13
            Keys.onEscapePressed: { text = ""; focus = false }
        }
        Text {
            anchors.fill: input
            verticalAlignment: Text.AlignVCenter
            visible: !input.text && !input.activeFocus
            text: field.placeholder
            color: Theme.faint
            font: input.font
            elide: Text.ElideRight
        }
    }
}
