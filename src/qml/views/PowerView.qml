// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Ring0

// Power Options without the curtain: every plan, every setting including the
// ones Windows hides, AC and DC side by side, plus the machine-wide state the
// control panel scatters across five places (sleep states, hibernate, wake
// sources, power requests, battery wear).
Item {
    id: view
    readonly property color hue: {
        for (const v of Theme.views) if (v.key === "power") return v.hue
        return Theme.accent
    }
    readonly property color warn: "#f0a030"
    property int tab: 0                 // 0 settings, 1 system
    property string open: ""            // "sub/id" of the setting being edited
    property string editing: ""         // "rename" or "duplicate" while the name field is up
    readonly property string browsed: PowerModel.scheme
    readonly property bool browsingActive: browsed !== "" && browsed === PowerModel.activeScheme
    readonly property bool capHolding: PowerCap.target > 0

    onVisibleChanged: PowerModel.live = visible
    Component.onCompleted: PowerModel.live = visible

    Connections {
        target: PowerActions
        function onFailed(action, message) { toast.show(action + " failed: " + message, true) }
        function onSucceeded(action, detail) { toast.show(action + (detail ? ": " + detail : ""), false) }
        function onCreated(id) { PowerModel.scheme = id }
    }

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
    component Body: Text {
        color: Theme.text; font.family: Theme.font; font.pixelSize: 12; wrapMode: Text.Wrap
    }
    component Faint: Text {
        color: Theme.faint; font.family: Theme.font; font.pixelSize: 11; wrapMode: Text.Wrap
    }

    // One side (AC or DC) of a setting: option pills for a list, a number field
    // for a range. `scheme` is the plan the write goes to.
    component ValueEditor: ColumnLayout {
        id: ed
        property var s: ({})
        property bool ac: true
        property string scheme: view.browsed
        readonly property real current: ac ? s.ac : s.dc
        spacing: 4
        Caption { text: (ed.ac ? "plugged in" : "on battery") + (ed.s.hasValue ? "" : "  ·  not set in this plan, windows uses its default") }
        Flow {
            visible: !ed.s.range
            Layout.fillWidth: true
            spacing: 4
            Repeater {
                model: ed.s.range ? [] : ed.s.options
                delegate: Pill {
                    required property var modelData
                    label: modelData.name
                    active: modelData.value === ed.current
                    enabledPill: PowerActions.busy.indexOf(ed.s.id) < 0
                    onClicked: PowerActions.setValue(ed.scheme, ed.s.sub, ed.s.id, ed.ac, modelData.value)
                }
            }
        }
        RowLayout {
            visible: ed.s.range === true
            spacing: 6
            Rectangle {
                Layout.preferredWidth: 90; Layout.preferredHeight: 24
                radius: 4; color: Theme.surface2
                border.color: field.activeFocus ? view.hue : Theme.line
                TextInput {
                    id: field
                    anchors.fill: parent; anchors.leftMargin: 8; anchors.rightMargin: 8
                    verticalAlignment: TextInput.AlignVCenter
                    text: String(ed.current)
                    color: Theme.text; selectionColor: view.hue
                    font.family: Theme.mono; font.pixelSize: 12
                    validator: IntValidator { bottom: 0 }
                    onAccepted: ed.commit()
                }
            }
            Faint { text: ed.s.units }
            Pill { label: "set"; onClicked: ed.commit() }
            Faint {
                text: "now " + (ed.ac ? ed.s.acText : ed.s.dcText) + "  ·  " + ed.s.min + " to " + ed.s.max
                      + (ed.s.inc > 1 ? " step " + ed.s.inc : "")
            }
        }
        function commit() {
            const v = Number(field.text)
            if (isNaN(v)) return
            PowerActions.setValue(ed.scheme, ed.s.sub, ed.s.id, ed.ac, v)
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        // PowerCap writes max processor state and boost into the active plan
        // every second, so anyone editing those here needs to know first.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: capRow.implicitHeight + 16
            visible: view.capHolding
            radius: Theme.radius
            color: Qt.rgba(view.warn.r, view.warn.g, view.warn.b, 0.12)
            border.color: view.warn
            RowLayout {
                id: capRow
                anchors.fill: parent; anchors.margins: 8
                Body {
                    Layout.fillWidth: true
                    text: "power cap is holding " + PowerModel.schemeName(PowerModel.activeScheme) + " at " + PowerCap.target
                          + " W: maximum processor state " + PowerCap.maxState + "%, boost " + (PowerCap.boost ? "on" : "off")
                          + (PowerCap.atFloor ? " (at its floor)" : "")
                          + ". It rewrites those two settings every second, so edits to them here will not stick until the cap is released."
                }
                Pill { label: "release cap"; tint: view.warn; onClicked: PowerCap.setTarget(0) }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12

            // Plans and power mode.
            ColumnLayout {
                Layout.preferredWidth: 300
                Layout.minimumWidth: 300
                Layout.maximumWidth: 300
                Layout.fillHeight: true
                spacing: 12

                Panel {
                    title: "plans"
                    hue: view.hue
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    ColumnLayout {
                        anchors.fill: parent; anchors.margins: 10; anchors.topMargin: 2
                        spacing: 6
                        ListView {
                            SmoothWheel { flick: plans }
                            id: plans
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            spacing: 2
                            model: PowerModel.schemes
                            delegate: Rectangle {
                                id: planRow
                                required property var modelData
                                width: plans.width
                                height: 46
                                radius: 5
                                readonly property bool browsed: modelData.id === view.browsed
                                color: browsed ? Theme.surface2 : planHover.hovered ? "#121212" : "transparent"
                                border.color: browsed ? Qt.rgba(view.hue.r, view.hue.g, view.hue.b, 0.5) : "transparent"
                                Rectangle {
                                    x: 8; anchors.verticalCenter: parent.verticalCenter
                                    width: 8; height: 8; radius: 4
                                    color: planRow.modelData.active ? view.hue : "transparent"
                                    border.color: planRow.modelData.active ? view.hue : Theme.faint
                                }
                                Column {
                                    x: 24; anchors.verticalCenter: parent.verticalCenter
                                    width: parent.width - 32
                                    Text {
                                        width: parent.width; elide: Text.ElideRight
                                        text: planRow.modelData.name + (planRow.modelData.active ? "  ·  active" : "")
                                              + (planRow.modelData.active && view.capHolding ? "  ·  capped" : "")
                                        color: Theme.text; font.family: Theme.font; font.pixelSize: 13
                                    }
                                    Text {
                                        width: parent.width; elide: Text.ElideRight
                                        text: planRow.modelData.id
                                        color: Theme.faint; font.family: Theme.mono; font.pixelSize: 10
                                    }
                                }
                                HoverHandler { id: planHover }
                                TapHandler { onTapped: { PowerModel.scheme = planRow.modelData.id; view.editing = "" } }
                            }
                        }

                        Rectangle {
                            visible: view.editing !== ""
                            Layout.fillWidth: true; Layout.preferredHeight: 28
                            radius: 4; color: Theme.surface2; border.color: view.hue
                            TextInput {
                                id: nameField
                                anchors.fill: parent; anchors.leftMargin: 8; anchors.rightMargin: 8
                                verticalAlignment: TextInput.AlignVCenter
                                color: Theme.text; selectionColor: view.hue
                                font.family: Theme.font; font.pixelSize: 13
                                onAccepted: {
                                    if (view.editing === "rename") PowerActions.rename(view.browsed, text)
                                    else PowerActions.duplicate(view.browsed, text)
                                    view.editing = ""
                                }
                                Keys.onEscapePressed: view.editing = ""
                            }
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 4
                            readonly property bool idle: PowerActions.busy.indexOf(view.browsed) < 0
                            Pill { label: "activate"; enabledPill: !view.browsingActive && parent.idle; onClicked: PowerActions.setActive(view.browsed) }
                            Pill {
                                label: "duplicate"
                                active: view.editing === "duplicate"
                                onClicked: {
                                    view.editing = "duplicate"
                                    nameField.text = PowerModel.schemeName(view.browsed) + " copy"
                                    nameField.forceActiveFocus(); nameField.selectAll()
                                }
                            }
                            Pill {
                                label: "rename"
                                active: view.editing === "rename"
                                onClicked: {
                                    view.editing = "rename"
                                    nameField.text = PowerModel.schemeName(view.browsed)
                                    nameField.forceActiveFocus(); nameField.selectAll()
                                }
                            }
                            Pill { label: "export…"; onClicked: PowerActions.exportPlan(view.browsed) }
                            Pill { label: "import…"; onClicked: PowerActions.importPlan() }
                            Pill {
                                label: confirmDelete.running ? "really delete?" : "delete"
                                danger: true
                                enabledPill: !view.browsingActive && parent.idle
                                onClicked: {
                                    if (confirmDelete.running) { confirmDelete.stop(); PowerActions.remove(view.browsed) }
                                    else confirmDelete.start()
                                }
                                Timer { id: confirmDelete; interval: 3000 }
                            }
                        }
                        Faint {
                            Layout.fillWidth: true
                            visible: view.browsingActive
                            text: "the active plan cannot be deleted. edits to it apply immediately."
                        }
                    }
                }

                Panel {
                    title: "power mode"
                    hue: view.hue
                    Layout.fillWidth: true
                    Layout.preferredHeight: 104
                    ColumnLayout {
                        anchors.fill: parent; anchors.margins: 10; anchors.topMargin: 2
                        spacing: 6
                        Row {
                            spacing: 4
                            Repeater {
                                model: [{ k: "efficiency", l: "best efficiency" }, { k: "balanced", l: "balanced" },
                                        { k: "performance", l: "best performance" }]
                                delegate: Pill {
                                    required property var modelData
                                    label: modelData.l
                                    active: PowerModel.overlay === modelData.k
                                    enabledPill: PowerModel.overlaySupported && PowerActions.busy.indexOf("overlay") < 0
                                    onClicked: PowerActions.setOverlay(modelData.k)
                                }
                            }
                        }
                        Faint {
                            Layout.fillWidth: true
                            text: !PowerModel.overlaySupported ? "power modes are not available on this system"
                                : PowerModel.overlay === "battery" ? "currently better battery (a battery-only mode)"
                                : "an overlay on top of the active plan; most machines only honor it over balanced"
                        }
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Pill { label: "settings"; active: view.tab === 0; onClicked: view.tab = 0 }
                    Pill { label: "system"; active: view.tab === 1; onClicked: view.tab = 1 }
                    Item { Layout.preferredWidth: 8 }
                    Caption {
                        visible: view.tab === 0
                        text: PowerModel.schemeName(view.browsed) + "  ·  " + PowerModel.shownCount + " of " + PowerModel.settingCount
                              + " settings, " + PowerModel.hiddenCount + " hidden by windows"
                              + (PowerModel.loading ? "  ·  loading" : "")
                    }
                    Item { Layout.fillWidth: true }
                    Rectangle {
                        visible: view.tab === 0
                        Layout.preferredWidth: 240; Layout.preferredHeight: 28
                        radius: Theme.radius; color: Theme.surface
                        border.color: search.activeFocus ? view.hue : Theme.line
                        TextInput {
                            id: search
                            anchors.fill: parent; anchors.leftMargin: 10; anchors.rightMargin: 10
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.text; selectionColor: view.hue
                            font.family: Theme.font; font.pixelSize: 13
                            onTextChanged: PowerModel.filter = text
                            Keys.onEscapePressed: { text = ""; focus = false }
                        }
                        Text {
                            anchors.fill: search; verticalAlignment: Text.AlignVCenter
                            visible: !search.text && !search.activeFocus
                            text: "filter  ·  name, description, guid"
                            color: Theme.faint; font: search.font
                        }
                    }
                    Pill {
                        visible: view.tab === 0
                        label: "hidden only"
                        active: PowerModel.hiddenOnly
                        onClicked: PowerModel.hiddenOnly = !PowerModel.hiddenOnly
                    }
                }

                // Settings tab
                ListView {
                    SmoothWheel { flick: groups }
                    id: groups
                    visible: view.tab === 0
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    spacing: 12
                    model: PowerModel.groups
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Column {
                        id: grp
                        required property var modelData
                        width: groups.width - 12
                        spacing: 2
                        Row {
                            spacing: 8
                            Text {
                                text: grp.modelData.name
                                color: view.hue; font.family: Theme.font; font.pixelSize: 14
                            }
                            Faint { text: grp.modelData.settings.length + (grp.modelData.hidden ? "  ·  subgroup hidden" : "") }
                        }
                        Repeater {
                            model: grp.modelData.settings
                            delegate: Rectangle {
                                id: row
                                required property var modelData
                                readonly property string key: modelData.sub + "/" + modelData.id
                                readonly property bool expanded: view.open === key
                                width: grp.width
                                height: rowCol.implicitHeight + 12
                                radius: 5
                                color: expanded ? Theme.surface2 : rowHover.hovered ? "#101010" : Theme.surface
                                border.color: expanded ? Qt.rgba(view.hue.r, view.hue.g, view.hue.b, 0.4) : "transparent"
                                HoverHandler { id: rowHover }
                                ColumnLayout {
                                    id: rowCol
                                    x: 10; y: 6
                                    width: parent.width - 20
                                    spacing: 6
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8
                                        ColumnLayout {
                                            // A fixed width rather than fill: a long name or guid otherwise
                                            // raises the column's minimum and shoves the values right.
                                            readonly property real w: groups.width - 12 - 20 - 150 - 150 - 64 - 4 * 8
                                            Layout.preferredWidth: w
                                            Layout.minimumWidth: w
                                            Layout.maximumWidth: w
                                            clip: true
                                            spacing: 0
                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 6
                                                Text {
                                                    Layout.fillWidth: true
                                                    Layout.maximumWidth: implicitWidth
                                                    elide: Text.ElideRight
                                                    text: row.modelData.name
                                                    color: Theme.text; font.family: Theme.font; font.pixelSize: 13
                                                }
                                                Rectangle {
                                                    visible: row.modelData.hidden
                                                    implicitWidth: hidTag.implicitWidth + 10; implicitHeight: 16; radius: 3
                                                    color: Qt.rgba(view.warn.r, view.warn.g, view.warn.b, 0.18)
                                                    Text { id: hidTag; anchors.centerIn: parent; text: "hidden"; color: view.warn; font.family: Theme.font; font.pixelSize: 10 }
                                                }
                                            }
                                            Text {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: row.modelData.id
                                                color: Theme.faint; font.family: Theme.mono; font.pixelSize: 10
                                            }
                                        }
                                        Column {
                                            Layout.preferredWidth: 150
                                            Faint { text: "plugged in" }
                                            Text {
                                                width: 150; elide: Text.ElideRight
                                                text: row.modelData.hasValue ? row.modelData.acText : "not set"
                                                color: Theme.text; font.family: Theme.mono; font.pixelSize: 12
                                            }
                                        }
                                        Column {
                                            Layout.preferredWidth: 150
                                            Faint { text: "on battery" }
                                            Text {
                                                width: 150; elide: Text.ElideRight
                                                text: row.modelData.hasValue ? row.modelData.dcText : "not set"
                                                color: row.modelData.dc !== row.modelData.ac ? view.hue : Theme.text
                                                font.family: Theme.mono; font.pixelSize: 12
                                            }
                                        }
                                        Pill {
                                            Layout.preferredWidth: 64
                                            label: row.modelData.hidden ? "unhide" : "hide"
                                            enabledPill: PowerActions.busy.indexOf(row.modelData.id) < 0
                                            onClicked: PowerActions.setHidden(row.modelData.sub, row.modelData.id, !row.modelData.hidden)
                                        }
                                    }
                                    Body {
                                        visible: row.expanded && row.modelData.description !== ""
                                        Layout.fillWidth: true
                                        color: Theme.dim
                                        text: row.modelData.description
                                    }
                                    RowLayout {
                                        visible: row.expanded
                                        Layout.fillWidth: true
                                        spacing: 24
                                        ValueEditor { Layout.fillWidth: true; Layout.alignment: Qt.AlignTop; s: row.modelData; ac: true }
                                        ValueEditor { Layout.fillWidth: true; Layout.alignment: Qt.AlignTop; s: row.modelData; ac: false }
                                        Pill { Layout.alignment: Qt.AlignTop; label: "done"; onClicked: view.open = "" }
                                    }
                                    Faint {
                                        visible: row.expanded && view.capHolding && view.browsingActive
                                                 && (row.modelData.id === "bc5038f7-23e0-4960-96da-33abaf5935ec"
                                                     || row.modelData.id === "be337238-0d82-4146-a960-4f3749d470c7")
                                        Layout.fillWidth: true
                                        color: view.warn
                                        text: "power cap owns this setting right now and will overwrite it"
                                    }
                                }
                                TapHandler {
                                    // Taps inside the editor belong to its pills and fields.
                                    enabled: !row.expanded
                                    onTapped: view.open = row.key
                                }
                            }
                        }
                    }
                }

                // System tab
                Flickable {
                    SmoothWheel { flick: sys }
                    id: sys
                    visible: view.tab === 1
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    contentHeight: sysGrid.implicitHeight
                    ScrollBar.vertical: ScrollBar {}
                    readonly property var st: PowerModel.system

                    GridLayout {
                        id: sysGrid
                        width: sys.width - 12
                        columns: width > 900 ? 2 : 1
                        columnSpacing: 12
                        rowSpacing: 12

                        Panel {
                            title: "sleep and hibernate"
                            hue: view.hue
                            Layout.fillWidth: true; Layout.alignment: Qt.AlignTop
                            Layout.preferredHeight: sleepCol.implicitHeight + 40
                            ColumnLayout {
                                id: sleepCol
                                anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 10
                                spacing: 8
                                RowLayout {
                                    spacing: 6
                                    Body { text: "hibernate"; Layout.preferredWidth: 110 }
                                    Pill { label: "on"; active: sys.st.hibernate === true; enabledPill: PowerActions.busy.indexOf("hibernate") < 0; onClicked: PowerActions.setHibernate(true) }
                                    Pill { label: "off"; active: sys.st.hibernate === false; enabledPill: PowerActions.busy.indexOf("hibernate") < 0; onClicked: PowerActions.setHibernate(false) }
                                }
                                RowLayout {
                                    spacing: 6
                                    Body { text: "hiberfile"; Layout.preferredWidth: 110 }
                                    Pill { label: "full"; active: sys.st.hiberType === "full"; enabledPill: sys.st.hibernate === true; onClicked: PowerActions.setHiberfileFull(true) }
                                    Pill { label: "reduced"; active: sys.st.hiberType === "reduced"; enabledPill: sys.st.hibernate === true; onClicked: PowerActions.setHiberfileFull(false) }
                                    Faint { text: sys.st.hiberType ? "" : "type not set" }
                                }
                                RowLayout {
                                    spacing: 6
                                    Body { text: "fast startup"; Layout.preferredWidth: 110 }
                                    Pill { label: "on"; active: sys.st.fastStartup === true; enabledPill: PowerActions.busy.indexOf("fast startup") < 0; onClicked: PowerActions.setFastStartup(true) }
                                    Pill { label: "off"; active: sys.st.fastStartup === false; enabledPill: PowerActions.busy.indexOf("fast startup") < 0; onClicked: PowerActions.setFastStartup(false) }
                                    Faint { text: sys.st.fastStartup && !sys.st.hibernate ? "enabled but inert without hibernate" : "" }
                                }
                                Faint {
                                    text: (sys.st.modernStandby ? "modern standby (s0 low power idle)" : "classic sleep (s3 or s1)")
                                          + "  ·  " + (sys.st.onAc ? "on ac power" : "on battery")
                                }
                                Caption { text: "sleep states" }
                                Repeater {
                                    model: sys.st.sleepStates || []
                                    delegate: RowLayout {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 8
                                        Rectangle {
                                            Layout.alignment: Qt.AlignTop; Layout.topMargin: 5
                                            width: 7; height: 7; radius: 3.5
                                            color: modelData.available ? view.hue : "transparent"
                                            border.color: modelData.available ? view.hue : Theme.faint
                                        }
                                        Body { text: modelData.name; Layout.preferredWidth: 160; color: modelData.available ? Theme.text : Theme.dim }
                                        Faint { text: modelData.reason; Layout.fillWidth: true }
                                    }
                                }
                            }
                        }

                        Panel {
                            title: "buttons and lid  ·  active plan"
                            hue: view.hue
                            Layout.fillWidth: true; Layout.alignment: Qt.AlignTop
                            Layout.preferredHeight: btnCol.implicitHeight + 40
                            ColumnLayout {
                                id: btnCol
                                anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 10
                                spacing: 10
                                Repeater {
                                    model: PowerModel.buttons
                                    delegate: ColumnLayout {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 4
                                        Body { text: modelData.name + (modelData.hidden ? "  (hidden)" : "") }
                                        ValueEditor { Layout.fillWidth: true; s: modelData; ac: true; scheme: PowerModel.activeScheme }
                                        ValueEditor { Layout.fillWidth: true; s: modelData; ac: false; scheme: PowerModel.activeScheme }
                                    }
                                }
                                Faint { visible: !sys.st.lid; text: "no lid on this machine; the lid action is kept for docking and remote sessions" }
                            }
                        }

                        Panel {
                            title: "power requests  ·  what is keeping the machine awake"
                            hue: view.hue
                            Layout.fillWidth: true; Layout.alignment: Qt.AlignTop
                            Layout.preferredHeight: reqCol.implicitHeight + 40
                            ColumnLayout {
                                id: reqCol
                                anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 10
                                spacing: 6
                                Faint { visible: PowerModel.requests.length === 0; text: "nothing is holding the display or system awake" }
                                Repeater {
                                    model: PowerModel.requests
                                    delegate: ColumnLayout {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 0
                                        RowLayout {
                                            spacing: 8
                                            Text { text: modelData.category; color: view.hue; font.family: Theme.mono; font.pixelSize: 11; Layout.preferredWidth: 80 }
                                            Text { text: modelData.kind; color: Theme.dim; font.family: Theme.mono; font.pixelSize: 11; Layout.preferredWidth: 60 }
                                            Body { text: modelData.name.replace(/^\\Device\\HarddiskVolume\d+/, ""); Layout.fillWidth: true; wrapMode: Text.WrapAnywhere }
                                        }
                                        Faint { visible: modelData.reason !== ""; text: modelData.reason; leftPadding: 148; Layout.fillWidth: true }
                                    }
                                }
                            }
                        }

                        Panel {
                            title: "wake"
                            hue: view.hue
                            Layout.fillWidth: true; Layout.alignment: Qt.AlignTop
                            Layout.preferredHeight: wakeCol.implicitHeight + 40
                            ColumnLayout {
                                id: wakeCol
                                anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 10
                                spacing: 6
                                Caption { text: "last wake source" }
                                Faint { visible: PowerModel.lastWake.length === 0; text: "no wake recorded since boot" }
                                Repeater {
                                    model: PowerModel.lastWake
                                    delegate: RowLayout {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        Text { text: modelData.key; color: Theme.dim; font.family: Theme.font; font.pixelSize: 12; Layout.preferredWidth: 110 }
                                        Body { text: modelData.value; Layout.fillWidth: true; wrapMode: Text.WrapAnywhere }
                                    }
                                }
                                Caption { text: "wake timers"; Layout.topMargin: 6 }
                                Faint { visible: PowerModel.wakeTimers.length === 0; text: "no wake timers set" }
                                Repeater {
                                    model: PowerModel.wakeTimers
                                    delegate: ColumnLayout {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 0
                                        Body { text: modelData.expires + "  ·  " + modelData.owner.replace(/\\Device\\HarddiskVolume\d+/, ""); Layout.fillWidth: true; wrapMode: Text.WrapAnywhere }
                                        Faint { text: modelData.reason; Layout.fillWidth: true }
                                    }
                                }
                                Caption { text: "devices that can wake the machine"; Layout.topMargin: 6 }
                                Repeater {
                                    model: PowerModel.wakeDevices
                                    delegate: RowLayout {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        Body { text: modelData.name; Layout.fillWidth: true; color: modelData.armed ? Theme.text : Theme.dim }
                                        Pill {
                                            label: modelData.armed ? "armed" : "disarmed"
                                            active: modelData.armed
                                            enabledPill: PowerActions.busy.indexOf(modelData.name) < 0
                                            onClicked: PowerActions.setWakeArmed(modelData.name, !modelData.armed)
                                        }
                                    }
                                }
                            }
                        }

                        Panel {
                            title: "battery"
                            hue: view.hue
                            Layout.fillWidth: true; Layout.alignment: Qt.AlignTop
                            Layout.preferredHeight: batCol.implicitHeight + 40
                            ColumnLayout {
                                id: batCol
                                anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 10
                                spacing: 8
                                Faint { visible: PowerModel.batteries.length === 0; text: "no battery in this machine" }
                                Repeater {
                                    model: PowerModel.batteries
                                    delegate: ColumnLayout {
                                        id: bat
                                        required property var modelData
                                        readonly property color tone: modelData.verdict === "good" ? view.hue
                                                                    : modelData.verdict === "worn" ? view.warn : Theme.accent
                                        Layout.fillWidth: true
                                        spacing: 4
                                        Body { text: [modelData.manufacturer, modelData.name, modelData.chemistry].filter(x => x).join("  ·  ") }
                                        Rectangle {
                                            Layout.fillWidth: true; Layout.preferredHeight: 8; radius: 4; color: Theme.surface2
                                            Rectangle {
                                                width: parent.width * Math.max(0, Math.min(1, bat.modelData.health / 100))
                                                height: parent.height; radius: 4; color: bat.tone
                                            }
                                        }
                                        Body {
                                            text: modelData.health < 0 ? "health unknown: the battery reports relative capacity"
                                                : "health " + modelData.health.toFixed(1) + "% (" + modelData.verdict + ")  ·  "
                                                  + modelData.full + " of " + modelData.design + " design  ·  " + modelData.cycles + " cycles"
                                        }
                                        Faint {
                                            text: modelData.remaining + " left  ·  "
                                                  + (modelData.charging ? "charging" : modelData.online ? "on ac" : "discharging")
                                                  + (modelData.rateW !== 0 ? " at " + Math.abs(modelData.rateW).toFixed(1) + " W" : "")
                                                  + (modelData.minutesLeft >= 0 ? "  ·  about " + Math.floor(modelData.minutesLeft / 60) + " h " + (modelData.minutesLeft % 60) + " min" : "")
                                                  + (modelData.voltage > 0 ? "  ·  " + modelData.voltage.toFixed(2) + " V" : "")
                                        }
                                    }
                                }
                            }
                        }

                        Faint {
                            visible: PowerModel.reportError !== ""
                            Layout.fillWidth: true
                            Layout.columnSpan: sysGrid.columns
                            color: view.warn
                            text: PowerModel.reportError
                        }
                    }
                }
            }
        }
    }
}
