#pragma once
#include <QString>

namespace magicplug {
// Write a full QObject/QWidget/QWindow tree of the running app to `path`.
// Must be called on the GUI thread.
bool dumpObjectTree(const QString &path);
}
