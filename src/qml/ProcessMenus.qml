// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// Any view that lists a process opens the shared context menu through here, so
// end, suspend and the rest behave the same wherever a process appears. Main
// hosts the one ProcessMenu that answers.
// info: { pid, name, path?, cmd?, suspended? }. Unknown fields may be left out.
QtObject {
    signal requested(var info)
    signal endRequested(int pid, string name)
    function open(info) { requested(info) }
    function askEnd(pid, name) { endRequested(pid, name || "") }
}
