import QtQuick

// A menu or an open list fading in (issue #255). It closes at once, so what is under it waits for nothing.
Transition {
    NumberAnimation {
        property: "opacity"
        from: 0
        to: 1
        duration: theme.motion.reveal
        easing.type: Easing.OutCubic
    }
}
