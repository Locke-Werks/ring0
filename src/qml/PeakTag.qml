import QtQuick

// Labels a Sparkline's highest visible sample and rides it as the trace scrolls.
// Place as a sibling of the Sparkline: positions are mapped through its x/y.
// Sits above the point unless that clips the top. When `other` is a second tag on
// the same plot, this one yields: it is placed against other's final rectangle,
// not its anchor point, so two near-equal peaks never print on top of each other.
Text {
    id: tag
    required property var source
    property var other: null                 // a second tag on the same plot, to dodge
    property bool show: true
    property var fmt: (v) => v.toFixed(0) + "%"

    readonly property real py: source.peakY
    readonly property real x0: source.x + Math.max(0, Math.min(source.width - width, source.peakX - width / 2))
    readonly property real plotTop: source.y
    readonly property real plotBottom: source.y + source.height
    readonly property real natY: Math.min(plotBottom - height,
        py - height - 3 < 0 ? plotTop + py + 3 : plotTop + py - height - 3)

    readonly property bool clash: other !== null && other.visible
        && x0 < other.x + other.width + 2 && other.x < x0 + width + 2
        && natY < other.y + other.height + 1 && other.y < natY + height + 1
    // Stack on whichever side of the other tag is nearer the natural spot and fits.
    readonly property real underY: clash ? other.y + other.height + 1 : 0
    readonly property real overY: clash ? other.y - height - 1 : 0
    readonly property bool preferUnder: other !== null && natY >= other.y

    visible: show && source.visible && source.peakVisible
    text: fmt(source.peakValue)
    color: source.color
    font.family: Theme.mono
    font.pixelSize: 10
    x: x0
    y: !clash ? natY
        : (preferUnder ? (underY + height <= plotBottom ? underY : overY)
                       : (overY >= plotTop ? overY : underY))
}
