#pragma once

#include <QStringList>

bool isCommand(const QString &arg);
bool isCommandLine(const QStringList &args);
// The command args run, after any global flags; empty if they start the GUI.
QString commandName(const QStringList &args);
int runCommand(QStringList args);
