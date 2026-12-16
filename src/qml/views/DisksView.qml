// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Ring0

// Disk Management without the guesswork: every disk drawn to scale with the
// hidden partitions Windows keeps to itself, health and wear beside the layout,
// and every write behind a confirm that says which disk, which volumes and how
// many bytes of data it touches. Disks that carry the running system want the
// disk number typed as well.
Item {
    id: view
    readonly property color hue: Theme.views.find(v => v.key === "disks").hue
    readonly property color alert: Theme.accent
    readonly property color warn: "#f0a030"

    property int selDisk: -1
    property real selOffset: -1         // partition offset, or -1 for the disk itself
    property bool selFree: false        // a free run is selected
    property real freeSize: 0
    property string form: ""            // inline editor in the detail pane
    property var range: null            // { min, max } from GetSupportedSize for the selected partition

    readonly property var d: selDisk >= 0 ? (DiskModel.tick, DiskModel.detail(selDisk)) : ({})
    readonly property var part: {
        if (selOffset < 0 || !d.partitions) return null
        for (const p of d.partitions) if (p.offset === selOffset) return p
        return null
    }
    readonly property bool locked: !DiskModel.elevated || DiskActions.busy || d.dynamic === true

    function pick(disk, offset, free, size) {
        if (selDisk !== disk || selOffset !== offset) { form = ""; range = null }
        selDisk = disk; selOffset = offset; selFree = free; freeSize = size || 0
    }
    function roleColor(role) {
        switch (role) {
        case "efi system": return "#cba6f7"
        case "reserved": return Theme.faint
        case "recovery": return "#f5c2e7"
        case "dynamic": return "#f38ba8"
        case "oem": return "#9399b2"
        case "extended": return Theme.surface2
        case "other": return "#89b4fa"
        default: return view.hue
        }
    }
    function healthColor(h) { return h === "healthy" ? view.hue : h === "warning" ? view.warn : h === "unhealthy" ? view.alert : Theme.dim }
    function mb(v) { return Math.round(v / 1048576) }

    // Every write goes through here. `run(typed)` performs it once confirmed.
    function ask(verb, offset, run, extra) {
        confirm.open(verb, view.selDisk, offset, run, extra || "")
    }

    Connections {
        target: DiskActions
        function onFailed(action, message) { toast.show(action + ": " + message, true) }
        function onSucceeded(action) { toast.show(action + ": done", false); view.form = ""; view.range = null }
        function onSizeRange(disk, offset, min, max) {
            if (disk === view.selDisk && offset === view.selOffset) view.range = { min: min, max: max }
        }
    }
    onSelOffsetChanged: range = null

    component Pill: Rectangle {
        id: pill
        property string label
        property bool active: false
        property bool danger: false
        property bool enabledPill: true
        property color tint: view.hue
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

    component Field: Rectangle {
        id: field
        property alias text: input.text
        property alias validator: input.validator
        property string placeholder: ""
        property bool mono: true
        implicitWidth: 120
        implicitHeight: 24
        radius: 4
        color: Theme.surface2
        border.color: input.activeFocus ? view.hue : Theme.line
        TextInput {
            id: input
            anchors.fill: parent; anchors.leftMargin: 6; anchors.rightMargin: 6
            verticalAlignment: TextInput.AlignVCenter
            clip: true
            color: Theme.text; selectionColor: view.hue
            font.family: field.mono ? Theme.mono : Theme.font; font.pixelSize: 11
        }
        Text {
            anchors.fill: input
            verticalAlignment: Text.AlignVCenter
            visible: !input.text && !input.activeFocus
            text: field.placeholder; color: Theme.faint
            font: input.font
        }
    }

    // Two-column fact row in the detail pane.
    component Fact: RowLayout {
        id: fact
        property string k
        property string v
        property color vc: Theme.text
        visible: v !== ""
        spacing: 8
        Text { Layout.preferredWidth: 110; text: fact.k; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
        Text {
            Layout.fillWidth: true; text: fact.v; color: fact.vc; elide: Text.ElideMiddle
            font.family: Theme.mono; font.pixelSize: 11
        }
    }

    component Chip: Rectangle {
        property string label
        property color tint: Theme.dim
        height: 18; width: chipText.implicitWidth + 12; radius: 3
        color: Qt.rgba(tint.r, tint.g, tint.b, 0.18)
        Text { id: chipText; anchors.centerIn: parent; text: parent.label; color: parent.tint; font.family: Theme.font; font.pixelSize: 10 }
    }

    // Filesystem, label, allocation unit and quick/full, shared by create and format.
    component FormatForm: ColumnLayout {
        id: ff
        property real volumeSize: 0
        property string fs: "NTFS"
        property int cluster: 0
        property bool full: false
        property alias label: labelField.text
        readonly property string problem: DiskModel.checkFormat(fs, volumeSize, cluster, labelField.text)
        spacing: 6
        RowLayout {
            spacing: 4
            Repeater {
                model: ["NTFS", "ReFS", "exFAT", "FAT32"]
                delegate: Pill {
                    required property string modelData
                    label: modelData; active: ff.fs === modelData
                    onClicked: { ff.fs = modelData; ff.cluster = 0 }
                }
            }
        }
        RowLayout {
            spacing: 6
            Text { text: "label"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
            Field { id: labelField; Layout.preferredWidth: 140; mono: false; placeholder: "new volume" }
            Pill { label: ff.full ? "full" : "quick"; active: ff.full; onClicked: ff.full = !ff.full }
        }
        Flow {
            Layout.fillWidth: true
            spacing: 4
            Repeater {
                model: [0].concat(DiskModel.clusterSizes(ff.fs))
                delegate: Pill {
                    required property int modelData
                    label: modelData === 0 ? "default" : modelData >= 1048576 ? (modelData / 1048576) + "M" : modelData >= 1024 ? (modelData / 1024) + "K" : String(modelData)
                    active: ff.cluster === modelData
                    implicitHeight: 20
                    onClicked: ff.cluster = modelData
                }
            }
        }
        Text {
            visible: ff.problem !== ""
            Layout.fillWidth: true; wrapMode: Text.WordWrap
            text: ff.problem; color: view.alert; font.family: Theme.font; font.pixelSize: 11
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 14
            Text { text: "disks"; color: Theme.text; font.family: Theme.font; font.pixelSize: 22 }
            Text {
                text: DiskModel.count + " disk" + (DiskModel.count === 1 ? "" : "s") + (DiskModel.loading ? "  ·  reading" : "")
                color: Theme.dim; font.family: Theme.font; font.pixelSize: 13
            }
            Text {
                visible: !DiskModel.elevated
                text: "read-only: not elevated"
                color: view.warn; font.family: Theme.font; font.pixelSize: 12
            }
            Text {
                visible: DiskModel.error !== ""
                Layout.fillWidth: true; elide: Text.ElideRight
                text: DiskModel.error; color: view.alert; font.family: Theme.font; font.pixelSize: 12
            }
            Item { Layout.fillWidth: true }
            Pill { label: "virtual disk"; active: view.form === "vhd"; enabledPill: DiskModel.elevated && !DiskActions.busy; onClicked: { view.form = view.form === "vhd" ? "" : "vhd" } }
            Pill { label: "refresh"; enabledPill: !DiskModel.loading; onClicked: DiskModel.reload() }
        }

        // Progress for whatever is running; a storage job reports percent, the rest only that it is busy.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: DiskActions.busy ? 26 : 0
            visible: Layout.preferredHeight > 0
            radius: 4
            color: Theme.surface
            clip: true
            Rectangle {
                height: parent.height; radius: 4
                width: DiskActions.progress >= 0 ? parent.width * DiskActions.progress / 100 : parent.width * 0.25
                color: Qt.rgba(view.hue.r, view.hue.g, view.hue.b, 0.3)
                Behavior on width { NumberAnimation { duration: 300 } }
                SequentialAnimation on x {
                    running: DiskActions.busy && DiskActions.progress < 0
                    loops: Animation.Infinite
                    NumberAnimation { from: 0; to: 600; duration: 1400 }
                }
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter; x: 10
                text: DiskActions.job + (DiskActions.progress >= 0 ? "  " + DiskActions.progress + "%" : "")
                color: Theme.text; font.family: Theme.font; font.pixelSize: 12
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12

            // Disks, each with its layout drawn to scale.
            ListView {
                SmoothWheel { flick: list }
                id: list
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 10
                model: DiskModel
                boundsBehavior: Flickable.StopAtBounds

                delegate: Panel {
                    id: card
                    required property int number
                    required property string name
                    required property real size
                    required property string style
                    required property string bus
                    required property string media
                    required property string health
                    required property bool offline
                    required property bool readOnly
                    required property bool critical
                    required property bool dynamic
                    required property bool isVirtual
                    required property var segments
                    readonly property bool chosen: view.selDisk === number
                    width: ListView.view.width
                    height: 112
                    hue: view.hue
                    heat: chosen ? 0.9 : 0
                    opacity: offline ? 0.6 : 1

                    TapHandler { onTapped: view.pick(card.number, -1, false, 0) }

                    RowLayout {
                        x: 14; y: 10
                        width: parent.width - 28
                        spacing: 8
                        Text { text: "disk " + card.number; color: Theme.text; font.family: Theme.font; font.pixelSize: 15 }
                        Text { text: card.name; color: Theme.dim; font.family: Theme.font; font.pixelSize: 13; elide: Text.ElideRight; Layout.maximumWidth: 280 }
                        Text { text: Theme.bytes(card.size); color: Theme.dim; font.family: Theme.mono; font.pixelSize: 12 }
                        Text { text: [card.style, card.bus, card.media].filter(s => s).join("  ·  "); color: Theme.faint; font.family: Theme.font; font.pixelSize: 12 }
                        Item { Layout.fillWidth: true }
                        Chip { visible: card.critical; label: "system"; tint: view.warn }
                        Chip { visible: card.dynamic; label: "dynamic: read-only"; tint: view.alert }
                        Chip { visible: card.isVirtual; label: "vhd"; tint: "#89b4fa" }
                        Chip { visible: card.offline; label: "offline"; tint: Theme.dim }
                        Chip { visible: card.readOnly; label: "read-only"; tint: Theme.dim }
                        Chip { label: card.health; tint: view.healthColor(card.health) }
                    }

                    // Layout bar. Small partitions keep a minimum width so the ESP and MSR stay clickable.
                    Item {
                        id: bar
                        x: 14; y: 40
                        width: parent.width - 28
                        height: 58
                        readonly property real minW: 26
                        readonly property var widths: {
                            const segs = card.segments
                            const avail = width - (segs.length - 1) * 3
                            let small = 0, smallW = 0
                            for (const s of segs) if (s.frac * avail < minW) { small += s.frac; smallW += minW }
                            const rest = Math.max(0, avail - smallW)
                            return segs.map(s => s.frac * avail < minW ? minW : (1 - small > 0 ? s.frac / (1 - small) * rest : 0))
                        }
                        Text {
                            visible: card.segments.length === 0
                            anchors.centerIn: parent
                            text: card.offline ? "offline" : "no layout"
                            color: Theme.faint; font.family: Theme.font; font.pixelSize: 12
                        }
                        Row {
                            spacing: 3
                            Repeater {
                                model: card.segments
                                delegate: Rectangle {
                                    id: seg
                                    required property var modelData
                                    required property int index
                                    readonly property bool isPart: modelData.kind === "part"
                                    readonly property bool isFree: modelData.kind === "free"
                                    readonly property bool picked: card.chosen && (isPart ? view.selOffset === modelData.offset : isFree && view.selFree && view.selOffset === modelData.offset)
                                    width: bar.widths[index] || 0
                                    height: bar.height
                                    radius: 4
                                    color: isPart ? Qt.rgba(roleCol.r, roleCol.g, roleCol.b, 0.16) : modelData.kind === "reserved" ? Theme.surface2 : "transparent"
                                    border.color: picked ? Theme.text : isPart ? Qt.rgba(roleCol.r, roleCol.g, roleCol.b, 0.7) : isFree ? Theme.faint : "transparent"
                                    border.width: picked ? 2 : 1
                                    readonly property color roleCol: view.roleColor(modelData.role || "")
                                    clip: true

                                    // Fill shows how much of the volume is used.
                                    Rectangle {
                                        visible: seg.isPart && seg.modelData.hasVolume && seg.modelData.volumeSize > 0
                                        x: 1; y: parent.height - 5; height: 4; radius: 2
                                        width: (parent.width - 2) * (seg.modelData.used || 0) / Math.max(1, seg.modelData.volumeSize || 1)
                                        color: (seg.modelData.free || 0) / Math.max(1, seg.modelData.volumeSize || 1) < 0.1 ? view.alert : seg.roleCol
                                    }
                                    Column {
                                        visible: seg.width > 54
                                        x: 6; y: 5
                                        width: seg.width - 12
                                        spacing: 1
                                        Text {
                                            width: parent.width; elide: Text.ElideRight
                                            text: seg.isPart ? ((seg.modelData.letter ? seg.modelData.letter + ":  " : "") + (seg.modelData.label || seg.modelData.role)) : seg.isFree ? "unallocated" : ""
                                            color: Theme.text; font.family: Theme.font; font.pixelSize: 11
                                        }
                                        Text {
                                            width: parent.width; elide: Text.ElideRight
                                            text: seg.modelData.kind === "reserved" ? "" : Theme.bytes(seg.modelData.size) + (seg.isPart && seg.modelData.fs ? "  " + seg.modelData.fs : "")
                                            color: Theme.dim; font.family: Theme.mono; font.pixelSize: 10
                                        }
                                        Text {
                                            width: parent.width; elide: Text.ElideRight
                                            visible: seg.isPart
                                            text: [seg.modelData.bitlocker && seg.modelData.bitlocker !== "off" ? "bitlocker " + seg.modelData.bitlocker : "",
                                                   seg.modelData.hidden ? "hidden" : "", seg.modelData.pagefile ? "pagefile" : "",
                                                   seg.modelData.aligned === false ? "misaligned" : ""].filter(s => s).join("  ")
                                            color: seg.modelData.aligned === false ? view.warn : Theme.faint
                                            font.family: Theme.font; font.pixelSize: 10
                                        }
                                    }
                                    HoverHandler { cursorShape: seg.modelData.kind === "reserved" ? Qt.ArrowCursor : Qt.PointingHandCursor }
                                    TapHandler {
                                        enabled: seg.modelData.kind !== "reserved"
                                        onTapped: view.pick(card.number, seg.modelData.offset, seg.isFree, seg.modelData.size)
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Detail and actions for whatever is selected.
            Panel {
                Layout.preferredWidth: 400
                Layout.fillHeight: true
                hue: view.hue

                Flickable {
                    SmoothWheel { flick: detailFlick }
                    id: detailFlick
                    anchors.fill: parent
                    anchors.margins: 14
                    contentHeight: detailCol.implicitHeight
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds

                    ColumnLayout {
                        id: detailCol
                        width: detailFlick.width
                        spacing: 8

                        // ---- virtual disk create / attach ----
                        ColumnLayout {
                            visible: view.form === "vhd"
                            Layout.fillWidth: true
                            spacing: 6
                            Caption { text: "virtual disk" }
                            Field { id: vhdPath; Layout.fillWidth: true; mono: true; placeholder: "C:\\path\\disk.vhdx" }
                            RowLayout {
                                spacing: 6
                                Text { text: "size MB"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
                                Field { id: vhdSize; Layout.preferredWidth: 90; text: "1024"; validator: IntValidator { bottom: 3; top: 67108864 } }
                                Pill { id: vhdDyn; property bool on: true; label: on ? "dynamic" : "fixed"; active: on; onClicked: on = !on }
                            }
                            RowLayout {
                                spacing: 6
                                Pill {
                                    label: "create and attach"
                                    enabledPill: vhdPath.text.length > 4
                                    onClicked: DiskActions.vhdCreate(vhdPath.text, Number(vhdSize.text) * 1048576, vhdDyn.on, true)
                                }
                                Pill {
                                    label: "attach existing"
                                    enabledPill: vhdPath.text.length > 4
                                    onClicked: DiskActions.vhdAttach(vhdPath.text, false)
                                }
                                Pill { label: "cancel"; onClicked: view.form = "" }
                            }
                            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.line }
                        }

                        Text {
                            visible: view.selDisk < 0 && view.form !== "vhd"
                            Layout.fillWidth: true; wrapMode: Text.WordWrap
                            text: "pick a disk or a partition"
                            color: Theme.faint; font.family: Theme.font; font.pixelSize: 13
                        }

                        // ---- disk ----
                        ColumnLayout {
                            visible: view.selDisk >= 0 && view.d.number !== undefined
                            Layout.fillWidth: true
                            spacing: 4
                            Text { text: "disk " + view.d.number + "  " + (view.d.name || ""); color: Theme.text; font.family: Theme.font; font.pixelSize: 15; elide: Text.ElideRight; Layout.fillWidth: true }
                            Text {
                                visible: view.d.critical === true
                                Layout.fillWidth: true; wrapMode: Text.WordWrap
                                text: "holds the running system (" + (view.d.criticalWhy || "") + "). writes here ask for the disk number."
                                color: view.warn; font.family: Theme.font; font.pixelSize: 11
                            }
                            Text {
                                visible: view.d.dynamic === true
                                Layout.fillWidth: true; wrapMode: Text.WordWrap
                                text: "dynamic disk: shown read-only. the storage api cannot manage ldm volumes."
                                color: view.alert; font.family: Theme.font; font.pixelSize: 11
                            }
                            Fact { k: "model"; v: view.d.model || "" }
                            Fact { k: "serial"; v: view.d.serial || "" }
                            Fact { k: "firmware"; v: view.d.firmware || "" }
                            Fact { k: "size"; v: view.d.size ? Theme.bytes(view.d.size) + "  (" + view.d.size + " B)" : "" }
                            Fact { k: "unallocated"; v: view.d.largestFree ? Theme.bytes(view.d.largestFree) + " largest run" : "" }
                            Fact { k: "partition style"; v: view.d.style || "" }
                            Fact { k: "bus / media"; v: [view.d.bus, view.d.media].filter(s => s).join("  ·  ") }
                            Fact { k: "sectors"; v: view.d.logicalSector ? view.d.logicalSector + " logical, " + view.d.physicalSector + " physical" : "" }
                            Fact { k: "health"; v: view.d.health || ""; vc: view.healthColor(view.d.health) }
                            Fact { k: "status"; v: view.d.operational || "" }
                            Fact { k: "backing file"; v: view.d.isVirtual ? (view.d.location || "") : "" }

                            Caption { text: "reliability"; visible: !!(view.d.reliability && view.d.reliability.temperature !== undefined); Layout.topMargin: 6 }
                            Fact { k: "temperature"; v: view.d.reliability && view.d.reliability.temperature > 0 ? view.d.reliability.temperature + " °C" + (view.d.reliability.temperatureMax > 0 ? "  (max " + view.d.reliability.temperatureMax + ")" : "") : "" }
                            Fact { k: "wear"; v: view.d.reliability && view.d.reliability.wear >= 0 && view.d.media === "ssd" ? view.d.reliability.wear + "% of rated life" : ""; vc: view.d.reliability && view.d.reliability.wear > 80 ? view.alert : Theme.text }
                            Fact { k: "power-on"; v: view.d.reliability && view.d.reliability.powerOnHours > 0 ? Math.round(view.d.reliability.powerOnHours) + " h  (" + (view.d.reliability.powerOnHours / 8766).toFixed(1) + " y)" : "" }
                            Fact {
                                k: "read errors"
                                v: view.d.reliability && view.d.reliability.readErrors >= 0 ? view.d.reliability.readErrors + " total, " + Math.max(0, view.d.reliability.readErrorsUncorrected) + " uncorrected" : ""
                                vc: view.d.reliability && view.d.reliability.readErrorsUncorrected > 0 ? view.alert : Theme.text
                            }
                            Fact {
                                k: "write errors"
                                v: view.d.reliability && view.d.reliability.writeErrors >= 0 ? view.d.reliability.writeErrors + " total, " + Math.max(0, view.d.reliability.writeErrorsUncorrected) + " uncorrected" : ""
                                vc: view.d.reliability && view.d.reliability.writeErrorsUncorrected > 0 ? view.alert : Theme.text
                            }
                            Fact { k: "start/stop"; v: view.d.reliability && view.d.reliability.startStop > 0 ? String(view.d.reliability.startStop) : "" }
                            Fact { k: "max latency"; v: view.d.reliability && view.d.reliability.readLatencyMax > 0 ? view.d.reliability.readLatencyMax + " ms read, " + view.d.reliability.writeLatencyMax + " ms write" : "" }

                            Caption { text: "disk"; Layout.topMargin: 6 }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 6
                                Pill {
                                    label: view.d.offline ? "bring online" : "take offline"
                                    enabledPill: !view.locked
                                    onClicked: {
                                        const on = view.d.offline === true
                                        view.ask(on ? "bring online" : "take offline", -1, t => DiskActions.setOnline(view.d.number, view.d.uniqueId, on, t),
                                                 on ? "" : "volumes on it disappear until it is brought back online.")
                                    }
                                }
                                Pill {
                                    label: view.d.readOnly ? "make writable" : "make read-only"
                                    enabledPill: !view.locked
                                    onClicked: {
                                        const ro = view.d.readOnly !== true
                                        view.ask(ro ? "make read-only" : "make writable", -1, t => DiskActions.setReadOnly(view.d.number, view.d.uniqueId, ro, t), "")
                                    }
                                }
                                Pill {
                                    visible: view.d.initialized === false
                                    label: "initialize gpt"
                                    enabledPill: !view.locked
                                    onClicked: view.ask("initialize as gpt", -1, t => DiskActions.initialize(view.d.number, view.d.uniqueId, "gpt", t), "")
                                }
                                Pill {
                                    visible: view.d.initialized === false
                                    label: "initialize mbr"
                                    enabledPill: !view.locked
                                    onClicked: view.ask("initialize as mbr", -1, t => DiskActions.initialize(view.d.number, view.d.uniqueId, "mbr", t), "")
                                }
                                Pill {
                                    visible: view.d.initialized === true
                                    readonly property string to: view.d.style === "gpt" ? "mbr" : "gpt"
                                    readonly property string why: view.selDisk >= 0 ? (DiskModel.tick, DiskModel.checkConvert(view.selDisk, to)) : ""
                                    label: "convert to " + to
                                    enabledPill: !view.locked && why === ""
                                    onClicked: view.ask("convert to " + to, -1, t => DiskActions.convert(view.d.number, view.d.uniqueId, to, t), "")
                                }
                                Pill {
                                    visible: view.d.isVirtual === true
                                    label: "detach vhd"
                                    enabledPill: !view.locked
                                    onClicked: view.ask("detach", -1, t => DiskActions.vhdDetach(view.d.number, view.d.uniqueId, view.d.location, t),
                                                        "the file stays on disk: " + view.d.location)
                                }
                                Pill {
                                    label: "clean"
                                    danger: true
                                    enabledPill: !view.locked && view.d.initialized === true
                                    onClicked: view.ask("clean (delete every partition)", -1, t => DiskActions.clean(view.d.number, view.d.uniqueId, true, t),
                                                        "every partition is removed, recovery and oem included. the data is not recoverable from here.")
                                }
                            }
                        }

                        // ---- unallocated ----
                        ColumnLayout {
                            visible: view.selFree && view.selDisk >= 0
                            Layout.fillWidth: true
                            spacing: 6
                            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.line; Layout.topMargin: 6 }
                            Caption { text: "unallocated  " + Theme.bytes(view.freeSize) }
                            RowLayout {
                                spacing: 6
                                Text { text: "size MB"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
                                Field { id: newSize; Layout.preferredWidth: 100; placeholder: "all: " + view.mb(view.freeSize); validator: IntValidator { bottom: 1 } }
                                Text { text: "letter"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
                                Field { id: newLetter; Layout.preferredWidth: 36; placeholder: "auto"; validator: RegularExpressionValidator { regularExpression: /[C-Zc-z]?/ } }
                            }
                            Pill { id: doFormat; property bool on: true; label: on ? "format it" : "leave unformatted"; active: on; onClicked: on = !on }
                            FormatForm {
                                id: newFs
                                visible: doFormat.on
                                Layout.fillWidth: true
                                volumeSize: newSize.text ? Number(newSize.text) * 1048576 : view.freeSize
                            }
                            Pill {
                                label: "create partition"
                                enabledPill: !view.locked && (!doFormat.on || newFs.problem === "")
                                onClicked: {
                                    const size = newSize.text ? Number(newSize.text) * 1048576 : 0
                                    const fs = doFormat.on ? newFs.fs : ""
                                    view.ask("create a " + (size ? Theme.bytes(size) : "max size") + " partition" + (fs ? " formatted " + fs : ""), -1,
                                             t => DiskActions.createPartition(view.d.number, view.d.uniqueId, size, newLetter.text, fs, newFs.label, newFs.cluster, newFs.full, t), "")
                                }
                            }
                        }

                        // ---- partition ----
                        ColumnLayout {
                            visible: view.part !== null
                            Layout.fillWidth: true
                            spacing: 4
                            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.line; Layout.topMargin: 6 }
                            Text {
                                text: view.part ? "partition " + view.part.number + (view.part.letter ? "  " + view.part.letter + ":" : "") + (view.part.label ? "  " + view.part.label : "") : ""
                                color: Theme.text; font.family: Theme.font; font.pixelSize: 14
                            }
                            Fact { k: "type"; v: view.part ? view.part.type : "" }
                            Fact { k: "offset"; v: view.part ? Theme.bytes(view.part.offset) + (view.part.aligned ? "" : "  misaligned") : ""; vc: view.part && !view.part.aligned ? view.warn : Theme.text }
                            Fact { k: "size"; v: view.part ? Theme.bytes(view.part.size) : "" }
                            Fact { k: "filesystem"; v: view.part && view.part.fs ? view.part.fs + (view.part.cluster ? ", " + Theme.bytes(view.part.cluster) + " clusters" : "") : "" }
                            Fact { k: "used"; v: view.part && view.part.hasVolume ? Theme.bytes(view.part.used) + " of " + Theme.bytes(view.part.volumeSize) : "" }
                            Fact { k: "bitlocker"; v: view.part ? view.part.bitlocker : "" }
                            Fact { k: "mounts"; v: view.part ? view.part.mounts.join("  ") : "" }
                            Fact {
                                k: "flags"
                                v: view.part ? [view.part.system ? "system" : "", view.part.boot ? "boot" : "", view.part.pagefile ? "pagefile" : "",
                                                view.part.hidden ? "hidden" : "", view.part.active ? "active" : "", view.part.readOnly ? "read-only" : "",
                                                view.part.noDefaultLetter ? "no auto letter" : "", view.part.offline ? "offline" : ""].filter(s => s).join(", ") : ""
                            }

                            Flow {
                                Layout.fillWidth: true
                                Layout.topMargin: 6
                                spacing: 6
                                Pill { label: "format"; active: view.form === "format"; enabledPill: !view.locked; onClicked: view.form = view.form === "format" ? "" : "format" }
                                Pill {
                                    label: "shrink / extend"; active: view.form === "resize"; enabledPill: !view.locked && !!view.part && view.part.hasVolume === true
                                    onClicked: {
                                        view.form = view.form === "resize" ? "" : "resize"
                                        if (view.form === "resize") DiskActions.querySize(view.d.number, view.d.uniqueId, view.selOffset)
                                    }
                                }
                                Pill { label: "letter / mount"; active: view.form === "mount"; enabledPill: !view.locked; onClicked: view.form = view.form === "mount" ? "" : "mount" }
                                Pill { label: "label"; active: view.form === "label"; enabledPill: !view.locked && !!view.part && view.part.hasVolume === true; onClicked: view.form = view.form === "label" ? "" : "label" }
                                Pill { label: "attributes"; active: view.form === "attrs"; enabledPill: !view.locked; onClicked: view.form = view.form === "attrs" ? "" : "attrs" }
                                Pill {
                                    label: "delete"; danger: true; enabledPill: !view.locked
                                    onClicked: view.ask("delete partition " + view.part.number, view.selOffset,
                                                        t => DiskActions.deletePartition(view.d.number, view.d.uniqueId, view.selOffset, t),
                                                        view.part.role !== "data" ? "this is a " + view.part.role + " partition; windows may not boot or recover without it." : "")
                                }
                            }

                            // format
                            ColumnLayout {
                                visible: view.form === "format" && view.part !== null
                                Layout.fillWidth: true
                                spacing: 6
                                FormatForm { id: reFs; Layout.fillWidth: true; volumeSize: view.part ? view.part.size : 0 }
                                Pill {
                                    label: "format"; danger: true
                                    enabledPill: !view.locked && reFs.problem === ""
                                    onClicked: view.ask("format as " + reFs.fs, view.selOffset,
                                                        t => DiskActions.format(view.d.number, view.d.uniqueId, view.selOffset, reFs.fs, reFs.label, reFs.cluster, reFs.full, t),
                                                        "everything on the volume is erased.")
                                }
                            }

                            // shrink and extend, limited by GetSupportedSize
                            ColumnLayout {
                                id: rz
                                visible: view.form === "resize" && view.part !== null
                                Layout.fillWidth: true
                                spacing: 6
                                readonly property real cur: view.part ? view.part.size : 0
                                readonly property real by: Number(rzBy.text || 0) * 1048576
                                readonly property var shrink: view.range ? DiskModel.planShrink(cur, view.range.min, view.range.max, by) : null
                                readonly property var extend: view.range ? DiskModel.planExtend(cur, view.range.min, view.range.max, by) : null
                                Text {
                                    Layout.fillWidth: true; wrapMode: Text.WordWrap
                                    text: view.range ? "can shrink by up to " + Theme.bytes(Math.max(0, rz.cur - view.range.min)) + ", extend by up to " + Theme.bytes(Math.max(0, view.range.max - rz.cur))
                                                     : "reading limits from the volume…"
                                    color: Theme.dim; font.family: Theme.font; font.pixelSize: 11
                                }
                                RowLayout {
                                    spacing: 6
                                    Text { text: "by MB"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
                                    Field { id: rzBy; Layout.preferredWidth: 100; validator: IntValidator { bottom: 1 } }
                                    Pill {
                                        label: "shrink"
                                        enabledPill: !view.locked && rz.shrink !== null && rz.shrink.ok
                                        onClicked: view.ask("shrink by " + Theme.bytes(rz.shrink.delta) + " to " + Theme.bytes(rz.shrink.newSize), view.selOffset,
                                                            t => DiskActions.resize(view.d.number, view.d.uniqueId, view.selOffset, rz.shrink.newSize, t), "")
                                    }
                                    Pill {
                                        label: "extend"
                                        enabledPill: !view.locked && rz.extend !== null && rz.extend.ok
                                        onClicked: view.ask("extend by " + Theme.bytes(rz.extend.delta) + " to " + Theme.bytes(rz.extend.newSize), view.selOffset,
                                                            t => DiskActions.resize(view.d.number, view.d.uniqueId, view.selOffset, rz.extend.newSize, t), "")
                                    }
                                }
                                Text {
                                    visible: rz.by > 0 && rz.shrink !== null && !rz.shrink.ok && rz.extend !== null && !rz.extend.ok
                                    text: rz.shrink ? rz.shrink.why : ""
                                    color: view.warn; font.family: Theme.font; font.pixelSize: 11
                                }
                            }

                            // letter and folder mounts
                            ColumnLayout {
                                visible: view.form === "mount" && view.part !== null
                                Layout.fillWidth: true
                                spacing: 6
                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    Repeater {
                                        model: view.form === "mount" ? DiskModel.freeLetters() : []
                                        delegate: Pill {
                                            required property string modelData
                                            label: modelData + ":"
                                            implicitHeight: 20
                                            enabledPill: !view.locked
                                            onClicked: view.ask("assign " + modelData + ":", view.selOffset,
                                                                t => DiskActions.setLetter(view.d.number, view.d.uniqueId, view.selOffset, modelData, t), "")
                                        }
                                    }
                                }
                                Pill {
                                    visible: !!view.part && view.part.letter !== ""
                                    label: "remove " + (view.part ? view.part.letter : "") + ":"
                                    danger: true
                                    enabledPill: !view.locked
                                    onClicked: view.ask("remove drive letter " + view.part.letter + ":", view.selOffset,
                                                        t => DiskActions.setLetter(view.d.number, view.d.uniqueId, view.selOffset, "", t),
                                                        "programs that use " + view.part.letter + ": stop finding it.")
                                }
                                RowLayout {
                                    spacing: 6
                                    Field { id: mountPath; Layout.fillWidth: true; placeholder: "empty NTFS folder, e.g. C:\\mnt\\data" }
                                    Pill {
                                        label: "mount"
                                        enabledPill: !view.locked && mountPath.text.length > 3
                                        onClicked: view.ask("mount at " + mountPath.text, view.selOffset,
                                                            t => DiskActions.addMount(view.d.number, view.d.uniqueId, view.selOffset, mountPath.text, t), "")
                                    }
                                }
                                Repeater {
                                    model: view.part ? view.part.mounts : []
                                    delegate: RowLayout {
                                        required property string modelData
                                        spacing: 6
                                        Text { Layout.fillWidth: true; text: modelData; color: Theme.text; font.family: Theme.mono; font.pixelSize: 11; elide: Text.ElideMiddle }
                                        Pill {
                                            label: "unmount"; enabledPill: !view.locked
                                            onClicked: view.ask("unmount " + modelData, view.selOffset,
                                                                t => DiskActions.removeMount(view.d.number, view.d.uniqueId, view.selOffset, modelData, t), "")
                                        }
                                    }
                                }
                            }

                            // label
                            RowLayout {
                                visible: view.form === "label" && view.part !== null
                                spacing: 6
                                Field { id: newLabel; Layout.preferredWidth: 180; mono: false; text: view.part ? view.part.label : "" }
                                readonly property string problem: view.part ? DiskModel.checkFormat(view.part.fs || "NTFS", 0, 0, newLabel.text) : ""
                                Pill {
                                    label: "rename"
                                    enabledPill: !view.locked && (parent.problem === "" || parent.problem.indexOf("label") < 0)
                                    onClicked: view.ask("rename to \"" + newLabel.text + "\"", view.selOffset,
                                                        t => DiskActions.setLabel(view.d.number, view.d.uniqueId, view.selOffset, newLabel.text, t), "")
                                }
                            }

                            // attributes
                            Flow {
                                visible: view.form === "attrs" && view.part !== null
                                Layout.fillWidth: true
                                spacing: 6
                                Repeater {
                                    model: view.part ? [
                                        { key: "hidden", label: "hidden", on: view.part.hidden },
                                        { key: "readOnly", label: "read-only", on: view.part.readOnly },
                                        { key: "noDefaultLetter", label: "no auto letter", on: view.part.noDefaultLetter }
                                    ].concat(view.d.style === "mbr" ? [{ key: "active", label: "active", on: view.part.active }] : []) : []
                                    delegate: Pill {
                                        required property var modelData
                                        label: modelData.label
                                        active: modelData.on
                                        enabledPill: !view.locked
                                        onClicked: {
                                            const a = {}
                                            a[modelData.key] = !modelData.on
                                            view.ask((modelData.on ? "clear " : "set ") + modelData.label, view.selOffset,
                                                     t => DiskActions.setAttributes(view.d.number, view.d.uniqueId, view.selOffset, a, t),
                                                     modelData.key === "active" ? "the bios boots from the active partition." : "")
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // One confirm for every write. It names the disk number, model, the volumes
    // touched and the data on them; a system disk also wants the number typed.
    Rectangle {
        id: confirm
        property string verb: ""
        property int disk: -1
        property real offset: -1
        property string note: ""
        property var run: null
        property var imp: ({})
        readonly property bool typedNeeded: imp.critical === true
        readonly property bool typedOk: !typedNeeded || typed.text.trim() === String(disk)
        function open(v, dk, off, fn, n) {
            verb = v; disk = dk; offset = off; run = fn; note = n
            imp = DiskModel.impact(dk, off)
            typed.text = ""
            visible = true
            if (typedNeeded) typed.forceActiveFocus()
        }
        visible: false
        anchors.centerIn: parent
        width: 480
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
            spacing: 12
            Text {
                width: parent.width; wrapMode: Text.WordWrap
                color: Theme.text; font.family: Theme.font; font.pixelSize: 14
                text: confirm.verb + " on disk " + confirm.disk + ", " + (confirm.imp.model || "") + "?"
            }
            Text {
                width: parent.width; wrapMode: Text.WordWrap
                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                text: {
                    const l = confirm.imp.labels || []
                    if (!l.length) return "no volumes " + (confirm.offset >= 0 ? "on this partition." : "on this disk.")
                    return "volumes: " + l.join(", ") + ".  data on them: " + Theme.bytes(confirm.imp.used || 0) + "."
                }
            }
            Text {
                visible: confirm.note !== ""
                width: parent.width; wrapMode: Text.WordWrap
                color: view.warn; font.family: Theme.font; font.pixelSize: 12
                text: confirm.note
            }
            Column {
                visible: confirm.typedNeeded
                width: parent.width
                spacing: 6
                Text {
                    width: parent.width; wrapMode: Text.WordWrap
                    color: view.alert; font.family: Theme.font; font.pixelSize: 12
                    text: "disk " + confirm.disk + " holds the system, boot or pagefile volume. type " + confirm.disk + " to go ahead."
                }
                Field { id: typed; width: 80 }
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
                    opacity: confirm.typedOk ? 1 : 0.35
                    Text { anchors.centerIn: parent; text: "go ahead"; color: "#ffffff"; font.family: Theme.font; font.pixelSize: 13 }
                    TapHandler {
                        enabled: confirm.typedOk
                        onTapped: {
                            const fn = confirm.run
                            const t = typed.text.trim()
                            confirm.visible = false
                            if (fn) fn(t)
                        }
                    }
                }
            }
        }
    }

    Toast { id: toast }
}
