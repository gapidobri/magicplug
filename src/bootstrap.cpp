// magicplug bootstrap — injected into MagicQ (DYLD_INSERT_LIBRARIES or LC_LOAD_DYLIB).
#include "core.h"
#include "objectdump.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QKeyEvent>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>

#include <CoreFoundation/CoreFoundation.h>
#include <cstdlib>

namespace magicplug {

QString baseDir()
{
    return QDir::homePath() + QStringLiteral("/Library/Application Support/magicplug");
}

void log(const QString &msg)
{
    static QFile *f = [] {
        const QString dir = QDir::homePath() + QStringLiteral("/Library/Logs/magicplug");
        QDir().mkpath(dir);
        auto file = new QFile(dir + QStringLiteral("/magicplug.log"));
        if (!file->open(QIODevice::Append | QIODevice::Text))
            qWarning("magicplug: cannot open log file");
        return file;
    }();
    QTextStream(f) << QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss.zzz"))
                   << "  " << msg << "\n";
    f->flush();
}

static QString bundleValue(CFStringRef key)
{
    CFBundleRef b = CFBundleGetMainBundle();
    if (!b) return {};
    CFTypeRef v = CFBundleGetValueForInfoDictionaryKey(b, key);
    if (!v || CFGetTypeID(v) != CFStringGetTypeID()) return {};
    return QString::fromCFString(static_cast<CFStringRef>(v));
}

void dumpNow(const QString &reason)
{
    const QString path = baseDir() + QStringLiteral("/dumps/objtree-%1-%2.txt")
        .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss")), reason);
    log(dumpObjectTree(path) ? QStringLiteral("dumped object tree -> ") + path
                             : QStringLiteral("FAILED to write dump ") + path);
}

// App-wide key filter: Ctrl+Alt+Shift+D dumps the current object tree.
class HotkeyFilter : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *, QEvent *e) override
    {
        if (e->type() == QEvent::KeyPress) {
            auto k = static_cast<QKeyEvent *>(e);
            const auto want = Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier;
            if (k->key() == Qt::Key_D && (k->modifiers() & want) == want && !k->isAutoRepeat()) {
                dumpNow(QStringLiteral("hotkey"));
                return true;
            }
        }
        return false;
    }
};

static void onAppCreated()
{
    const QString bundleId = bundleValue(CFSTR("CFBundleIdentifier"));
    if (bundleId != QLatin1String("uk.co.chamsys.MagicQ"))
        return; // injected into something else (e.g. MagicVis) — stay inert
    log(QStringLiteral("magicplug %1 loaded into %2 %3 (pid %4, Qt %5)")
            .arg(QStringLiteral(MAGICPLUG_VERSION), bundleId,
                 bundleValue(CFSTR("CFBundleShortVersionString")))
            .arg(QCoreApplication::applicationPid()).arg(QString::fromLatin1(qVersion())));

    auto app = QCoreApplication::instance();
    app->installEventFilter(new HotkeyFilter(app));

    // Delayed dumps once the event loop runs and the UI is built.
    bool ok = false;
    int first = qEnvironmentVariableIntValue("MAGICPLUG_DUMP_DELAY", &ok);
    if (!ok) first = 10;
    QTimer::singleShot(first * 1000, app, [] { dumpNow(QStringLiteral("startup")); });
    QTimer::singleShot(0, app, [] { log(QStringLiteral("event loop running")); });
    installPoc();
}
Q_COREAPP_STARTUP_FUNCTION(onAppCreated)

} // namespace magicplug

// Keep DYLD_INSERT_LIBRARIES from leaking into processes MagicQ spawns.
__attribute__((constructor)) static void magicplug_scrub_env()
{
    unsetenv("DYLD_INSERT_LIBRARIES");
}
