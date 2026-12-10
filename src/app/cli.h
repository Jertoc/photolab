#pragma once

#include <QStringList>

bool isCommand(const QString &arg);
bool isCommandLine(const QStringList &args);
int runCommand(QStringList args);
