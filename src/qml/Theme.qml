// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// Carried over from the Direct2D build: black canvas, crimson accent,
// lowercase type, one hue per view.
QtObject {
    readonly property color canvas:   "#000000"
    readonly property color surface:  "#0e0e0e"
    readonly property color surface2: "#161616"
    readonly property color line:     "#262626"
    readonly property color text:     "#ececec"
    readonly property color dim:      "#8a8a8a"
    readonly property color faint:    "#4a4a4a"
    readonly property color accent:   "#d6262a"

    readonly property var views: [
        { key: "processes", hue: "#d6262a" },
        { key: "cpu",       hue: "#e8453c" },
        { key: "memory",    hue: "#b36bff" },
        { key: "disk",      hue: "#3fb27f" },
        { key: "network",   hue: "#3a9be8" },
        { key: "gpu",       hue: "#f0a030" },
        { key: "forensic",  hue: "#9a9a9a" },
        { key: "inference", hue: "#e05ab0" },
        { key: "services",  hue: "#94e2d5" },
        { key: "events",    hue: "#f9e2af" },
        { key: "tasks",     hue: "#89b4fa" },
        { key: "devices",   hue: "#eba0ac" },
        { key: "disks",     hue: "#fab387" },
        { key: "power",     hue: "#a6e3a1" }
    ]

    readonly property string font: "Segoe UI Variable Text"
    readonly property string mono: "Cascadia Mono"
    readonly property int railWidth: 184
    readonly property int radius: 6

    // Units keep their real case even in the lowercase UI: "mb" would read as
    // millibits, and the bits/bytes distinction is exactly what a speed test
    // comparison turns on.
    function bytes(v) {
        const u = ["B", "KB", "MB", "GB", "TB"];
        let i = 0;
        while (v >= 1024 && i < u.length - 1) { v /= 1024; ++i; }
        return (i === 0 ? v.toFixed(0) : v.toFixed(v < 10 ? 2 : 1)) + " " + u[i];
    }
    function rate(v) { return bytes(v) + "/s"; }
    // Network traffic in bits per second, decimal, the way links and speed tests are quoted.
    function bitrate(bytesPerSec) {
        let v = bytesPerSec * 8;
        const u = ["bps", "Kbps", "Mbps", "Gbps", "Tbps"];
        let i = 0;
        while (v >= 1000 && i < u.length - 1) { v /= 1000; ++i; }
        return (i === 0 ? v.toFixed(0) : v.toFixed(v < 10 ? 2 : 1)) + " " + u[i];
    }
}
