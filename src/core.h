#pragma once
#include <QJsonObject>
#include <QString>

class QAction;
class QMenu;

namespace magicplug {
void log(const QString &msg);
void dumpNow(const QString &reason);
QString baseDir(); // ~/Library/Application Support/magicplug

// UI integration (poc.cpp): installs menu + window tracking once MagicQ's UI exists,
// then starts the plugin server.
void installPoc();
QMenu *pluginMenu();     // the "magicplug" menu (nullptr until installed)
QAction *pluginItemAnchor(); // plugin menu items are inserted before this separator

// Plugin server (server.cpp): Unix socket + JSON lines, see docs/PROTOCOL.md.
namespace server {
void start();
QString socketPath();
// Broadcast an event to every plugin subscribed to `name`.
void emitEvent(const QString &name, const QJsonObject &data);
}

// Plugin manager (plugins.cpp): runs <baseDir>/plugins/<name>/manifest.json executables.
namespace plugins {
void start();
}
}
