#pragma once
#include <QJsonArray>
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
void requestQuit();          // quit MagicQ normally and confirm its "quit?" dialog
void repaintPanel();         // ask MagicQ's main window to redraw (after state changes it doesn't notice)
// Grab MagicQ's main window to <baseDir>/screenshots/<time>.png; returns the path, or empty + *err.
QString takeScreenshot(QString *err);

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
QJsonArray list();                                                   // [{name, version, status, running, enabled}]
bool control(const QString &name, const QString &action, QString *err); // start | stop | restart
void reload();                                                       // stop all, re-scan the folder, start enabled
}
}
