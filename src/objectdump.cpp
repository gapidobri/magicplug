#include "objectdump.h"

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAbstractSocket>
#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QLabel>
#include <QMap>
#include <QMenu>
#include <QMetaObject>
#include <QMetaMethod>
#include <QMetaProperty>
#include <QMetaEnum>
#include <QSet>
#include <QTextStream>
#include <QTimer>
#include <QWidget>
#include <QWindow>

namespace magicplug {
namespace {

QString esc(QString s, int max = 80)
{
    s.replace(QLatin1Char('\n'), QLatin1String("\\n"));
    if (s.size() > max)
        s = s.left(max) + QLatin1String("…");
    return QLatin1Char('"') + s + QLatin1Char('"');
}

QString rect(const QRect &r)
{
    return QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
}

// "MyClass : QOpenGLWidget" — shows the first Qt base class for app-defined classes.
QString classChain(const QObject *o)
{
    const QMetaObject *mo = o->metaObject();
    QString s = QString::fromLatin1(mo->className());
    const QMetaObject *q = mo;
    while (q && !QByteArray(q->className()).startsWith('Q'))
        q = q->superClass();
    if (q && q != mo)
        s += QLatin1String(" : ") + QString::fromLatin1(q->className());
    return s;
}

QString details(QObject *o)
{
    QStringList d;
    if (auto w = qobject_cast<QWidget *>(o)) {
        d << QStringLiteral("geo=") + rect(w->geometry());
        d << (w->isVisible() ? QStringLiteral("visible") : QStringLiteral("hidden"));
        if (!w->isEnabled()) d << QStringLiteral("disabled");
        if (w->isWindow()) {
            d << QStringLiteral("WINDOW");
            if (!w->windowTitle().isEmpty()) d << QStringLiteral("title=") + esc(w->windowTitle());
        }
        if (!w->styleSheet().isEmpty()) d << QStringLiteral("styleSheet(%1 chars)").arg(w->styleSheet().size());
    }
    if (auto b = qobject_cast<QAbstractButton *>(o)) d << QStringLiteral("text=") + esc(b->text());
    if (auto l = qobject_cast<QLabel *>(o)) d << QStringLiteral("text=") + esc(l->text());
    if (auto m = qobject_cast<QMenu *>(o)) d << QStringLiteral("title=") + esc(m->title());
    if (auto a = qobject_cast<QAction *>(o)) {
        if (a->isSeparator()) d << QStringLiteral("separator");
        else d << QStringLiteral("text=") + esc(a->text());
        if (!a->shortcut().isEmpty()) d << QStringLiteral("shortcut=") + a->shortcut().toString();
        if (a->isCheckable()) d << (a->isChecked() ? QStringLiteral("checked") : QStringLiteral("unchecked"));
        if (!a->isEnabled()) d << QStringLiteral("disabled");
        if (a->menuRole() != QAction::TextHeuristicRole) d << QStringLiteral("menuRole=%1").arg(int(a->menuRole()));
        if (a->menu()) d << QStringLiteral("submenu");
    }
    if (auto t = qobject_cast<QTimer *>(o))
        d << QStringLiteral("interval=%1ms %2%3").arg(t->interval())
                 .arg(t->isActive() ? QStringLiteral("active") : QStringLiteral("inactive"))
                 .arg(t->isSingleShot() ? QStringLiteral(" singleShot") : QString());
    if (auto s = qobject_cast<QAbstractSocket *>(o))
        d << QStringLiteral("local=%1:%2 peer=%3:%4 state=%5")
                 .arg(s->localAddress().toString()).arg(s->localPort())
                 .arg(s->peerAddress().toString()).arg(s->peerPort()).arg(int(s->state()));
    if (auto m = qobject_cast<QAbstractItemModel *>(o))
        d << QStringLiteral("rows=%1 cols=%2").arg(m->rowCount()).arg(m->columnCount());
    if (auto w = qobject_cast<QWindow *>(o)) {
        d << QStringLiteral("geo=") + rect(w->geometry());
        d << (w->isVisible() ? QStringLiteral("visible") : QStringLiteral("hidden"));
        if (!w->title().isEmpty()) d << QStringLiteral("title=") + esc(w->title());
        d << QStringLiteral("surface=%1").arg(int(w->surfaceType()));
    }
    const auto dyn = o->dynamicPropertyNames();
    for (const QByteArray &n : dyn)
        if (!n.startsWith("_q_")) d << QStringLiteral("dyn:%1=%2").arg(QString::fromLatin1(n), esc(o->property(n).toString(), 40));
    return d.join(QLatin1Char(' '));
}

struct Dumper {
    QTextStream &out;
    QSet<QObject *> seen;
    QMap<QString, int> classCounts;
    QMap<QString, const QMetaObject *> appClasses; // app-defined (non-Q*) metaobjects

    void walk(QObject *o, int depth)
    {
        if (!o || seen.contains(o))
            return;
        seen.insert(o);
        classCounts[QString::fromLatin1(o->metaObject()->className())]++;
        for (const QMetaObject *m = o->metaObject(); m && !QByteArray(m->className()).startsWith('Q'); m = m->superClass())
            appClasses.insert(QString::fromLatin1(m->className()), m);
        out << QString(depth * 2, QLatin1Char(' ')) << classChain(o);
        if (!o->objectName().isEmpty())
            out << " #" << o->objectName();
        out << QStringLiteral(" @0x%1").arg(quintptr(o), 0, 16);
        const QString d = details(o);
        if (!d.isEmpty())
            out << "  [" << d << "]";
        out << "\n";
        const auto kids = o->children();
        for (QObject *c : kids)
            walk(c, depth + 1);
    }
};

} // namespace

bool dumpObjectTree(const QString &path)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;
    QString body;
    QTextStream out(&body);
    Dumper d{out, {}, {}, {}};

    out << "== QCoreApplication tree\n";
    d.walk(QCoreApplication::instance(), 0);

    out << "\n== Top-level widgets (not already listed)\n";
    for (QWidget *w : QApplication::topLevelWidgets())
        d.walk(w, 0);

    out << "\n== QWindows (not already listed)\n";
    for (QWindow *w : QGuiApplication::allWindows())
        d.walk(w, 0);

    QTextStream fo(&f);
    fo << "magicplug object dump  " << QDateTime::currentDateTime().toString(Qt::ISODate) << "\n"
       << "app=" << QCoreApplication::applicationName() << " " << QCoreApplication::applicationVersion()
       << "  qt=" << qVersion() << "  objects=" << d.seen.size() << "\n\n";
    fo << "== Class histogram\n";
    QMultiMap<int, QString> byCount;
    for (auto it = d.classCounts.cbegin(); it != d.classCounts.cend(); ++it)
        byCount.insert(-it.value(), it.key());
    for (auto it = byCount.cbegin(); it != byCount.cend(); ++it)
        fo << QStringLiteral("%1  %2\n").arg(-it.key(), 5).arg(it.value());
    fo << "\n== App-defined classes: own signals / slots / invokables / properties\n";
    for (const QMetaObject *m : std::as_const(d.appClasses)) {
        fo << m->className() << " : " << (m->superClass() ? m->superClass()->className() : "-") << "\n";
        static const char *kinds[] = {"method", "signal", "slot", "constructor"};
        for (int i = m->methodOffset(); i < m->methodCount(); ++i) {
            const QMetaMethod mm = m->method(i);
            fo << "    " << kinds[mm.methodType()] << "  " << mm.typeName() << " " << mm.methodSignature() << "\n";
        }
        for (int i = m->propertyOffset(); i < m->propertyCount(); ++i) {
            const QMetaProperty mp = m->property(i);
            fo << "    property  " << mp.typeName() << " " << mp.name() << (mp.isWritable() ? "" : " (ro)") << "\n";
        }
        for (int i = m->enumeratorOffset(); i < m->enumeratorCount(); ++i)
            fo << "    enum  " << m->enumerator(i).name() << "\n";
    }
    fo << "\n" << body;
    return true;
}

} // namespace magicplug
