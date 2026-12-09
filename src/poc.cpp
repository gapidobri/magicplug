// Step 4 proof of concept: the three things the framework will need.
//   1. Add UI      — a "magicplug" menu in MagicQ's (native macOS) menu bar
//   2. React       — track which MagicQ window (a *Boxs widget in Panel) is in front
//   3. Drive       — call MQMainWindow slots via the meta-object system
#include "core.h"
#include "native.h"

#include <QAction>
#include <QApplication>
#include <QEvent>
#include <QJsonObject>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPointer>
#include <QTimer>
#include <QPixmap>
#include <QDir>
#include <QDateTime>
#include <QWidget>

namespace magicplug {
namespace {

QPointer<QWidget> g_mainWindow; // MQMainWindow
QPointer<QWidget> g_panel;      // Panel (parent of all *Boxs windows)
QPointer<QMenuBar> g_menuBar;
QString g_front;                // class name of the front-most window
QPointer<QMenu> g_pluginMenu;
QPointer<QAction> g_pluginItemAnchor;   // plugin items go above this separator

QWidget *findTopLevel(const char *className)
{
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w->inherits(className))
            return w;
    return nullptr;
}

// MagicQ windows are *Boxs widgets inside Panel. Opening one doesn't hide the
// others; it raise()s it, which moves it to the end of Panel's child list.
QList<QWidget *> visibleWindowsBottomToTop()
{
    QList<QWidget *> out;
    if (!g_panel) return out;
    for (QObject *c : g_panel->children())
        if (auto w = qobject_cast<QWidget *>(c); w && w->inherits("Boxs") && w->isVisible())
            out << w;
    return out;
}

QString windowName(const QWidget *w)
{
    QString n = QString::fromLatin1(w->metaObject()->className());
    if (n.endsWith(QLatin1String("Boxs"))) n.chop(4);
    return n;
}

void recomputeFront()
{
    const auto stack = visibleWindowsBottomToTop();
    const QString front = stack.isEmpty() ? QStringLiteral("(none)") : windowName(stack.last());
    if (front != g_front) {
        g_front = front;
        log(QStringLiteral("front window: ") + front);
        server::emitEvent(QStringLiteral("window.front"), QJsonObject{{QStringLiteral("name"), front}});
    }
}

void scheduleRecompute()
{
    static bool pending = false; // coalesce bursts of events into one check
    if (pending) return;
    pending = true;
    QTimer::singleShot(0, [] { pending = false; recomputeFront(); });
}

class WindowWatcher : public QObject {
public:
    using QObject::QObject;
    void watch(QObject *o)
    {
        if (o->isWidgetType() && o->inherits("Boxs")) o->installEventFilter(this);
    }
    bool eventFilter(QObject *o, QEvent *e) override
    {
        switch (e->type()) {
        case QEvent::Show:
        case QEvent::Hide:
        case QEvent::ZOrderChange:
            scheduleRecompute();
            break;
        case QEvent::ChildAdded: // new window created later inside Panel
            if (o == g_panel) watch(static_cast<QChildEvent *>(e)->child());
            break;
        default:
            break;
        }
        return false;
    }
};

// ---- 3. Drive MagicQ -------------------------------------------------------
bool callMainWindowSlot(const char *slot)
{
    if (!g_mainWindow) return false;
    const bool ok = QMetaObject::invokeMethod(g_mainWindow, slot, Qt::DirectConnection);
    log(QStringLiteral("invoke MQMainWindow::%1 -> %2").arg(QLatin1String(slot), ok ? "ok" : "FAILED"));
    return ok;
}

void saveScreenshot()
{
    QString path;
    const bool ok = g_mainWindow && QMetaObject::invokeMethod(
        g_mainWindow, "saveScreenshot", Qt::DirectConnection, Q_RETURN_ARG(QString, path));
    log(QStringLiteral("invoke MQMainWindow::saveScreenshot -> %1 %2").arg(ok ? "ok" : "FAILED", path));
    QMessageBox::information(g_mainWindow, QStringLiteral("magicplug"),
                             ok ? QStringLiteral("MagicQ saved a screenshot:\n%1").arg(path.isEmpty() ? QStringLiteral("(no path returned)") : path)
                                : QStringLiteral("saveScreenshot() could not be called."));
}

void showWindowStack()
{
    QStringList lines;
    const auto stack = visibleWindowsBottomToTop();
    for (int i = stack.size() - 1; i >= 0; --i)
        lines << QStringLiteral("%1%2").arg(i == stack.size() - 1 ? QStringLiteral("▶ ") : QStringLiteral("    "), windowName(stack[i]));
    QMessageBox::information(g_mainWindow, QStringLiteral("magicplug — open windows (front first)"),
                             lines.isEmpty() ? QStringLiteral("No MagicQ windows open.") : lines.join(QLatin1Char('\n')));
}

// Run a Remote Protocol command via MagicQ's internal dispatcher (not the UI).
void runRemote(const QByteArray &cmd)
{
    using native::CmdResult;
    const CmdResult r = native::remoteCommand(cmd);
    if (r == CmdResult::Disabled)
        QMessageBox::warning(g_mainWindow, QStringLiteral("magicplug"),
                             QStringLiteral("MagicQ refused \"%1\": its remote protocol is not enabled on this system.").arg(QString::fromLatin1(cmd)));
    else if (r == CmdResult::Unavailable)
        QMessageBox::warning(g_mainWindow, QStringLiteral("magicplug"),
                             QStringLiteral("Native bindings unavailable: %1").arg(native::status()));
}

// ---- 1. Add UI -------------------------------------------------------------
void buildMenu()
{
    QMenu *m = g_menuBar->addMenu(QStringLiteral("magicplug"));
    g_pluginMenu = m;
    g_pluginItemAnchor = m->addSeparator(); // plugin-added items are inserted above this
    QObject::connect(m->addAction(QStringLiteral("Clear Programmer")), &QAction::triggered, [] {
        if (!native::clearProgrammer())
            QMessageBox::warning(g_mainWindow, QStringLiteral("magicplug"),
                                 QStringLiteral("Clear unavailable: %1").arg(native::status()));
    });
    QObject::connect(m->addAction(QStringLiteral("Run Remote Command…")), &QAction::triggered, [] {
        bool ok = false;
        const QString cmd = QInputDialog::getText(g_mainWindow, QStringLiteral("magicplug"),
            QStringLiteral("ChamSys Remote Protocol command (e.g. 9H, 1A, 4,50I):"), QLineEdit::Normal, QString(), &ok);
        if (ok && !cmd.trimmed().isEmpty()) runRemote(cmd.trimmed().toLatin1());
    });
    m->addSeparator();
    QObject::connect(m->addAction(QStringLiteral("Open Windows…")), &QAction::triggered, showWindowStack);
    QObject::connect(m->addAction(QStringLiteral("Save MagicQ Screenshot")), &QAction::triggered, saveScreenshot);
    QObject::connect(m->addAction(QStringLiteral("Undo (via MQMainWindow::edit_undo)")), &QAction::triggered,
                     [] { callMainWindowSlot("edit_undo"); });
    m->addSeparator();
    QObject::connect(m->addAction(QStringLiteral("Dump Object Tree")), &QAction::triggered,
                     [] { dumpNow(QStringLiteral("menu")); });
    QObject::connect(m->addAction(QStringLiteral("About magicplug")), &QAction::triggered, [] {
        QMessageBox::about(g_mainWindow, QStringLiteral("magicplug"),
                           QStringLiteral("magicplug %1\nQt-level plugin loader for MagicQ.").arg(QStringLiteral(MAGICPLUG_VERSION)));
    });
    log(QStringLiteral("added magicplug menu"));
}

// MagicQ builds its UI after the event loop starts; poll until the parts exist.
void tryInstall(int attempt)
{
    g_mainWindow = findTopLevel("MQMainWindow");
    g_menuBar = qobject_cast<QMenuBar *>(findTopLevel("QMenuBar"));
    g_panel = nullptr;
    if (g_mainWindow) // Panel is a direct child of MQMainWindow
        for (QObject *c : g_mainWindow->children())
            if (c->isWidgetType() && c->inherits("Panel")) g_panel = static_cast<QWidget *>(c);

    if (!g_mainWindow || !g_menuBar || !g_panel) {
        if (attempt >= 120) { // ~60 s
            log(QStringLiteral("PoC: gave up waiting for UI (main=%1 menubar=%2 panel=%3)")
                    .arg(bool(g_mainWindow)).arg(bool(g_menuBar)).arg(bool(g_panel)));
            return;
        }
        QTimer::singleShot(500, [attempt] { tryInstall(attempt + 1); });
        return;
    }

    native::init();
    buildMenu();
    auto watcher = new WindowWatcher(g_panel);
    g_panel->installEventFilter(watcher); // for ChildAdded
    for (QObject *c : g_panel->children())
        watcher->watch(c);
    recomputeFront();
    log(QStringLiteral("PoC installed after %1 ms").arg(attempt * 500));
    server::start();
    plugins::start();
}

} // namespace

QMenu *pluginMenu() { return g_pluginMenu; }

void repaintPanel()
{
    if (g_panel) g_panel->update();
    if (g_mainWindow) g_mainWindow->update();
}

QString takeScreenshot(QString *err)
{
    if (!g_mainWindow) { *err = QStringLiteral("MagicQ window not found yet"); return {}; }
    const QString dir = baseDir() + QStringLiteral("/screenshots");
    QDir().mkpath(dir);
    const QString path = dir + QStringLiteral("/magicq-%1.png")
                                   .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    const QPixmap pm = g_mainWindow->grab();
    if (pm.isNull() || !pm.save(path, "PNG")) { *err = QStringLiteral("could not grab or save the window"); return {}; }
    log(QStringLiteral("screenshot -> %1").arg(path));
    return path;
}
QAction *pluginItemAnchor() { return g_pluginItemAnchor; }

void installPoc()
{
    QTimer::singleShot(0, [] { tryInstall(0); });
}

} // namespace magicplug
