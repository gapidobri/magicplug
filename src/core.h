#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <sys/types.h>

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
QAction *managerAnchor();    // Plugins ▸ / Stop All / Open Plugin Manager are inserted before this
QAction *menuStatusItem();   // the menu's first, disabled line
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
// Send an event only to the connections of plugin `id` that subscribed to `name`.
void emitEventTo(const QString &id, const QString &name, const QJsonObject &data);
int apiVersion();
}

// Plugin manager (plugins.cpp): runs <baseDir>/plugins/<id>/manifest.json executables.
namespace plugins {
void start();
QJsonArray list();                                                   // see plugins.list in docs/PROTOCOL.md
bool control(const QString &id, const QString &action, QString *err); // start | stop | restart
void reload();                                                       // stop all, re-scan the folder, start enabled
void stopAll();
bool refresh(const QString &id, QString *err); // re-read one plugin folder: (re)start, or forget it if gone
bool safeMode();

// Who is connecting: a plugin we launched (the peer process or one of its ancestors is that
// plugin's process) or an outside tool run by the user (mqctl, selftest, the Manager).
struct Identity {
    QString id;         // plugin id, empty for outside tools
    QSet<QString> perms; // granted permissions (plugins only)
};
Identity identify(pid_t peer);
QStringList knownPermissions();

// Settings: manifest "settings" schema + <baseDir>/settings/<id>.json.
bool exists(const QString &id);
QJsonObject settings(const QString &id);                                        // current values (defaults filled in)
QJsonArray settingsSchema(const QString &id);
bool setSettings(const QString &id, const QJsonObject &values, QString *err); // validates, merges, saves
}

// Crash marker (crash.cpp).
namespace crash {
void install();
void begin(const QString &plugin, const QString &method); // a plugin request starts
void end();
QJsonObject takeLast(); // {plugin, method, time} of the crash marker, moved aside; {} if none
}
}
