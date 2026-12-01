import QtQuick

// Labels a Sparkline's highest visible sample and rides it as the trace scrolls.
// Place as a sibling of the Sparkline: positions are mapped through its x/y.
// Sits above the point unless that clips the top or collides with `other`'s tag.
Text {
    id: tag
    required property var source
    property var other: null                 // a second tag on the same plot, to dodge
    property var fmt: (v) => v.toFixed(0) + "%"

    readonly property bool clash: other !== null && other.visible
        && Math.abs(other.x - x0) < width && Math.abs(other.py - py) < height + 4
    readonly property real py: source.peakY
    readonly property real x0: source.x + Math.max(0, Math.min(source.width - width, source.peakX - width / 2))
    readonly property bool below: py - height - 3 < 0 || clash

    visible: source.visible && source.peakVisible
    text: fmt(source.peakValue)
    color: source.color
    font.family: Theme.mono
    font.pixelSize: 10
    x: x0
    y: source.y + Math.min(source.height - height, below ? py + 3 : py - height - 3)
}
