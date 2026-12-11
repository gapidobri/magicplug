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
#include <QUrl>
#include <QDesktopServices>
#include <QMenuBar>
#include <QMessageBox>
#include <QPointer>
#include <QTimer>
#include <QKeyEvent>
#include <memory>
#include <QDialog>
#include <QAbstractButton>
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
QPointer<QAction> g_managerAnchor;      // the plugin manager's entries go above this separator
QPointer<QAction> g_statusItem;         // first line: "3 plugins running"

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
// magicplug menu:
//   status line (plugins.cpp keeps it current)
//   ── items plugins add (menu.add) ──
//   Plugins ▸ / Stop All Plugins / Open Plugin Manager… (plugins.cpp)
//   ── Developer ▸ (MAGICPLUG_DEBUG=1 only) / About magicplug
void buildMenu()
{
    QMenu *m = g_menuBar->addMenu(QStringLiteral("magicplug"));
    g_pluginMenu = m;
    g_statusItem = m->addAction(QStringLiteral("magicplug"));
    g_statusItem->setEnabled(false);
    m->addSeparator();
    g_pluginItemAnchor = m->addSeparator(); // plugin-added items are inserted above this
    g_managerAnchor = m->addSeparator();    // Plugins ▸ etc. are inserted above this

    if (qEnvironmentVariableIntValue("MAGICPLUG_DEBUG") == 1) {
        QMenu *dev = m->addMenu(QStringLiteral("Developer"));
        QObject::connect(dev->addAction(QStringLiteral("Run Remote Command…")), &QAction::triggered, [] {
            bool ok = false;
            const QString cmd = QInputDialog::getText(g_mainWindow, QStringLiteral("magicplug"),
                QStringLiteral("ChamSys Remote Protocol command (e.g. 9H, 1A, 4,50I):"), QLineEdit::Normal, QString(), &ok);
            if (ok && !cmd.trimmed().isEmpty()) runRemote(cmd.trimmed().toLatin1());
        });
        QObject::connect(dev->addAction(QStringLiteral("Open Windows…")), &QAction::triggered, showWindowStack);
        QObject::connect(dev->addAction(QStringLiteral("Save MagicQ Screenshot")), &QAction::triggered, saveScreenshot);
        QObject::connect(dev->addAction(QStringLiteral("Dump Object Tree")), &QAction::triggered,
                         [] { dumpNow(QStringLiteral("menu")); });
        QObject::connect(dev->addAction(QStringLiteral("Open Log Folder")), &QAction::triggered, [] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::homePath() + QStringLiteral("/Library/Logs/magicplug")));
        });
    }
    QObject::connect(m->addAction(QStringLiteral("About magicplug")), &QAction::triggered, [] {
        QMessageBox::about(g_mainWindow, QStringLiteral("About magicplug"),
                           QStringLiteral("<b>magicplug %1</b><br>Plugins for ChamSys MagicQ.<br><br>"
                                          "Unofficial: not made by or affiliated with ChamSys. MagicQ is a trademark of ChamSys Ltd.<br><br>"
                                          "Hold Shift while MagicQ opens to start without plugins.")
                               .arg(QStringLiteral(MAGICPLUG_VERSION)));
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

void requestQuit()
{
    if (!g_mainWindow) return;
    log(QStringLiteral("quit requested via socket"));
    // Watch for MagicQ's quit confirmation and confirm it (runs inside the dialog's event loop).
    auto timer = new QTimer(qApp);
    auto tries = std::make_shared<int>(0);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, tries] {
        if (++*tries > 100) { // 10 s
            log(QStringLiteral("quit: no confirmation dialog appeared"));
            timer->deleteLater();
            return;
        }
        for (QWidget *w : QApplication::topLevelWidgets()) {
            auto dlg = qobject_cast<QDialog *>(w);
            if (!dlg || !dlg->isVisible()) continue;
            QStringList buttons;
            for (QAbstractButton *b : dlg->findChildren<QAbstractButton *>()) buttons << b->text();
            const QString text = qobject_cast<QMessageBox *>(dlg) ? static_cast<QMessageBox *>(dlg)->text() : QString();
            log(QStringLiteral("quit: confirming %1 \"%2\" text=\"%3\" buttons=[%4]")
                    .arg(QLatin1String(dlg->metaObject()->className()), dlg->windowTitle(), text, buttons.join(QStringLiteral(", "))));
            if (QLatin1String(dlg->metaObject()->className()) == QLatin1String("ConfirmDialog")) {
                // MagicQ's own prompt: buttons are painted, the answer goes through its key handler.
                // Only answer the quit question, never anything else.
                const QString q = native::confirmDialogText();
                log(QStringLiteral("quit: ConfirmDialog asks \"%1\"").arg(q));
                if (!q.contains(QLatin1String("quit"), Qt::CaseInsensitive)) {
                    log(QStringLiteral("quit: not the quit question, leaving it for the user"));
                    timer->deleteLater();
                    return;
                }
                QKeyEvent press(QEvent::KeyPress, Qt::Key_Y, Qt::NoModifier, QStringLiteral("y"));
                QKeyEvent release(QEvent::KeyRelease, Qt::Key_Y, Qt::NoModifier, QStringLiteral("y"));
                QCoreApplication::sendEvent(dlg, &press); // same as pressing Y on the dialog
                QCoreApplication::sendEvent(dlg, &release);
            } else if (auto mb = qobject_cast<QMessageBox *>(dlg)) {
                for (QAbstractButton *b : mb->buttons()) {
                    const auto role = mb->buttonRole(b);
                    if (role == QMessageBox::YesRole || role == QMessageBox::AcceptRole) { b->click(); break; }
                }
            } else {
                log(QStringLiteral("quit: unknown dialog, leaving it for the user"));
            }
            timer->deleteLater();
            return;
        }
    });
    timer->start(100);
    QTimer::singleShot(0, g_mainWindow, [] { g_mainWindow->close(); }); // what Cmd+Q / "quit app" does
}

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
QAction *managerAnchor() { return g_managerAnchor; }
QAction *menuStatusItem() { return g_statusItem; }

void installPoc()
{
    QTimer::singleShot(0, [] { tryInstall(0); });
}

} // namespace magicplug
