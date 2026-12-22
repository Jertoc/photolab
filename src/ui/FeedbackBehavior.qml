import QtQuick

// The motion of a fill's colour as the pointer hovers over or presses a control (issue #255).
Behavior {
    enabled: theme.motion.feedback > 0
    ColorAnimation { duration: theme.motion.feedback }
}
