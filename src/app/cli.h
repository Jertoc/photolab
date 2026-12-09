#pragma once

#include <QStringList>

bool isCommand(const QString &arg);
int runCommand(QStringList args);
