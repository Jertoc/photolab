import QtQuick

// Fades in a panel or a section's rows as they show (issue #255). They have their place and take input
// from the start; only how they look moves, so the photo beside them is laid out once.
NumberAnimation {
    property: "opacity"
    from: 0
    to: 1
    duration: theme.motion.reveal
    easing.type: Easing.OutCubic
    function play() {
        if (duration > 0)
            restart()
    }
}
