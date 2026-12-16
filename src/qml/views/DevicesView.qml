// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Ring0

// Device Manager without the dialogs: the tree by connection or by class, problem
// codes in words, every property, the driver stack down to the filters and the
// files it installed with their signatures, and the driver store beside it.
Item {
    id: view
    readonly property color hue: Theme.views.find(v => v.key === "devices").hue
    readonly property color alert: Theme.accent
    readonly property color warn: "#f0a030"
    readonly property var d: DeviceModel.detail
    readonly property string sel: DeviceModel.selected
    readonly property bool busy: DeviceActions.busy.indexOf(sel) >= 0
    property string tab: "general"
    property bool storeOpen: false
    property string propFilter: ""
    signal showService(string name)

    function focusDevice(id) {
        if (!id) return
        storeOpen = false
        if (DeviceModel.indexOf(id) < 0) { search.text = ""; DeviceModel.problemsOnly = false }
        DeviceModel.selected = id
        Qt.callLater(() => {
            const i = DeviceModel.indexOf(id)
            if (i >= 0) { list.positionViewAtIndex(i, ListView.Center); list.currentIndex = i }
        })
    }
    function dotColor(present, problem, disabled) {
        if (!present) return Theme.faint
        if (disabled) return Theme.dim
        if (problem) return view.alert
        return view.hue
    }
    function trustColor(t) {
        if (t === "signed") return view.hue
        if (t === "unsigned" || t === "invalid") return view.alert
        return Theme.faint
    }
    function ago(ms) {
        const s = Math.max(0, (Date.now() - ms) / 1000)
        if (s < 120) return Math.round(s) + "s ago"
        if (s < 7200) return Math.round(s / 60) + "m ago"
        return Math.round(s / 3600) + "h ago"
    }

    Connections {
        target: DeviceActions
        function onFailed(action, name, message) { toast.show(action + (name ? " " + name : "") + ": " + message, true) }
        function onSucceeded(action, name, restart) {
            toast.show(action + (name ? " " + name : "") + (restart ? ": done, restart windows to finish" : ": done"), restart)
        }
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

    // Key and a selectable value, so ids and paths can be copied straight out.
    component Kv: RowLayout {
        id: kv
        property string k
        property string v
        property color tint: Theme.dim
        property bool mono: true
        Layout.fillWidth: true
        visible: v !== ""
        spacing: 10
        Text { Layout.preferredWidth: 96; Layout.alignment: Qt.AlignTop; text: kv.k; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
        TextEdit {
            Layout.fillWidth: true
            text: kv.v
            readOnly: true
            selectByMouse: true
            wrapMode: TextEdit.WrapAnywhere
            color: kv.tint
            selectionColor: Qt.rgba(view.hue.r, view.hue.g, view.hue.b, 0.4)
            font.family: kv.mono ? Theme.mono : Theme.font
            font.pixelSize: 11
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 14
            Text { text: "devices"; color: Theme.text; font.family: Theme.font; font.pixelSize: 22 }
            Text {
                text: DeviceModel.loading ? "reading the device tree…"
                    : DeviceModel.present + " present  ·  " + DeviceModel.phantoms + " not connected  ·  "
                      + DeviceModel.problems.length + " with problems"
                color: Theme.dim; font.family: Theme.font; font.pixelSize: 13
                Layout.alignment: Qt.AlignBaseline
            }
            Rectangle {
                visible: DeviceModel.live
                Layout.preferredWidth: 7; Layout.preferredHeight: 7; radius: 3.5
                color: view.hue
                SequentialAnimation on opacity {
                    running: DeviceModel.live && view.visible
                    loops: Animation.Infinite
                    NumberAnimation { to: 0.3; duration: 900 }
                    NumberAnimation { to: 1; duration: 900 }
                }
            }
            Text { visible: DeviceModel.live; text: "live"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 11 }
            Item { Layout.fillWidth: true }
            Rectangle {
                Layout.preferredWidth: 260; Layout.preferredHeight: 28
                radius: 14; color: Theme.surface; border.color: search.activeFocus ? view.hue : Theme.line
                TextInput {
                    id: search
                    anchors.fill: parent; anchors.leftMargin: 14; anchors.rightMargin: 14
                    verticalAlignment: TextInput.AlignVCenter
                    color: Theme.text; font.family: Theme.font; font.pixelSize: 13
                    selectByMouse: true
                    onTextChanged: DeviceModel.filter = text
                    Keys.onEscapePressed: text = ""
                }
                Text {
                    visible: search.text === "" && !search.activeFocus
                    anchors.verticalCenter: parent.verticalCenter; x: 14
                    text: "filter by name, id, class, driver"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 13
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Pill { label: "by connection"; active: DeviceModel.mode === "connection"; onClicked: DeviceModel.mode = "connection" }
            Pill { label: "by class"; active: DeviceModel.mode === "class"; onClicked: DeviceModel.mode = "class" }
            Item { Layout.preferredWidth: 8 }
            Pill {
                label: "hidden and disconnected" + (DeviceModel.showHidden ? "" : "  (" + (DeviceModel.phantoms + DeviceModel.hiddenCount) + ")")
                active: DeviceModel.showHidden
                onClicked: DeviceModel.showHidden = !DeviceModel.showHidden
            }
            Pill {
                visible: DeviceModel.problems.length > 0 || DeviceModel.problemsOnly
                label: DeviceModel.problems.length + " with problems"
                tint: view.alert
                active: DeviceModel.problemsOnly
                onClicked: DeviceModel.problemsOnly = !DeviceModel.problemsOnly
            }
            Pill { label: "expand all"; onClicked: DeviceModel.expandAll(true) }
            Pill { label: "collapse all"; onClicked: DeviceModel.expandAll(false) }
            Item { Layout.fillWidth: true }
            Pill {
                label: DeviceActions.scanning ? "scanning…" : "scan for hardware changes"
                enabledPill: !DeviceActions.scanning
                onClicked: DeviceActions.scan()
            }
            Pill {
                label: "driver store"
                active: view.storeOpen
                onClicked: { view.storeOpen = !view.storeOpen; if (view.storeOpen) DeviceModel.reloadStore() }
            }
        }

        // Arrivals and removals since the view opened, newest first.
        Flow {
            Layout.fillWidth: true
            visible: DeviceModel.recent.length > 0
            spacing: 6
            Caption { text: "recent"; height: 22; verticalAlignment: Text.AlignVCenter }
            Repeater {
                model: DeviceModel.recent.slice(0, 6)
                delegate: Pill {
                    required property var modelData
                    label: (modelData.kind === "arrived" ? "+ " : "- ")
                           + (DeviceModel.tick, modelData.name || DeviceModel.displayName(modelData.id))
                           + "  ·  " + view.ago(modelData.t)
                    tint: modelData.kind === "arrived" ? view.hue : view.warn
                    active: true
                    onClicked: view.focusDevice(modelData.id)
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            ListView {
                SmoothWheel { flick: list }
                id: list
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: DeviceModel
                boundsBehavior: Flickable.StopAtBounds
                cacheBuffer: 600
                highlightFollowsCurrentItem: false
                ScrollBar.vertical: ScrollBar {
                    policy: ScrollBar.AsNeeded
                    contentItem: Rectangle { implicitWidth: 4; radius: 2; color: Theme.faint }
                }

                delegate: Item {
                    id: row
                    required property int index
                    required property string key
                    required property string deviceId
                    required property string name
                    required property int depth
                    required property bool header
                    required property int children
                    required property bool expanded
                    required property bool present
                    required property bool hidden
                    required property int problem
                    required property string problemText
                    required property bool disabled
                    required property string sub
                    readonly property bool isSel: !header && DeviceModel.selected === deviceId
                    readonly property bool rowBusy: DeviceActions.busy.indexOf(deviceId) >= 0

                    width: list.width
                    height: header ? 34 : 38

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
                        anchors.fill: parent
                        anchors.leftMargin: 10 + row.depth * 16
                        anchors.rightMargin: 10
                        spacing: 0

                        Item {
                            Layout.preferredWidth: 18; Layout.fillHeight: true
                            Text {
                                anchors.centerIn: parent
                                visible: row.children > 0
                                text: "›"
                                rotation: row.expanded ? 90 : 0
                                Behavior on rotation { NumberAnimation { duration: 140 } }
                                color: Theme.dim; font.family: Theme.font; font.pixelSize: 15
                            }
                            TapHandler { enabled: row.children > 0; onTapped: DeviceModel.toggle(row.key) }
                        }
                        Rectangle {
                            visible: !row.header
                            Layout.preferredWidth: 8; Layout.preferredHeight: 8
                            Layout.rightMargin: 10
                            radius: 4
                            color: view.dotColor(row.present, row.problem, row.disabled)
                            border.color: row.hidden ? Theme.dim : "transparent"
                            SequentialAnimation on opacity {
                                running: row.rowBusy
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
                                text: row.name
                                color: row.header ? Theme.text : !row.present || row.disabled ? Theme.dim : Theme.text
                                font.family: Theme.font; font.pixelSize: row.header ? 14 : 13
                                elide: Text.ElideRight
                            }
                            Text {
                                width: parent.width
                                visible: text !== ""
                                text: row.sub
                                color: Theme.faint; font.family: row.header ? Theme.font : Theme.mono; font.pixelSize: 10
                                elide: Text.ElideRight
                            }
                        }
                        Rectangle {
                            visible: !row.header && row.problem > 0 && row.present
                            Layout.preferredWidth: probText.implicitWidth + 14; Layout.preferredHeight: 18
                            Layout.maximumWidth: 320
                            radius: 9
                            color: Qt.rgba(view.alert.r, view.alert.g, view.alert.b, row.disabled ? 0.12 : 0.28)
                            Text {
                                id: probText
                                anchors.fill: parent; anchors.leftMargin: 7; anchors.rightMargin: 7
                                verticalAlignment: Text.AlignVCenter
                                text: row.disabled ? "disabled" : row.problemText
                                color: Theme.text; font.family: Theme.font; font.pixelSize: 10
                                elide: Text.ElideRight
                            }
                        }
                        Rectangle {
                            visible: row.header && row.problem > 0
                            Layout.preferredWidth: 18; Layout.preferredHeight: 18; radius: 9
                            color: "transparent"; border.color: view.alert
                            Text { anchors.centerIn: parent; text: "!"; color: view.alert; font.family: Theme.font; font.pixelSize: 11; font.bold: true }
                        }
                    }

                    HoverHandler { id: rowHover }
                    TapHandler {
                        onTapped: {
                            if (row.header) { DeviceModel.toggle(row.key); return }
                            view.storeOpen = false
                            DeviceModel.selected = row.deviceId
                            list.currentIndex = row.index
                        }
                        onDoubleTapped: if (row.children > 0 && !row.header) DeviceModel.toggle(row.key)
                    }
                }

                Text {
                    anchors.centerIn: parent
                    visible: list.count === 0 && !DeviceModel.loading
                    text: DeviceModel.error !== "" ? DeviceModel.error : "no devices match"
                    color: Theme.dim; font.family: Theme.font; font.pixelSize: 14
                }
            }

            // Detail, or the driver store when it is open.
            Panel {
                Layout.preferredWidth: 520
                Layout.fillHeight: true
                hue: view.storeOpen ? view.hue : (view.d.problem > 0 ? view.alert : view.hue)
                heat: view.storeOpen ? 0.15 : (view.d.problem > 0 ? 0.6 : 0.15)

                Text {
                    anchors.centerIn: parent
                    visible: !view.storeOpen && view.sel === ""
                    text: "select a device"
                    color: Theme.dim; font.family: Theme.font; font.pixelSize: 14
                }

                Flickable {
                    SmoothWheel { flick: detailFlick }
                    id: detailFlick
                    anchors.fill: parent
                    anchors.margins: 16
                    visible: !view.storeOpen && view.sel !== "" && view.d.id !== undefined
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
                        spacing: 12

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            RowLayout {
                                spacing: 10
                                Rectangle {
                                    Layout.preferredWidth: 10; Layout.preferredHeight: 10; radius: 5
                                    color: view.dotColor(view.d.present, view.d.problem, view.d.disabled)
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: view.d.name || ""
                                    color: Theme.text; font.family: Theme.font; font.pixelSize: 18
                                    elide: Text.ElideRight
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: (view.d.cls || "no class") + "  ·  "
                                      + (view.d.gone ? "gone" : !view.d.present ? "not connected"
                                         : view.d.problem > 0 ? (view.d.disabled ? "disabled" : "code " + view.d.problem)
                                         : "working") + (view.busy ? "  ·  working…" : "")
                                      + (DeviceModel.detailLoading ? "  ·  reading…" : "")
                                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: view.d.present === true && view.d.problem > 0 && !view.d.disabled
                                text: (view.d.problemText || "") + (view.d.problemStatus ? "  (" + view.d.problemStatus + ")" : "")
                                color: view.alert; font.family: Theme.font; font.pixelSize: 13
                                wrapMode: Text.WordWrap
                            }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 6
                            Pill {
                                label: view.d.disabled ? "enable" : "disable"
                                visible: view.d.present === true && (view.d.disabled === true || view.d.canDisable === true)
                                enabledPill: !view.busy
                                onClicked: view.d.disabled ? DeviceActions.setEnabled(view.sel, true)
                                                           : confirm.ask("disable", view.sel, view.d)
                            }
                            Pill { label: "update driver…"; visible: !view.d.gone; enabledPill: !view.busy; onClicked: updater.visible = !updater.visible; active: updater.visible }
                            Pill {
                                label: "roll back driver"
                                visible: view.d.present === true && (view.d.inf || "") !== ""
                                enabledPill: !view.busy
                                onClicked: confirm.ask("rollback", view.sel, view.d)
                            }
                            Pill {
                                label: "service " + (view.d.service || "")
                                visible: (view.d.service || "") !== ""
                                onClicked: view.showService(view.d.service)
                            }
                            Pill {
                                label: "parent"
                                visible: (view.d.parentName || "") !== ""
                                onClicked: view.focusDevice(view.d.parent)
                            }
                            Pill {
                                label: "uninstall…"
                                visible: !view.d.gone
                                danger: true
                                enabledPill: !view.busy
                                onClicked: confirm.ask("uninstall", view.sel, view.d)
                            }
                        }

                        // Where to look for the new driver: one .inf, or a folder searched recursively.
                        RowLayout {
                            id: updater
                            visible: false
                            Layout.fillWidth: true
                            spacing: 6
                            Caption { text: "install from" }
                            Pill {
                                label: "an .inf file"
                                onClicked: { const p = DeviceActions.browse(false); if (p) { DeviceActions.updateDriver(view.sel, p); updater.visible = false } }
                            }
                            Pill {
                                label: "a folder"
                                onClicked: { const p = DeviceActions.browse(true); if (p) { DeviceActions.updateDriver(view.sel, p); updater.visible = false } }
                            }
                            Item { Layout.fillWidth: true }
                        }

                        RowLayout {
                            spacing: 6
                            Repeater {
                                model: ["general", "driver", "resources", "properties"]
                                delegate: Pill {
                                    required property string modelData
                                    label: modelData
                                           + (modelData === "driver" && view.d.unsignedFiles > 0 ? "  !" : "")
                                           + (modelData === "properties" && view.d.properties ? "  " + view.d.properties.length : "")
                                    active: view.tab === modelData
                                    tint: modelData === "driver" && view.d.unsignedFiles > 0 ? view.alert : view.hue
                                    onClicked: view.tab = modelData
                                }
                            }
                        }
                        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.line }

                        // General.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: view.tab === "general"
                            spacing: 6
                            Kv { k: "instance id"; v: view.d.id || "" }
                            Kv { k: "description"; v: view.d.description || ""; mono: false }
                            Kv { k: "manufacturer"; v: view.d.manufacturer || ""; mono: false }
                            Kv { k: "location"; v: view.d.location || ""; mono: false }
                            Kv { k: "enumerator"; v: view.d.enumerator || "" }
                            Kv { k: "class guid"; v: view.d.classGuid || "" }
                            Kv { k: "status"; v: (view.d.statusWords || []).join(", "); mono: false }
                            Kv { k: "hardware ids"; v: (view.d.hardwareIds || []).join("\n") }
                            Kv { k: "last arrived"; v: view.d.lastArrival || "" }
                            Kv { k: "last removed"; v: view.d.lastRemoval || "" }
                            Kv { k: "parent"; v: view.d.parentName || ""; mono: false }
                            Caption { visible: (view.d.children || []).length > 0; text: "children"; Layout.topMargin: 6 }
                            Repeater {
                                model: view.d.children || []
                                delegate: Text {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    text: modelData.name
                                    color: modelData.present ? view.hue : Theme.faint
                                    font.family: Theme.font; font.pixelSize: 12
                                    elide: Text.ElideRight
                                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                                    TapHandler { onTapped: view.focusDevice(parent.modelData.id) }
                                }
                            }
                        }

                        // Driver: the package, the stack top to bottom, and its files.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: view.tab === "driver"
                            spacing: 6
                            Text {
                                visible: (view.d.driverError || "") !== "" && !(view.d.driver && view.d.driver.infPath)
                                text: view.d.driverError || ""
                                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12; wrapMode: Text.WordWrap
                                Layout.fillWidth: true
                            }
                            Kv { k: "driver"; v: view.d.driver ? view.d.driver.description : ""; mono: false }
                            Kv { k: "provider"; v: view.d.driverProvider || (view.d.driver ? view.d.driver.provider : ""); mono: false }
                            Kv { k: "version"; v: view.d.driverVersion || (view.d.driver ? view.d.driver.version : "") }
                            Kv { k: "date"; v: view.d.driverDate || (view.d.driver ? view.d.driver.date : "") }
                            Kv { k: "inf"; v: view.d.driver && view.d.driver.infPath ? view.d.driver.infPath : (view.d.inf || "") }
                            Kv { k: "section"; v: view.d.driver ? view.d.driver.section : "" }

                            Caption { text: "stack, top to bottom"; Layout.topMargin: 8; visible: (view.d.stack || []).length > 0 }
                            Repeater {
                                model: view.d.stack || []
                                delegate: RowLayout {
                                    id: sr
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text {
                                        Layout.preferredWidth: 110
                                        text: sr.modelData.role
                                        color: sr.modelData.role === "function" ? Theme.text : Theme.faint
                                        font.family: Theme.font; font.pixelSize: 11
                                    }
                                    Column {
                                        Layout.fillWidth: true
                                        Text {
                                            width: parent.width
                                            text: sr.modelData.service + "  ·  " + sr.modelData.start
                                            color: view.hue; font.family: Theme.mono; font.pixelSize: 11
                                            elide: Text.ElideRight
                                            HoverHandler { cursorShape: Qt.PointingHandCursor }
                                            TapHandler { onTapped: view.showService(sr.modelData.service) }
                                        }
                                        Text {
                                            width: parent.width
                                            text: sr.modelData.image
                                            color: Theme.faint; font.family: Theme.mono; font.pixelSize: 10
                                            elide: Text.ElideMiddle
                                        }
                                    }
                                    Text {
                                        text: sr.modelData.trust || "checking"
                                        color: view.trustColor(sr.modelData.trust)
                                        font.family: Theme.font; font.pixelSize: 11
                                    }
                                }
                            }
                            Kv { k: "attached now"; v: (view.d.liveStack || []).join("\n") }

                            Caption {
                                Layout.topMargin: 8
                                visible: (view.d.files || []).length > 0
                                text: "files  ·  " + (view.d.files || []).length
                                      + (view.d.unsignedFiles > 0 ? "  ·  " + view.d.unsignedFiles + " not validly signed" : "")
                            }
                            Repeater {
                                model: view.d.files || []
                                delegate: RowLayout {
                                    id: fr
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text {
                                        Layout.fillWidth: true
                                        text: fr.modelData.path
                                        color: Theme.dim; font.family: Theme.mono; font.pixelSize: 10
                                        elide: Text.ElideMiddle
                                        HoverHandler { cursorShape: Qt.PointingHandCursor }
                                        TapHandler { onTapped: DeviceActions.openLocation(fr.modelData.path) }
                                    }
                                    Text {
                                        Layout.maximumWidth: 180
                                        text: fr.modelData.trust === "signed" ? (fr.modelData.signer || "signed") : (fr.modelData.trust || "checking")
                                        color: view.trustColor(fr.modelData.trust)
                                        font.family: Theme.font; font.pixelSize: 10
                                        elide: Text.ElideRight
                                    }
                                }
                            }
                        }

                        // Resources.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: view.tab === "resources"
                            spacing: 4
                            Text {
                                visible: (view.d.resources || []).length === 0
                                text: view.d.resError || "no resources assigned"
                                color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                            }
                            Repeater {
                                model: view.d.resources || []
                                delegate: Kv {
                                    required property var modelData
                                    k: modelData.kind + (modelData.boot ? " (boot)" : "")
                                    v: modelData.text
                                    tint: Theme.text
                                }
                            }
                        }

                        // Every property the configuration manager holds for it.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: view.tab === "properties"
                            spacing: 4
                            Rectangle {
                                Layout.fillWidth: true; Layout.preferredHeight: 26
                                radius: 13; color: Theme.surface2; border.color: pf.activeFocus ? view.hue : Theme.line
                                TextInput {
                                    id: pf
                                    anchors.fill: parent; anchors.leftMargin: 12; anchors.rightMargin: 12
                                    verticalAlignment: TextInput.AlignVCenter
                                    color: Theme.text; font.family: Theme.font; font.pixelSize: 12
                                    selectByMouse: true
                                    onTextChanged: view.propFilter = text.toLowerCase()
                                }
                                Text {
                                    visible: pf.text === "" && !pf.activeFocus
                                    anchors.verticalCenter: parent.verticalCenter; x: 12
                                    text: "filter properties"; color: Theme.faint; font.family: Theme.font; font.pixelSize: 12
                                }
                            }
                            Repeater {
                                model: (view.d.properties || []).filter(p => view.propFilter === ""
                                           || p.name.toLowerCase().indexOf(view.propFilter) >= 0
                                           || p.value.toLowerCase().indexOf(view.propFilter) >= 0)
                                delegate: ColumnLayout {
                                    id: pr
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 1
                                    Text {
                                        Layout.fillWidth: true
                                        text: pr.modelData.category + "  ·  " + pr.modelData.name
                                        color: Theme.faint; font.family: Theme.mono; font.pixelSize: 10
                                        elide: Text.ElideRight
                                    }
                                    TextEdit {
                                        Layout.fillWidth: true
                                        Layout.bottomMargin: 4
                                        text: pr.modelData.value
                                        readOnly: true; selectByMouse: true
                                        wrapMode: TextEdit.WrapAnywhere
                                        color: Theme.text
                                        selectionColor: Qt.rgba(view.hue.r, view.hue.g, view.hue.b, 0.4)
                                        font.family: Theme.mono; font.pixelSize: 11
                                    }
                                }
                            }
                        }
                        Item { Layout.preferredHeight: 8 }
                    }
                }

                // Third-party driver packages, with what still uses each one.
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 16
                    visible: view.storeOpen
                    spacing: 8
                    RowLayout {
                        Layout.fillWidth: true
                        Text { text: "driver store"; color: Theme.text; font.family: Theme.font; font.pixelSize: 18 }
                        Text {
                            Layout.fillWidth: true
                            text: DeviceModel.storeLoading ? "reading…" : DeviceModel.store.length + " third-party packages"
                            color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                        }
                        Pill { label: "close"; onClicked: view.storeOpen = false }
                    }
                    ListView {
                        SmoothWheel { flick: storeList }
                        id: storeList
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        model: DeviceModel.store
                        spacing: 4
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {
                            policy: ScrollBar.AsNeeded
                            contentItem: Rectangle { implicitWidth: 4; radius: 2; color: Theme.faint }
                        }
                        delegate: Rectangle {
                            id: pk
                            required property var modelData
                            readonly property bool pkBusy: DeviceActions.busy.indexOf(modelData.inf) >= 0
                            width: storeList.width - 8
                            height: pcol.implicitHeight + 14
                            radius: 4
                            color: pkHover.hovered ? "#101010" : "transparent"
                            border.color: Theme.line
                            opacity: pkBusy ? 0.5 : 1
                            HoverHandler { id: pkHover }
                            ColumnLayout {
                                id: pcol
                                anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                                anchors.margins: 7
                                spacing: 2
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text { text: pk.modelData.inf; color: Theme.text; font.family: Theme.mono; font.pixelSize: 12 }
                                    Text {
                                        Layout.fillWidth: true
                                        text: pk.modelData.original + "  ·  " + pk.modelData.provider
                                        color: Theme.dim; font.family: Theme.font; font.pixelSize: 12
                                        elide: Text.ElideRight
                                    }
                                    Pill {
                                        label: pk.modelData.inUse > 0 ? "remove…" : "remove"
                                        danger: true
                                        enabledPill: !pk.pkBusy
                                        onClicked: confirm.ask("remove package", pk.modelData.inf, pk.modelData)
                                    }
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: (pk.modelData.cls || "no class") + "  ·  " + pk.modelData.version + "  ·  " + pk.modelData.date
                                          + "  ·  " + (pk.modelData.inUse > 0 ? "in use by " + pk.modelData.inUse
                                                       : pk.modelData.used > 0 ? "only by disconnected devices" : "unused")
                                    color: pk.modelData.used === 0 ? view.warn : Theme.faint
                                    font.family: Theme.font; font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: "catalog " + (pk.modelData.trust === "signed" ? "signed by " + pk.modelData.signer
                                                        : pk.modelData.trust || (pk.modelData.catalog ? "checking" : "not found"))
                                    color: view.trustColor(pk.modelData.trust)
                                    font.family: Theme.font; font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    visible: pk.modelData.used > 0
                                    Repeater {
                                        model: (pk.modelData.users || []).slice(0, 6)
                                        delegate: Text {
                                            required property var modelData
                                            text: modelData.name
                                            color: modelData.present ? view.hue : Theme.faint
                                            font.family: Theme.font; font.pixelSize: 11
                                            rightPadding: 8
                                            HoverHandler { cursorShape: Qt.PointingHandCursor }
                                            TapHandler { onTapped: view.focusDevice(parent.modelData.id) }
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

    // One confirm for everything that changes a device or the store. Uninstall
    // offers to take the package with it; removing a package still in use asks
    // whether to force it.
    Rectangle {
        id: confirm
        property string action: ""
        property string target: ""
        property var info: ({})
        property bool extra: false
        function ask(a, t, i) { action = a; target = t; info = i || {}; extra = false; visible = true }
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
            spacing: 14
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                color: Theme.text; font.family: Theme.font; font.pixelSize: 14
                text: {
                    const n = confirm.info.name || confirm.target
                    if (confirm.action === "disable") return "disable " + n + "? it stops working until enabled again."
                    if (confirm.action === "rollback") return "roll " + n + " back to its previous driver?"
                    if (confirm.action === "remove package") {
                        const u = confirm.info.inUse || 0
                        return "remove " + confirm.target + " (" + (confirm.info.original || "") + ") from the driver store?"
                               + (u > 0 ? " " + u + " connected device" + (u === 1 ? " uses" : "s use") + " it." : "")
                    }
                    return "uninstall " + n + "? windows removes the device node; a scan or replug brings it back."
                }
            }
            Row {
                spacing: 8
                visible: (confirm.action === "uninstall" && confirm.info.oem === true)
                         || (confirm.action === "remove package" && (confirm.info.inUse || 0) > 0)
                Rectangle {
                    width: 16; height: 16; radius: 3
                    anchors.verticalCenter: parent.verticalCenter
                    color: confirm.extra ? Theme.accent : "transparent"
                    border.color: confirm.extra ? Theme.accent : Theme.dim
                    Text { anchors.centerIn: parent; visible: confirm.extra; text: "✓"; color: "#ffffff"; font.pixelSize: 11 }
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: confirm.action === "uninstall" ? "also delete its driver package (" + (confirm.info.inf || "") + ")"
                                                         : "force it; those devices lose their driver"
                    color: Theme.text; font.family: Theme.font; font.pixelSize: 12
                }
                TapHandler { onTapped: confirm.extra = !confirm.extra }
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
                    width: 130; height: 32; radius: 16
                    color: Theme.accent
                    Text {
                        anchors.centerIn: parent
                        text: confirm.action === "remove package" ? "remove it" : confirm.action === "rollback" ? "roll back" : confirm.action
                        color: "#ffffff"; font.family: Theme.font; font.pixelSize: 13
                    }
                    TapHandler {
                        onTapped: {
                            if (confirm.action === "disable") DeviceActions.setEnabled(confirm.target, false)
                            else if (confirm.action === "rollback") DeviceActions.rollback(confirm.target)
                            else if (confirm.action === "uninstall") DeviceActions.uninstall(confirm.target, confirm.extra)
                            else if (confirm.action === "remove package") DeviceActions.removePackage(confirm.target, confirm.extra)
                            confirm.visible = false
                        }
                    }
                }
            }
        }
    }

    Toast { id: toast }
}
