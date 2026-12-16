// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import QtQuick.Window
import Ring0

Window {
    id: win
    // Open at most 85% of the work area so the first view is never clipped.
    width: Math.min(1440, Screen.desktopAvailableWidth * 0.85)
    height: Math.min(900, Screen.desktopAvailableHeight * 0.85)
    minimumWidth: 900
    minimumHeight: 560
    visible: true
    color: Theme.canvas
    title: "ring0"

    property int view: 0
    property string filterText: ""
    property int filterScope: 0   // 0 all, 1 user, 2 system
    function inspectPid(p) { forensic.inspect(p, {}); view = 6 }
    // Cross-view jumps used by the services, events and tasks views and the process menu.
    function showService(name) { services.focusService(name); view = 8 }
    function showEvents(filter) { events.applyFilter(filter); view = 9 }
    function showTask(path) { tasks.focusTask(path); view = 10 }

    Shortcut { sequence: "Ctrl+F"; onActivated: filter.focusInput() }
    Repeater {
        model: 9
        delegate: Item {
            required property int index
            Shortcut { sequence: "Ctrl+" + (index + 1); onActivated: win.view = index }
        }
    }

    TitleBar {
        id: titleBar
        anchors.left: parent.left
        anchors.right: parent.right
        viewName: Theme.views[win.view].key
        hue: Theme.views[win.view].hue
    }

    RowLayout {
        anchors.top: titleBar.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        spacing: 0

        Rail {
            Layout.fillHeight: true
            // Compact below ~1100 px: labels only, no readouts or sparklines.
            compact: win.width < 1100
            Layout.preferredWidth: compact ? 120 : Theme.railWidth
            Behavior on Layout.preferredWidth { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
            current: win.view
            onSelected: (i) => win.view = i
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            FilterBar {
                id: filter
                Layout.fillWidth: true
                // Only the process list filters; elsewhere the bar would be dead space.
                Layout.preferredHeight: win.view === 0 ? 56 : 0
                Behavior on Layout.preferredHeight { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
                opacity: win.view === 0 ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 160 } }
                clip: true
                visible: Layout.preferredHeight > 0.5
                hue: Theme.views[win.view].hue
                onTextEdited: (t) => win.filterText = t
                onScopePicked: (s) => win.filterScope = s
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: win.view

                ProcessesView {
                    filterText: win.filterText
                    filterScope: win.filterScope
                    onInspect: (pid, info) => { forensic.inspect(pid, info); win.view = 6 }
                }
                CpuView {}
                MemoryView {}
                DiskView {}
                NetworkView {}
                GpuView {}
                ForensicView { id: forensic }
                InferenceView {}
                ServicesView { id: services }
                EventsView { id: events }
                TasksView { id: tasks }
                DevicesView { onShowService: name => win.showService(name) }
                DisksView {}
                PowerView {}
            }

            Scrubber {
                Layout.fillWidth: true
                Layout.preferredHeight: 64
                hue: Theme.views[win.view].hue
            }
        }
    }

    ProcessMenu {
        anchors.fill: parent
        hue: Theme.views[win.view].hue
        onInspect: (pid, info) => { forensic.inspect(pid, info); win.view = 6 }
        onShowService: name => win.showService(name)
    }

    Toast { id: toast }
    Connections {
        target: ProcessActions
        function onFailed(action, pid, message) { toast.show(action + (pid > 0 ? " " + pid : "") + " failed: " + message, true) }
        function onSucceeded(action, pid) { if (action !== "open location") toast.show(action + (pid > 0 ? " " + pid : ""), false) }
    }
    // Service actions fired from the process menu need a toast outside the services view.
    Connections {
        target: ServiceActions
        enabled: win.view !== 8
        function onFailed(action, name, message) { toast.show(action + " " + name + " failed: " + message, true) }
    }
    Connections {
        target: CoreControl
        function onFailed(message) { toast.show("evacuate failed: " + message, true) }
    }
    Connections {
        target: PowerCap
        function onFailed(message) { toast.show("power cap failed: " + message, true) }
    }
}
