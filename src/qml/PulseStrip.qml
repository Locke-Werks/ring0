// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Ring0

// Shared timeline. Marks are drawn by PulseCanvas (binned per pixel column in
// C++); this file only adds the axis, lane labels, hover tooltip, selection
// band and the mouse handling.
Item {
    id: strip
    property color hue: Theme.accent
    property real from: Date.now() - 3600000
    property real to: Date.now()
    property var lanes: []
    property var marks: []
    property int labelWidth: 96
    property int axisHeight: 20
    property int laneHeight: 22
    // Smallest window the wheel will zoom into.
    property real minSpan: 1000
    readonly property alias markCount: canvas.markCount
    readonly property bool hasSelection: band.visible

    signal picked(var mark)
    signal rangeSelected(real from, real to)
    signal rangeChanged(real from, real to)
    signal selectionCleared()

    implicitHeight: axisHeight + Math.max(1, lanes.length) * laneHeight + 2

    function fitAll() {
        if (canvas.markCount === 0) return;
        const pad = Math.max(1000, (canvas.lastTime - canvas.firstTime) * 0.02);
        setRange(canvas.firstTime - pad, canvas.lastTime + pad);
    }
    function setRange(f, t) {
        if (t - f < minSpan) { const c = (f + t) / 2; f = c - minSpan / 2; t = c + minSpan / 2; }
        from = f; to = t;
        rangeChanged(f, t);
    }
    function clearSelection() { band.visible = false; selectionCleared(); }

    function timeAt(x) { return from + (x / Math.max(1, canvas.width)) * (to - from); }
    function xAt(t) { return (t - from) / Math.max(1, to - from) * canvas.width; }

    function pad2(n) { return n < 10 ? "0" + n : "" + n; }
    function tickLabel(t, step) {
        const span = to - from;
        const now = Date.now();
        const d = new Date(t);
        // Recent windows read naturally as "how long ago"; anything wider or in
        // the past reads better as a clock or date.
        if (to >= now - 60000 && span <= 6 * 3600000) {
            const ago = Math.round((now - t) / 1000);
            if (ago <= 0) return "now";
            if (ago < 60) return ago + "s ago";
            if (ago < 3600) return Math.round(ago / 60) + "m ago";
            const hm = Math.floor(ago / 3600), mm = Math.round((ago % 3600) / 60);
            return mm ? hm + "h " + mm + "m ago" : hm + "h ago";
        }
        if (step >= 86400000) return (d.getMonth() + 1) + "/" + d.getDate();
        const clock = pad2(d.getHours()) + ":" + pad2(d.getMinutes()) + (step < 60000 ? ":" + pad2(d.getSeconds()) : "");
        return span > 86400000 ? (d.getMonth() + 1) + "/" + d.getDate() + " " + clock : clock;
    }
    function stepFor(span, px) {
        const steps = [1000, 5000, 15000, 30000, 60000, 300000, 900000, 1800000, 3600000,
                       3 * 3600000, 6 * 3600000, 12 * 3600000, 86400000, 7 * 86400000, 30 * 86400000];
        const want = span / Math.max(1, px / 110);
        for (let i = 0; i < steps.length; ++i) if (steps[i] >= want) return steps[i];
        return steps[steps.length - 1];
    }
    readonly property real tickStep: stepFor(to - from, canvas.width)
    readonly property var ticks: {
        const out = [];
        const s = tickStep;
        // Align to local midnight-based grid so labels land on round clock times.
        const tz = new Date(from).getTimezoneOffset() * 60000;
        let t = Math.ceil((from - tz) / s) * s + tz;
        for (let n = 0; t <= to && n < 64; t += s, ++n) out.push(t);
        return out;
    }

    Rectangle { anchors.fill: parent; color: Theme.canvas }

    // Lane labels.
    Column {
        x: 0; y: strip.axisHeight
        width: strip.labelWidth
        Repeater {
            model: strip.lanes
            Text {
                width: strip.labelWidth - 8
                height: canvas.height / Math.max(1, strip.lanes.length)
                leftPadding: 8
                verticalAlignment: Text.AlignVCenter
                text: modelData
                elide: Text.ElideRight
                color: Theme.dim
                font.family: Theme.font
                font.pixelSize: 11
            }
        }
    }

    // Axis: grid lines through the canvas, labels above.
    Item {
        id: axis
        x: strip.labelWidth; y: 0
        width: canvas.width; height: strip.height
        clip: true
        Repeater {
            model: strip.ticks
            Item {
                x: strip.xAt(modelData)
                Rectangle { y: strip.axisHeight; width: 1; height: canvas.height; color: Theme.line; opacity: 0.6 }
                Text {
                    y: 3; x: 3
                    text: strip.tickLabel(modelData, strip.tickStep)
                    color: Theme.faint
                    font.family: Theme.mono
                    font.pixelSize: 10
                }
            }
        }
    }

    PulseCanvas {
        id: canvas
        x: strip.labelWidth; y: strip.axisHeight
        width: strip.width - strip.labelWidth
        height: strip.height - strip.axisHeight
        hue: strip.hue
        from: strip.from
        to: strip.to
        laneCount: Math.max(1, strip.lanes.length)
        marks: strip.marks
    }

    Rectangle {
        id: band
        visible: false
        property real t0: 0
        property real t1: 0
        x: canvas.x + Math.min(strip.xAt(t0), strip.xAt(t1))
        y: canvas.y
        width: Math.max(1, Math.abs(strip.xAt(t1) - strip.xAt(t0)))
        height: canvas.height
        color: Qt.rgba(strip.hue.r, strip.hue.g, strip.hue.b, 0.14)
        border.width: 1
        border.color: Qt.rgba(strip.hue.r, strip.hue.g, strip.hue.b, 0.6)
        Text {
            anchors.top: parent.top; anchors.topMargin: 2
            anchors.horizontalCenter: parent.horizontalCenter
            visible: parent.width > 40
            text: canvas.countBetween(band.t0, band.t1)
            color: strip.hue
            font.family: Theme.mono
            font.pixelSize: 10
        }
    }

    // Hover cursor line.
    Rectangle {
        visible: mouse.containsMouse && !mouse.dragging
        x: canvas.x + mouse.mouseX
        y: canvas.y
        width: 1; height: canvas.height
        color: Qt.rgba(strip.hue.r, strip.hue.g, strip.hue.b, 0.35)
    }

    MouseArea {
        id: mouse
        x: canvas.x; y: canvas.y
        width: canvas.width; height: canvas.height
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton
        property real pressX: 0
        property bool dragging: false
        property var hoverMark: undefined

        onPositionChanged: (e) => {
            if (pressed) {
                if (!dragging && Math.abs(e.x - pressX) > 4) {
                    dragging = true;
                    band.t0 = strip.timeAt(pressX);
                    band.visible = true;
                }
                if (dragging) band.t1 = strip.timeAt(Math.max(0, Math.min(width, e.x)));
                return;
            }
            hoverMark = canvas.nearest(e.x, e.y, 8);
        }
        onExited: hoverMark = undefined
        onPressed: (e) => { pressX = e.x; dragging = false; }
        onReleased: (e) => {
            if (dragging) {
                dragging = false;
                const a = Math.min(band.t0, band.t1), b = Math.max(band.t0, band.t1);
                strip.rangeSelected(a, b);
            }
        }
        onClicked: (e) => {
            if (Math.abs(e.x - pressX) > 4) return;
            const m = canvas.nearest(e.x, e.y, 8);
            if (m !== undefined) strip.picked(m);
        }
        onDoubleClicked: strip.clearSelection()
        onWheel: (w) => {
            const t = strip.timeAt(w.x);
            const f = Math.pow(0.85, w.angleDelta.y / 120);
            const span = Math.max(strip.minSpan, (strip.to - strip.from) * f);
            const r = w.x / Math.max(1, width);
            strip.setRange(t - span * r, t + span * (1 - r));
        }
    }

    // Tooltip for the hovered mark.
    Rectangle {
        id: tip
        readonly property var m: mouse.hoverMark
        visible: m !== undefined && mouse.containsMouse && !mouse.dragging
        readonly property real mx: canvas.x + mouse.mouseX
        x: Math.min(strip.width - width - 2, mx + 12)
        y: Math.max(0, canvas.y + mouse.mouseY - height - 8)
        width: tipText.implicitWidth + 16
        height: tipText.implicitHeight + 10
        radius: 4
        color: Theme.surface2
        border.width: 1
        border.color: Theme.line
        z: 10
        readonly property var levelNames: ["info", "verbose", "warning", "error", "critical"]
        Text {
            id: tipText
            x: 8; y: 5
            color: Theme.text
            font.family: Theme.mono
            font.pixelSize: 11
            text: {
                const m = tip.m;
                if (m === undefined || m === null) return "";
                const d = new Date(m.t);
                let s = strip.pad2(d.getHours()) + ":" + strip.pad2(d.getMinutes()) + ":" + strip.pad2(d.getSeconds())
                        + "  " + tip.levelNames[Math.max(0, Math.min(4, m.level | 0))];
                if (m.dur) s += "  " + (m.dur >= 1000 ? (m.dur / 1000).toFixed(1) + "s" : m.dur + "ms");
                const lane = strip.lanes[m.lane];
                if (lane !== undefined) s += "\n" + lane;
                if (m.label !== undefined) s += "\n" + m.label;
                else if (m.id !== undefined && typeof m.id !== "object") s += "\n" + m.id;
                return s;
            }
        }
    }
}
