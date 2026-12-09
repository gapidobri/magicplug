// Plugin manager: discovers plugins in <baseDir>/plugins/<name>/manifest.json, runs each as a
// child process connected to the plugin server, restarts crashed plugins with backoff,
// and stops them when MagicQ quits. Plugins → "Plugins" submenu of the magicplug menu.
//
// manifest.json:
//   { "name": "clearbutton", "version": "0.1.0", "description": "…",
//     "exec": "clearbutton", "args": [], "enabled": true }
// "exec" must resolve to a file inside the plugin's directory. A file named ".disabled"
// in the plugin directory disables it (toggled from the menu).
#include "core.h"

#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QUrl>

namespace magicplug::plugins {
namespace {

constexpr int kMaxFastFailures = 10;
constexpr qint64 kHealthyRunMs = 60'000; // a run this long resets the backoff

struct Plugin {
    QString name, version, description, dir, exec;
    QStringList args;
    bool manifestEnabled = true;
    QPointer<QProcess> proc;
    QTimer *restartTimer = nullptr;
    int failures = 0;
    qint64 startedAt = 0;
    bool stopping = false; // stop requested by us — don't restart
    QString lastExit;      // human-readable last exit reason
};

QList<Plugin *> g_plugins;
QPointer<QMenu> g_menu;
bool g_quitting = false;

QString pluginsDir() { return baseDir() + QStringLiteral("/plugins"); }
QString logDir() { return QDir::homePath() + QStringLiteral("/Library/Logs/magicplug/plugins"); }
QString logPath(const Plugin *m) { return logDir() + QLatin1Char('/') + m->name + QStringLiteral(".log"); }
bool disabledByUser(const Plugin *m) { return QFileInfo::exists(m->dir + QStringLiteral("/.disabled")); }
bool enabled(const Plugin *m) { return m->manifestEnabled && !disabledByUser(m); }
bool running(const Plugin *m) { return m->proc && m->proc->state() != QProcess::NotRunning; }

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
        log(QStringLiteral("plugins: %1 keeps failing, not restarting").arg(m->name));
        return;
    }
    const int delay = qMin(60'000, 1000 << qMin(m->failures - 1, 6)); // 1s,2s,4s…60s
    log(QStringLiteral("plugins: restarting %1 in %2 s").arg(m->name).arg(delay / 1000));
    m->restartTimer->start(delay);
}

void launch(Plugin *m)
{
    if (running(m) || g_quitting) return;
    m->stopping = false;
    auto p = new QProcess(QCoreApplication::instance());
    m->proc = p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("DYLD_INSERT_LIBRARIES"));
    env.insert(QStringLiteral("MAGICPLUG_SOCKET"), server::socketPath());
    env.insert(QStringLiteral("MAGICPLUG_PLUGIN"), m->name);
    env.insert(QStringLiteral("MAGICPLUG_PLUGIN_DIR"), m->dir);
    p->setProcessEnvironment(env);
    p->setWorkingDirectory(m->dir);
    p->setProcessChannelMode(QProcess::MergedChannels);
    QDir().mkpath(logDir());
    p->setStandardOutputFile(logPath(m), QIODevice::Append);
    appendLog(m, QStringLiteral("starting %1 %2").arg(m->exec, m->args.join(QLatin1Char(' '))));

    QObject::connect(p, &QProcess::finished, p, [m, p](int code, QProcess::ExitStatus st) {
        const bool crashed = st == QProcess::CrashExit;
        const qint64 ran = QDateTime::currentMSecsSinceEpoch() - m->startedAt;
        m->lastExit = crashed ? QStringLiteral("crashed") : QStringLiteral("exited with code %1").arg(code);
        appendLog(m, m->lastExit);
        log(QStringLiteral("plugins: %1 %2 after %3 s").arg(m->name, m->lastExit).arg(ran / 1000));
        p->deleteLater();
        if (ran > kHealthyRunMs) m->failures = 0;
        if (!m->stopping && !g_quitting && (crashed || code != 0)) scheduleRestart(m);
    });
    QObject::connect(p, &QProcess::errorOccurred, p, [m, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        m->lastExit = QStringLiteral("failed to start: ") + p->errorString();
        appendLog(m, m->lastExit);
        log(QStringLiteral("plugins: %1 %2").arg(m->name, m->lastExit));
        p->deleteLater();
        if (!m->stopping && !g_quitting) scheduleRestart(m);
    });

    m->startedAt = QDateTime::currentMSecsSinceEpoch();
    p->start(m->exec, m->args);
    log(QStringLiteral("plugins: started %1 %2").arg(m->name, m->version));
}

void stop(Plugin *m, int graceMs = 2000)
{
    m->restartTimer->stop();
    if (!running(m)) return;
    m->stopping = true;
    m->proc->terminate(); // SIGTERM
    if (!m->proc->waitForFinished(graceMs)) m->proc->kill();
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
    m->name = o.value(QStringLiteral("name")).toString(QFileInfo(dir).fileName());
    m->version = o.value(QStringLiteral("version")).toString();
    m->description = o.value(QStringLiteral("description")).toString();
    m->manifestEnabled = o.value(QStringLiteral("enabled")).toBool(true);
    for (const QJsonValue &a : o.value(QStringLiteral("args")).toArray()) m->args << a.toString();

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

void unloadAll()
{
    for (Plugin *m : std::as_const(g_plugins)) {
        stop(m);
        m->restartTimer->deleteLater();
        delete m;
    }
    g_plugins.clear();
}

void scan()
{
    QDir().mkpath(pluginsDir());
    const auto dirs = QDir(pluginsDir()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &d : dirs) {
        QString err;
        Plugin *m = loadManifest(d.absoluteFilePath(), &err);
        if (!m) { log(QStringLiteral("plugins: skipping %1: %2").arg(d.fileName(), err)); continue; }
        g_plugins << m;
        if (enabled(m)) launch(m);
        else log(QStringLiteral("plugins: %1 is disabled").arg(m->name));
    }
    log(QStringLiteral("plugins: %1 plugin(s) found in %2").arg(g_plugins.size()).arg(pluginsDir()));
}

QString statusText(const Plugin *m)
{
    if (running(m)) return QStringLiteral("running (pid %1)").arg(m->proc->processId());
    if (!enabled(m)) return QStringLiteral("disabled");
    if (m->restartTimer->isActive()) return QStringLiteral("restarting… (%1)").arg(m->lastExit);
    return m->lastExit.isEmpty() ? QStringLiteral("stopped") : m->lastExit;
}

void rebuildMenu()
{
    if (!g_menu) return;
    g_menu->clear();
    if (g_plugins.isEmpty()) g_menu->addAction(QStringLiteral("No plugins installed"))->setEnabled(false);
    for (Plugin *m : std::as_const(g_plugins)) {
        QMenu *sub = g_menu->addMenu(QStringLiteral("%1 — %2").arg(m->name, statusText(m)));
        if (!m->description.isEmpty()) sub->addAction(m->description)->setEnabled(false);
        if (running(m)) {
            QObject::connect(sub->addAction(QStringLiteral("Restart")), &QAction::triggered, [m] { stop(m); m->failures = 0; launch(m); });
            QObject::connect(sub->addAction(QStringLiteral("Stop")), &QAction::triggered, [m] { stop(m); m->lastExit = QStringLiteral("stopped"); });
        } else if (enabled(m)) {
            QObject::connect(sub->addAction(QStringLiteral("Start")), &QAction::triggered, [m] { m->failures = 0; launch(m); });
        }
        if (enabled(m))
            QObject::connect(sub->addAction(QStringLiteral("Disable (don't start with MagicQ)")), &QAction::triggered, [m] {
                QFile marker(m->dir + QStringLiteral("/.disabled"));
                if (!marker.open(QIODevice::WriteOnly)) {
                    log(QStringLiteral("plugins: cannot write %1").arg(marker.fileName()));
                    return;
                }
                stop(m);
                log(QStringLiteral("plugins: disabled %1").arg(m->name));
            });
        else if (m->manifestEnabled)
            QObject::connect(sub->addAction(QStringLiteral("Enable")), &QAction::triggered, [m] {
                QFile::remove(m->dir + QStringLiteral("/.disabled"));
                m->failures = 0;
                launch(m);
                log(QStringLiteral("plugins: enabled %1").arg(m->name));
            });
        QObject::connect(sub->addAction(QStringLiteral("Open Log")), &QAction::triggered,
                         [m] { QDesktopServices::openUrl(QUrl::fromLocalFile(logPath(m))); });
    }
    g_menu->addSeparator();
    QObject::connect(g_menu->addAction(QStringLiteral("Reload Plugins")), &QAction::triggered, [] {
        log(QStringLiteral("plugins: reloading"));
        unloadAll();
        scan();
    });
    QObject::connect(g_menu->addAction(QStringLiteral("Open Plugins Folder")), &QAction::triggered,
                     [] { QDesktopServices::openUrl(QUrl::fromLocalFile(pluginsDir())); });
}

} // namespace

void start()
{
    if (QMenu *pm = pluginMenu()) {
        g_menu = new QMenu(QStringLiteral("Plugins"), pm);
        pm->insertMenu(pluginItemAnchor(), g_menu);
        // Rebuild on open so statuses are current.
        QObject::connect(g_menu, &QMenu::aboutToShow, g_menu, rebuildMenu);
        rebuildMenu(); // native macOS menus need initial content
    }
    QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, [] {
        g_quitting = true;
        for (Plugin *m : std::as_const(g_plugins)) stop(m, 1000);
    });
    scan();
}

namespace {
Plugin *find(const QString &name)
{
    for (Plugin *m : std::as_const(g_plugins))
        if (m->name == name) return m;
    return nullptr;
}
}

QJsonArray list()
{
    QJsonArray out;
    for (const Plugin *m : std::as_const(g_plugins))
        out << QJsonObject{{QStringLiteral("name"), m->name}, {QStringLiteral("version"), m->version},
                           {QStringLiteral("status"), statusText(m)}, {QStringLiteral("running"), running(m)},
                           {QStringLiteral("enabled"), enabled(m)}};
    return out;
}

bool control(const QString &name, const QString &action, QString *err)
{
    Plugin *m = find(name);
    if (!m) { *err = QStringLiteral("no plugin named \"%1\"").arg(name); return false; }
    if (action == QLatin1String("stop")) {
        stop(m);
        m->lastExit = QStringLiteral("stopped");
    } else if (action == QLatin1String("start") || action == QLatin1String("restart")) {
        if (!enabled(m)) { *err = QStringLiteral("plugin is disabled"); return false; }
        if (action == QLatin1String("restart")) stop(m);
        else if (running(m)) return true;
        m->failures = 0;
        launch(m);
    } else {
        *err = QStringLiteral("action must be start, stop or restart");
        return false;
    }
    log(QStringLiteral("plugins: %1 %2 (via socket)").arg(action, name));
    return true;
}

void reload()
{
    log(QStringLiteral("plugins: reloading (via socket)"));
    unloadAll();
    scan();
}

} // namespace magicplug::plugins
