// Plugin manager: discovers plugins in <baseDir>/plugins/<id>/manifest.json, runs each as a
// child process connected to the plugin server, restarts crashed plugins with backoff,
// and stops them when MagicQ quits. Plugins → "Plugins" submenu of the magicplug menu.
//
// manifest.json (see docs/PLUGINS.md):
//   { "id": "apcmini", "name": "APC mini mk2", "version": "0.2.0", "author": "…", "description": "…",
//     "exec": "apcmini", "args": [], "api": 1, "magicq": "1.9.9.1",
//     "permissions": ["playback.control", "exec.control", "midi"],
//     "settings": [{"key": "grid", "type": "number", "label": "…", "default": 1, "min": 1, "max": 100}] }
// "exec" must resolve to a file inside the plugin's directory. A file named ".disabled"
// in the plugin directory disables it; its text is the reason shown to the user.
#include "core.h"

#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>

#include <CoreGraphics/CoreGraphics.h>
#include <sys/sysctl.h>

namespace magicplug::plugins {
namespace {

constexpr int kMaxFastFailures = 10;
constexpr qint64 kHealthyRunMs = 60'000; // a run this long resets the backoff

// Enforced by the server per method (server.cpp kMethodPermission); the rest are declared only.
const QStringList kEnforced = {QStringLiteral("show.read"), QStringLiteral("playback.control"), QStringLiteral("exec.control"),
                               QStringLiteral("programmer"), QStringLiteral("cue.edit"), QStringLiteral("remote.command"),
                               QStringLiteral("ui"), QStringLiteral("app"), QStringLiteral("timecode")};
const QStringList kDeclared = {QStringLiteral("midi"), QStringLiteral("audio"), QStringLiteral("network"), QStringLiteral("files")};

struct Plugin {
    QString id, name, version, author, description, dir, exec, magicq;
    QStringList args, permissions, problems; // problems: manifest warnings shown in plugins.list
    QJsonArray settings;                     // schema
    int api = 1;
    bool manifestEnabled = true;
    QPointer<QProcess> proc;
    qint64 pid = 0;
    QTimer *restartTimer = nullptr;
    int failures = 0;
    qint64 startedAt = 0;
    bool stopping = false; // stop requested by us — don't restart
    QString lastExit;      // human-readable last exit reason
    QJsonObject lastSettings;
};

QList<Plugin *> g_plugins;
QPointer<QMenu> g_menu;
bool g_quitting = false;
bool g_safe = false;
QFileSystemWatcher *g_watcher = nullptr;

QString pluginsDir() { return baseDir() + QStringLiteral("/plugins"); }
QString settingsDir() { return baseDir() + QStringLiteral("/settings"); }
QString settingsPath(const QString &id) { return settingsDir() + QLatin1Char('/') + id + QStringLiteral(".json"); }
QString logDir() { return QDir::homePath() + QStringLiteral("/Library/Logs/magicplug/plugins"); }
QString logPath(const Plugin *m) { return logDir() + QLatin1Char('/') + m->id + QStringLiteral(".log"); }
QString markerPath(const Plugin *m) { return m->dir + QStringLiteral("/.disabled"); }
bool disabledByUser(const Plugin *m) { return QFileInfo::exists(markerPath(m)); }
bool compatible(const Plugin *m) { return m->api <= server::apiVersion(); }
bool enabled(const Plugin *m) { return m->manifestEnabled && !disabledByUser(m); }
bool running(const Plugin *m) { return m->proc && m->proc->state() != QProcess::NotRunning; }

QString disabledReason(const Plugin *m)
{
    QFile f(markerPath(m));
    if (!f.open(QIODevice::ReadOnly)) return m->manifestEnabled ? QString() : QStringLiteral("disabled in manifest.json");
    const QString r = QString::fromUtf8(f.read(500)).trimmed();
    return r.isEmpty() ? QStringLiteral("disabled") : r;
}

void setDisabled(Plugin *m, const QString &reason)
{
    QFile f(markerPath(m));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(reason.toUtf8() + '\n');
    else log(QStringLiteral("plugins: cannot write %1").arg(f.fileName()));
}

void updateStatusLine();
void changed()
{
    server::emitEvent(QStringLiteral("plugins.changed"), QJsonObject{});
    updateStatusLine();
}

void appendLog(const Plugin *m, const QString &line)
{
    QDir().mkpath(logDir());
    QFile f(logPath(m));
    if (f.open(QIODevice::Append | QIODevice::Text))
        f.write(QStringLiteral("---- %1 %2\n").arg(QDateTime::currentDateTime().toString(Qt::ISODate), line).toUtf8());
}

void launch(Plugin *m);

void scheduleRestart(Plugin *m)
{
    if (++m->failures > kMaxFastFailures) {
        m->lastExit += QStringLiteral(" — gave up after %1 failures").arg(kMaxFastFailures);
        log(QStringLiteral("plugins: %1 keeps failing, not restarting").arg(m->id));
        return;
    }
    const int delay = qMin(60'000, 1000 << qMin(m->failures - 1, 6)); // 1s,2s,4s…60s
    log(QStringLiteral("plugins: restarting %1 in %2 s").arg(m->id).arg(delay / 1000));
    m->restartTimer->start(delay);
}

void launch(Plugin *m)
{
    if (running(m) || g_quitting || !compatible(m)) return;
    m->stopping = false;
    auto p = new QProcess(QCoreApplication::instance());
    m->proc = p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("DYLD_INSERT_LIBRARIES"));
    env.insert(QStringLiteral("MAGICPLUG_SOCKET"), server::socketPath());
    env.insert(QStringLiteral("MAGICPLUG_PLUGIN"), m->id);
    env.insert(QStringLiteral("MAGICPLUG_PLUGIN_DIR"), m->dir);
    p->setProcessEnvironment(env);
    p->setWorkingDirectory(m->dir);
    p->setProcessChannelMode(QProcess::MergedChannels);
    QDir().mkpath(logDir());
    p->setStandardOutputFile(logPath(m), QIODevice::Append);
    appendLog(m, QStringLiteral("starting %1 %2").arg(m->exec, m->args.join(QLatin1Char(' '))));

    QObject::connect(p, &QProcess::started, p, [m, p] { m->pid = p->processId(); });
    QObject::connect(p, &QProcess::finished, p, [m, p](int code, QProcess::ExitStatus st) {
        const bool crashed = st == QProcess::CrashExit;
        const qint64 ran = QDateTime::currentMSecsSinceEpoch() - m->startedAt;
        // SIGTERM from stop() ends plugins that don't handle it with a "crash" exit status.
        m->lastExit = m->stopping ? QStringLiteral("stopped")
                      : crashed   ? QStringLiteral("crashed")
                                  : QStringLiteral("exited with code %1").arg(code);
        m->pid = 0;
        appendLog(m, m->lastExit);
        log(QStringLiteral("plugins: %1 %2 after %3 s").arg(m->id, m->lastExit).arg(ran / 1000));
        p->deleteLater();
        if (ran > kHealthyRunMs) m->failures = 0;
        if (!m->stopping && !g_quitting && (crashed || code != 0)) scheduleRestart(m);
        changed();
    });
    QObject::connect(p, &QProcess::errorOccurred, p, [m, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        m->lastExit = QStringLiteral("failed to start: ") + p->errorString();
        m->pid = 0;
        appendLog(m, m->lastExit);
        log(QStringLiteral("plugins: %1 %2").arg(m->id, m->lastExit));
        p->deleteLater();
        if (!m->stopping && !g_quitting) scheduleRestart(m);
        changed();
    });

    m->startedAt = QDateTime::currentMSecsSinceEpoch();
    p->start(m->exec, m->args);
    if (p->state() != QProcess::NotRunning) m->pid = p->processId();
    log(QStringLiteral("plugins: started %1 %2").arg(m->id, m->version));
    changed();
}

void stop(Plugin *m, int graceMs = 2000)
{
    m->restartTimer->stop();
    if (!running(m)) return;
    m->stopping = true;
    m->proc->terminate(); // SIGTERM
    if (!m->proc->waitForFinished(graceMs)) m->proc->kill();
}

bool validId(const QString &id)
{
    static const QRegularExpression re(QStringLiteral("^[a-z0-9][a-z0-9._-]{0,63}$"));
    return re.match(id).hasMatch();
}

Plugin *loadManifest(const QString &dir, QString *err)
{
    QFile f(dir + QStringLiteral("/manifest.json"));
    if (!f.open(QIODevice::ReadOnly)) { *err = QStringLiteral("no manifest.json"); return nullptr; }
    QJsonParseError pe{};
    const QJsonObject o = QJsonDocument::fromJson(f.readAll(), &pe).object();
    if (pe.error != QJsonParseError::NoError) { *err = QStringLiteral("manifest.json: ") + pe.errorString(); return nullptr; }

    auto m = new Plugin;
    m->dir = QFileInfo(dir).canonicalFilePath();
    const QString folder = QFileInfo(dir).fileName();
    m->id = o.value(QStringLiteral("id")).toString(o.value(QStringLiteral("name")).toString(folder));
    if (!validId(m->id)) {
        *err = QStringLiteral("\"id\" must be 1-64 characters a-z 0-9 . _ - (got \"%1\")").arg(m->id);
        delete m;
        return nullptr;
    }
    if (m->id != folder) m->problems << QStringLiteral("folder name \"%1\" differs from id \"%2\"").arg(folder, m->id);
    m->name = o.value(QStringLiteral("name")).toString(m->id);
    m->version = o.value(QStringLiteral("version")).toString();
    m->author = o.value(QStringLiteral("author")).toString();
    m->description = o.value(QStringLiteral("description")).toString();
    m->magicq = o.value(QStringLiteral("magicq")).toString();
    m->api = o.value(QStringLiteral("api")).toInt(1);
    m->manifestEnabled = o.value(QStringLiteral("enabled")).toBool(true);
    for (const QJsonValue &a : o.value(QStringLiteral("args")).toArray()) m->args << a.toString();
    m->permissions << QStringLiteral("show.read"); // every plugin may read
    for (const QJsonValue &v : o.value(QStringLiteral("permissions")).toArray()) {
        const QString perm = v.toString();
        if (!kEnforced.contains(perm) && !kDeclared.contains(perm)) m->problems << QStringLiteral("unknown permission \"%1\"").arg(perm);
        else if (!m->permissions.contains(perm)) m->permissions << perm;
    }
    QSet<QString> keys;
    for (const QJsonValue &v : o.value(QStringLiteral("settings")).toArray()) {
        const QJsonObject s = v.toObject();
        const QString key = s.value(QStringLiteral("key")).toString();
        if (key.isEmpty() || keys.contains(key)) { m->problems << QStringLiteral("setting without a unique \"key\""); continue; }
        keys.insert(key);
        m->settings << s;
    }
    if (!compatible(m)) m->problems << QStringLiteral("needs plugin API %1 (this magicplug has %2)").arg(m->api).arg(server::apiVersion());

    // exec must be an executable file inside the plugin directory (no ../ escapes, no PATH lookup).
    const QString exec = QFileInfo(m->dir + QLatin1Char('/') + o.value(QStringLiteral("exec")).toString()).canonicalFilePath();
    if (exec.isEmpty() || !exec.startsWith(m->dir + QLatin1Char('/')) || !QFileInfo(exec).isExecutable()) {
        *err = QStringLiteral("\"exec\" must be an executable file inside the plugin folder");
        delete m;
        return nullptr;
    }
    m->exec = exec;
    m->restartTimer = new QTimer(QCoreApplication::instance());
    m->restartTimer->setSingleShot(true);
    QObject::connect(m->restartTimer, &QTimer::timeout, m->restartTimer, [m] { launch(m); });
    return m;
}

Plugin *find(const QString &id)
{
    for (Plugin *m : std::as_const(g_plugins))
        if (m->id == id) return m;
    return nullptr;
}

void unloadAll()
{
    for (Plugin *m : std::as_const(g_plugins)) {
        stop(m);
        m->restartTimer->deleteLater();
        delete m;
    }
    g_plugins.clear();
}

void watchSettings();

// Updates the Manager staged for "next MagicQ start": plugins/.update-<id> replaces plugins/<id>,
// which is kept as plugins/<id>.prev (rollback).
void applyStagedUpdates()
{
    const auto staged = QDir(pluginsDir()).entryInfoList({QStringLiteral(".update-*")}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const QFileInfo &d : staged) {
        const QString id = d.fileName().mid(8);
        if (!validId(id)) continue;
        const QString cur = pluginsDir() + QLatin1Char('/') + id, prev = cur + QStringLiteral(".prev");
        if (QFileInfo::exists(cur)) {
            QDir(prev).removeRecursively();
            if (!QDir().rename(cur, prev)) { log(QStringLiteral("plugins: cannot move %1 aside, update not applied").arg(id)); continue; }
        }
        if (QDir().rename(d.absoluteFilePath(), cur)) log(QStringLiteral("plugins: applied staged update of %1").arg(id));
        else log(QStringLiteral("plugins: cannot apply staged update of %1").arg(id));
    }
}

void scan()
{
    QDir().mkpath(pluginsDir());
    applyStagedUpdates();
    const auto dirs = QDir(pluginsDir()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &d : dirs) {
        if (d.fileName().endsWith(QLatin1String(".prev")) || d.fileName().startsWith(QLatin1Char('.'))) continue; // Manager rollback / staging
        QString err;
        Plugin *m = loadManifest(d.absoluteFilePath(), &err);
        if (!m) { log(QStringLiteral("plugins: skipping %1: %2").arg(d.fileName(), err)); continue; }
        if (find(m->id)) {
            log(QStringLiteral("plugins: skipping %1: id \"%2\" is used twice").arg(d.fileName(), m->id));
            m->restartTimer->deleteLater();
            delete m;
            continue;
        }
        for (const QString &pr : std::as_const(m->problems)) log(QStringLiteral("plugins: %1: %2").arg(m->id, pr));
        m->lastSettings = settings(m->id);
        g_plugins << m;
        if (g_safe) m->lastExit = QStringLiteral("not started (safe start)");
        else if (enabled(m) && compatible(m)) launch(m);
        else log(QStringLiteral("plugins: %1 not started: %2").arg(m->id, enabled(m) ? m->problems.join(QStringLiteral("; ")) : disabledReason(m)));
    }
    log(QStringLiteral("plugins: %1 plugin(s) found in %2%3").arg(g_plugins.size()).arg(pluginsDir(), g_safe ? QStringLiteral(" (safe start: none started)") : QString()));
    watchSettings();
    changed();
}

QString statusText(const Plugin *m)
{
    if (running(m)) return QStringLiteral("running (pid %1)").arg(m->proc->processId());
    if (!enabled(m)) return disabledReason(m);
    if (!compatible(m)) return QStringLiteral("incompatible");
    if (m->restartTimer->isActive()) return QStringLiteral("restarting… (%1)").arg(m->lastExit);
    return m->lastExit.isEmpty() ? QStringLiteral("stopped") : m->lastExit;
}

QString state(const Plugin *m)
{
    if (running(m)) return QStringLiteral("running");
    if (!enabled(m)) return QStringLiteral("disabled");
    if (!compatible(m)) return QStringLiteral("incompatible");
    if (m->restartTimer->isActive()) return QStringLiteral("crashing");
    if (m->failures > kMaxFastFailures) return QStringLiteral("failed");
    return QStringLiteral("stopped");
}

void enable(Plugin *m)
{
    QFile::remove(markerPath(m));
    m->failures = 0;
    launch(m);
    log(QStringLiteral("plugins: enabled %1").arg(m->id));
    changed();
}

void disable(Plugin *m)
{
    setDisabled(m, QStringLiteral("disabled by the user"));
    stop(m);
    log(QStringLiteral("plugins: disabled %1").arg(m->id));
    changed();
}

// Opens the MagicQ Plugin Manager (args: e.g. {"--settings", id}). A running Manager gets the args
// through its single-instance lock and comes to the front.
void openManager(const QStringList &args = {})
{
    QStringList openArgs{QStringLiteral("-n"), QStringLiteral("-b"), QStringLiteral("dev.magicplug.manager")};
    if (!args.isEmpty()) openArgs << QStringLiteral("--args") << args;
    auto p = new QProcess(QCoreApplication::instance());
    QObject::connect(p, &QProcess::finished, p, [p](int code) {
        if (code != 0)
            QMessageBox::information(nullptr, QStringLiteral("magicplug"),
                                     QStringLiteral("The MagicQ Plugin Manager is not installed. It installs, updates and configures plugins."));
        p->deleteLater();
    });
    p->start(QStringLiteral("/usr/bin/open"), openArgs);
}

QString shortStatus(const Plugin *m)
{
    const QString s = state(m);
    if (s == QLatin1String("disabled")) return QStringLiteral("disabled");
    if (s == QLatin1String("crashing")) return QStringLiteral("restarting…");
    if (s == QLatin1String("stopped") && g_safe && m->lastExit.contains(QLatin1String("safe"))) return QStringLiteral("not started");
    return s;
}

void updateStatusLine()
{
    QAction *st = menuStatusItem();
    if (!st) return;
    int run = 0, bad = 0;
    for (const Plugin *m : std::as_const(g_plugins)) {
        if (running(m)) ++run;
        const QString s = state(m);
        if (s == QLatin1String("crashing") || s == QLatin1String("failed") || s == QLatin1String("incompatible")) ++bad;
    }
    QString text;
    if (g_safe && run == 0) text = QStringLiteral("Safe start: plugins not started");
    else if (g_plugins.isEmpty()) text = QStringLiteral("No plugins installed");
    else text = QStringLiteral("%1 of %2 plugins running").arg(run).arg(g_plugins.size());
    if (bad) text += QStringLiteral(" · %1 with problems").arg(bad);
    st->setText((bad ? QStringLiteral("⚠ ") : run ? QStringLiteral("● ") : QStringLiteral("○ ")) + text);
}

void rebuildMenu()
{
    if (!g_menu) return;
    g_menu->clear();
    if (g_plugins.isEmpty()) g_menu->addAction(QStringLiteral("No plugins installed"))->setEnabled(false);
    for (Plugin *m : std::as_const(g_plugins)) {
        QMenu *sub = g_menu->addMenu(QStringLiteral("%1 — %2").arg(m->name, shortStatus(m)));
        // Why it isn't running (e.g. the crash that disabled it), kept short: native menus grow to
        // fit their widest line. The full text is in the Manager and the log.
        QString detail = enabled(m) ? (running(m) ? QString() : statusText(m)) : disabledReason(m);
        if (detail.size() > 48) detail = detail.left(47).trimmed() + QStringLiteral("…");
        if (!detail.isEmpty() && detail != shortStatus(m)) {
            sub->addAction(detail)->setEnabled(false);
            sub->addSeparator();
        }
        if (running(m)) {
            QObject::connect(sub->addAction(QStringLiteral("Restart")), &QAction::triggered, [m] { stop(m); m->failures = 0; launch(m); });
            QObject::connect(sub->addAction(QStringLiteral("Stop")), &QAction::triggered, [m] { stop(m); m->lastExit = QStringLiteral("stopped"); changed(); });
        } else if (enabled(m) && compatible(m)) {
            QObject::connect(sub->addAction(QStringLiteral("Start")), &QAction::triggered, [m] { m->failures = 0; launch(m); });
        }
        if (enabled(m))
            QObject::connect(sub->addAction(QStringLiteral("Disable")), &QAction::triggered, [m] { disable(m); });
        else if (m->manifestEnabled)
            QObject::connect(sub->addAction(QStringLiteral("Enable")), &QAction::triggered, [m] { enable(m); });
        sub->addSeparator();
        if (!m->settings.isEmpty())
            QObject::connect(sub->addAction(QStringLiteral("Settings…")), &QAction::triggered,
                             [id = m->id] { openManager({QStringLiteral("--settings"), id}); });
        QObject::connect(sub->addAction(QStringLiteral("Open Log")), &QAction::triggered,
                         [m] { QDesktopServices::openUrl(QUrl::fromLocalFile(logPath(m))); });
    }
    g_menu->addSeparator();
    QObject::connect(g_menu->addAction(QStringLiteral("Reload Plugins")), &QAction::triggered, [] {
        log(QStringLiteral("plugins: reloading"));
        g_safe = false;
        unloadAll();
        scan();
    });
    QObject::connect(g_menu->addAction(QStringLiteral("Open Plugins Folder")), &QAction::triggered,
                     [] { QDesktopServices::openUrl(QUrl::fromLocalFile(pluginsDir())); });
}

// ---- settings ----

QJsonObject readStored(const QString &id)
{
    QFile f(settingsPath(id));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

// Checks one value against its schema entry; returns the (normalised) value or undefined + *err.
QJsonValue validate(const QJsonObject &s, const QJsonValue &v, QString *err)
{
    const QString type = s.value(QStringLiteral("type")).toString(QStringLiteral("text"));
    const QString key = s.value(QStringLiteral("key")).toString();
    auto bad = [&](const QString &why) { *err = QStringLiteral("%1: %2").arg(key, why); return QJsonValue(QJsonValue::Undefined); };
    if (type == QLatin1String("toggle")) return v.isBool() ? v : bad(QStringLiteral("must be true or false"));
    if (type == QLatin1String("number") || type == QLatin1String("playback") || type == QLatin1String("exec-grid")) {
        if (!v.isDouble()) return bad(QStringLiteral("must be a number"));
        double lo = s.value(QStringLiteral("min")).toDouble(-1e300), hi = s.value(QStringLiteral("max")).toDouble(1e300);
        if (type == QLatin1String("playback")) { lo = qMax(lo, 1.0); hi = qMin(hi, 10.0); }
        if (type == QLatin1String("exec-grid")) { lo = qMax(lo, 1.0); hi = qMin(hi, 100.0); }
        if (type != QLatin1String("number") && v.toDouble() != std::floor(v.toDouble())) return bad(QStringLiteral("must be a whole number"));
        if (v.toDouble() < lo || v.toDouble() > hi) return bad(QStringLiteral("must be %1..%2").arg(lo).arg(hi));
        return v;
    }
    if (type == QLatin1String("choice")) {
        const QJsonArray opts = s.value(QStringLiteral("options")).toArray();
        for (const QJsonValue &o : opts)
            if ((o.isObject() ? o.toObject().value(QStringLiteral("value")) : o) == v) return v;
        return bad(QStringLiteral("not one of the options"));
    }
    // text, file, midi-input, midi-output, audio-input
    if (!v.isString()) return bad(QStringLiteral("must be text"));
    if (v.toString().size() > 4096) return bad(QStringLiteral("too long"));
    return v;
}

void recheckSettings()
{
    for (Plugin *m : std::as_const(g_plugins)) {
        const QJsonObject now = settings(m->id);
        if (now == m->lastSettings) continue;
        m->lastSettings = now;
        log(QStringLiteral("plugins: %1 settings changed").arg(m->id));
        server::emitEventTo(m->id, QStringLiteral("settings.changed"), QJsonObject{{QStringLiteral("values"), now}});
    }
}

// Settings files are written by the Manager (or settings.set); watch the folder and the files.
void watchSettings()
{
    QDir().mkpath(settingsDir());
    if (!g_watcher) {
        g_watcher = new QFileSystemWatcher(QCoreApplication::instance());
        auto debounce = new QTimer(g_watcher);
        debounce->setSingleShot(true);
        debounce->setInterval(100);
        QObject::connect(debounce, &QTimer::timeout, g_watcher, [] { recheckSettings(); watchSettings(); });
        QObject::connect(g_watcher, &QFileSystemWatcher::directoryChanged, debounce, qOverload<>(&QTimer::start));
        QObject::connect(g_watcher, &QFileSystemWatcher::fileChanged, debounce, qOverload<>(&QTimer::start));
    }
    if (!g_watcher->directories().contains(settingsDir())) g_watcher->addPath(settingsDir());
    for (const QFileInfo &fi : QDir(settingsDir()).entryInfoList({QStringLiteral("*.json")}, QDir::Files))
        if (!g_watcher->files().contains(fi.absoluteFilePath())) g_watcher->addPath(fi.absoluteFilePath());
}

bool shiftHeld()
{
    return (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskShift) != 0;
}

pid_t parentOf(pid_t pid)
{
    kinfo_proc info{};
    size_t len = sizeof info;
    int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    if (sysctl(mib, 4, &info, &len, nullptr, 0) != 0 || len == 0) return 0;
    return info.kp_eproc.e_ppid;
}

} // namespace

void start()
{
    crash::install();
    g_safe = qEnvironmentVariableIntValue("MAGICPLUG_SAFE") == 1 || shiftHeld();
    if (g_safe) log(QStringLiteral("plugins: safe start (Shift held or MAGICPLUG_SAFE=1): plugins are not started"));

    // MagicQ died during a plugin request last time: disable that plugin before anything starts.
    const QJsonObject crashed = crash::takeLast();
    const QString crashedId = crashed.value(QStringLiteral("plugin")).toString();
    if (validId(crashedId) && QFileInfo::exists(pluginsDir() + QLatin1Char('/') + crashedId)) {
        const QString when = QDateTime::fromSecsSinceEpoch(crashed.value(QStringLiteral("time")).toInteger()).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        const QString reason = QStringLiteral("disabled: MagicQ crashed while it handled %1 from this plugin (%2)")
                                   .arg(crashed.value(QStringLiteral("method")).toString(), when);
        QFile f(pluginsDir() + QLatin1Char('/') + crashedId + QStringLiteral("/.disabled"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(reason.toUtf8() + '\n');
        log(QStringLiteral("plugins: %1 %2").arg(crashedId, reason));
    }

    if (QMenu *pm = pluginMenu()) {
        g_menu = new QMenu(QStringLiteral("Plugins"), pm);
        pm->insertMenu(managerAnchor(), g_menu);
        auto stopAllAct = new QAction(QStringLiteral("Stop All Plugins"), pm);
        QObject::connect(stopAllAct, &QAction::triggered, [] { stopAll(); });
        pm->insertAction(managerAnchor(), stopAllAct);
        auto managerAct = new QAction(QStringLiteral("Open Plugin Manager…"), pm);
        QObject::connect(managerAct, &QAction::triggered, [] { openManager(); });
        pm->insertAction(managerAnchor(), managerAct);
        // Rebuild on open so statuses are current.
        QObject::connect(g_menu, &QMenu::aboutToShow, g_menu, rebuildMenu);
        QObject::connect(pm, &QMenu::aboutToShow, pm, [stopAllAct] {
            updateStatusLine();
            bool any = false;
            for (const Plugin *m : std::as_const(g_plugins)) any = any || running(m);
            stopAllAct->setEnabled(any);
        });
        rebuildMenu(); // native macOS menus need initial content
    }
    QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, [] {
        g_quitting = true;
        for (Plugin *m : std::as_const(g_plugins)) stop(m, 1000);
    });
    scan();
}

QJsonArray list()
{
    QJsonArray out;
    for (const Plugin *m : std::as_const(g_plugins)) {
        QJsonObject o{{QStringLiteral("id"), m->id}, {QStringLiteral("name"), m->name}, {QStringLiteral("version"), m->version},
                      {QStringLiteral("author"), m->author}, {QStringLiteral("description"), m->description},
                      {QStringLiteral("state"), state(m)}, {QStringLiteral("status"), statusText(m)},
                      {QStringLiteral("running"), running(m)}, {QStringLiteral("enabled"), enabled(m)},
                      {QStringLiteral("permissions"), QJsonArray::fromStringList(m->permissions)},
                      {QStringLiteral("settings"), m->settings}, {QStringLiteral("api"), m->api},
                      {QStringLiteral("dir"), m->dir}, {QStringLiteral("log"), logPath(m)}};
        if (!m->magicq.isEmpty()) o.insert(QStringLiteral("magicq"), m->magicq);
        if (!enabled(m)) o.insert(QStringLiteral("disabledReason"), disabledReason(m));
        if (!m->lastExit.isEmpty()) o.insert(QStringLiteral("lastExit"), m->lastExit);
        if (!m->problems.isEmpty()) o.insert(QStringLiteral("problems"), QJsonArray::fromStringList(m->problems));
        out << o;
    }
    return out;
}

bool control(const QString &id, const QString &action, QString *err)
{
    Plugin *m = find(id);
    if (!m) { *err = QStringLiteral("no plugin with id \"%1\"").arg(id); return false; }
    if (action == QLatin1String("stop")) {
        stop(m);
        m->lastExit = QStringLiteral("stopped");
        changed();
    } else if (action == QLatin1String("start") || action == QLatin1String("restart")) {
        if (!enabled(m)) { *err = QStringLiteral("plugin is disabled"); return false; }
        if (!compatible(m)) { *err = m->problems.join(QStringLiteral("; ")); return false; }
        if (action == QLatin1String("restart")) stop(m);
        else if (running(m)) return true;
        m->failures = 0;
        launch(m);
    } else if (action == QLatin1String("enable")) {
        enable(m);
    } else if (action == QLatin1String("disable")) {
        disable(m);
    } else {
        *err = QStringLiteral("action must be start, stop, restart, enable or disable");
        return false;
    }
    log(QStringLiteral("plugins: %1 %2 (via socket)").arg(action, id));
    return true;
}

void reload()
{
    log(QStringLiteral("plugins: reloading (via socket)"));
    g_safe = false;
    unloadAll();
    scan();
}

bool refresh(const QString &id, QString *err)
{
    if (!validId(id)) { *err = QStringLiteral("invalid plugin id"); return false; }
    if (Plugin *old = find(id)) {
        stop(old);
        g_plugins.removeOne(old);
        old->restartTimer->deleteLater();
        delete old;
    }
    const QString dir = pluginsDir() + QLatin1Char('/') + id;
    if (QFileInfo::exists(dir)) {
        Plugin *m = loadManifest(dir, err);
        if (!m) { changed(); return false; }
        for (const QString &pr : std::as_const(m->problems)) log(QStringLiteral("plugins: %1: %2").arg(m->id, pr));
        m->lastSettings = settings(m->id);
        g_plugins << m;
        std::sort(g_plugins.begin(), g_plugins.end(), [](const Plugin *a, const Plugin *b) { return a->id < b->id; });
        if (g_safe) m->lastExit = QStringLiteral("not started (safe start)");
        else if (enabled(m) && compatible(m)) launch(m);
        log(QStringLiteral("plugins: refreshed %1 %2").arg(m->id, m->version));
    } else {
        log(QStringLiteral("plugins: %1 removed").arg(id));
    }
    watchSettings();
    changed();
    return true;
}

void stopAll()
{
    log(QStringLiteral("plugins: stopping all plugins"));
    for (Plugin *m : std::as_const(g_plugins)) {
        stop(m);
        m->lastExit = QStringLiteral("stopped (Stop All)");
    }
    changed();
}

bool safeMode() { return g_safe; }

Identity identify(pid_t peer)
{
    for (pid_t pid = peer, depth = 0; pid > 1 && depth < 32; pid = parentOf(pid), ++depth)
        for (const Plugin *m : std::as_const(g_plugins))
            if (m->pid == pid && running(m)) return Identity{m->id, QSet<QString>(m->permissions.cbegin(), m->permissions.cend())};
    return {};
}

QStringList knownPermissions() { return kEnforced + kDeclared; }

bool exists(const QString &id) { return find(id) != nullptr; }

QJsonArray settingsSchema(const QString &id)
{
    const Plugin *m = find(id);
    return m ? m->settings : QJsonArray{};
}

QJsonObject settings(const QString &id)
{
    const QJsonObject stored = readStored(id);
    const Plugin *m = find(id);
    if (!m || m->settings.isEmpty()) return stored; // no schema (e.g. a plugin run by hand): as stored
    QJsonObject out;
    for (const QJsonValue &v : m->settings) {
        const QJsonObject s = v.toObject();
        const QString key = s.value(QStringLiteral("key")).toString();
        QString err;
        const QJsonValue have = stored.value(key);
        const QJsonValue ok = have.isUndefined() ? QJsonValue(QJsonValue::Undefined) : validate(s, have, &err);
        out.insert(key, ok.isUndefined() ? s.value(QStringLiteral("default")) : ok);
    }
    return out;
}

bool setSettings(const QString &id, const QJsonObject &values, QString *err)
{
    if (!validId(id)) { *err = QStringLiteral("invalid plugin id"); return false; }
    const Plugin *m = find(id);
    QJsonObject stored = readStored(id);
    for (auto it = values.begin(); it != values.end(); ++it) {
        QJsonValue v = it.value();
        if (m && !m->settings.isEmpty() && !v.isNull()) {
            QJsonObject schema;
            for (const QJsonValue &s : m->settings)
                if (s.toObject().value(QStringLiteral("key")).toString() == it.key()) schema = s.toObject();
            if (schema.isEmpty()) { *err = QStringLiteral("%1: no such setting").arg(it.key()); return false; }
            v = validate(schema, v, err);
            if (v.isUndefined()) return false;
        }
        if (v.isNull()) stored.remove(it.key()); // null = back to the default
        else stored.insert(it.key(), v);
    }
    QDir().mkpath(settingsDir());
    QSaveFile f(settingsPath(id));
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(stored).toJson()) < 0 || !f.commit()) {
        *err = QStringLiteral("cannot write %1").arg(settingsPath(id));
        return false;
    }
    recheckSettings(); // tell the plugin now instead of waiting for the watcher
    return true;
}

} // namespace magicplug::plugins
