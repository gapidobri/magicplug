// Plugin server: Unix domain socket, one JSON object per line. Protocol: docs/PROTOCOL.md.
// Everything runs on MagicQ's GUI thread (QLocalServer on the main event loop), so
// requests can call native bindings directly. Socket I/O is non-blocking.
#include "core.h"
#include "native.h"

#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QPointer>
#include <QSet>

#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>

namespace magicplug::server {
namespace {

constexpr int kApiVersion = 1;
constexpr qsizetype kMaxLine = 64 * 1024;          // bytes per request line
constexpr qint64 kMaxPendingOut = 4 * 1024 * 1024; // drop clients that don't read
constexpr double kActionsPerSec = 20.0;            // rate limit for MagicQ-affecting calls
constexpr double kActionBurst = 40.0;

enum ErrCode {
    ParseError = -32700, InvalidRequest = -32600, MethodNotFound = -32601, InvalidParams = -32602,
    HelloRequired = 1, ApiMismatch = 2,
    Unavailable = 10, DisabledByMagicQ = 11, RateLimited = 12, NotPermitted = 13,
};

struct Client {
    QPointer<QLocalSocket> sock;
    QByteArray buf;
    QString plugin;               // set by hello
    QSet<QString> subs;        // subscribed events
    QHash<QString, QPointer<QAction>> menu; // id -> action this plugin added
    double tokens = kActionBurst;
    QElapsedTimer refill;
};

QLocalServer *g_server = nullptr;
QList<Client *> g_clients;

QString magicqVersion()
{
    CFBundleRef b = CFBundleGetMainBundle();
    CFTypeRef v = b ? CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleShortVersionString")) : nullptr;
    return (v && CFGetTypeID(v) == CFStringGetTypeID()) ? QString::fromCFString(static_cast<CFStringRef>(v)) : QString();
}

QString who(const Client *c) { return c->plugin.isEmpty() ? QStringLiteral("<unnamed>") : c->plugin; }

void send(Client *c, const QJsonObject &o)
{
    if (!c->sock) return;
    c->sock->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
    if (c->sock->bytesToWrite() > kMaxPendingOut) {
        log(QStringLiteral("plugin %1: not reading its socket, disconnecting").arg(who(c)));
        c->sock->abort();
    }
}

void reply(Client *c, const QJsonValue &id, const QJsonValue &result)
{
    send(c, {{QStringLiteral("id"), id}, {QStringLiteral("result"), result}});
}

void fail(Client *c, const QJsonValue &id, int code, const QString &msg)
{
    send(c, {{QStringLiteral("id"), id},
             {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), code}, {QStringLiteral("message"), msg}}}});
}

bool takeToken(Client *c)
{
    c->tokens = qMin(kActionBurst, c->tokens + c->refill.restart() / 1000.0 * kActionsPerSec);
    if (c->tokens < 1.0) return false;
    c->tokens -= 1.0;
    return true;
}

// Remote Protocol programming commands that change files / power / recorded show data.
// Refused over the socket until a capability system exists.
bool isRestrictedCommand(const QByteArray &cmd, QString *why)
{
    QList<int> args;
    QByteArray num;
    for (char ch : cmd) {
        if (ch >= '0' && ch <= '9') { num += ch; continue; }
        if (ch == ',') { args << num.toInt(); num.clear(); continue; }
        if ((ch | 0x20) >= 'a' && (ch | 0x20) <= 'z') {
            args << num.toInt(); num.clear();
            if ((ch | 0x20) == 'h' && !args.isEmpty()) {
                const int code = args.first();
                if ((code >= 90 && code <= 94) || code >= 200) {
                    *why = QStringLiteral("%1H (show file / shutdown / record) is not permitted for plugins").arg(code);
                    return true;
                }
            }
            args.clear();
        }
    }
    return false;
}

void handle(Client *c, const QByteArray &line)
{
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return fail(c, QJsonValue(), ParseError, QStringLiteral("invalid JSON"));
    const QJsonObject req = doc.object();
    const QJsonValue id = req.value(QStringLiteral("id"));
    const QString method = req.value(QStringLiteral("method")).toString();
    const QJsonObject p = req.value(QStringLiteral("params")).toObject();
    if (method.isEmpty()) return fail(c, id, InvalidRequest, QStringLiteral("missing method"));

    if (method == QLatin1String("hello")) {
        const QString plugin = p.value(QStringLiteral("plugin")).toString().trimmed();
        const int api = p.value(QStringLiteral("api")).toInt(-1);
        if (plugin.isEmpty()) return fail(c, id, InvalidParams, QStringLiteral("params.plugin (string) required"));
        if (api != kApiVersion)
            return fail(c, id, ApiMismatch, QStringLiteral("api %1 not supported (server api %2)").arg(api).arg(kApiVersion));
        c->plugin = plugin;
        log(QStringLiteral("plugin connected: %1").arg(plugin));
        return reply(c, id, QJsonObject{
            {QStringLiteral("api"), kApiVersion},
            {QStringLiteral("magicplug"), QStringLiteral(MAGICPLUG_VERSION)},
            {QStringLiteral("magicq"), magicqVersion()},
            {QStringLiteral("native"), native::status()},
            {QStringLiteral("methods"), QJsonArray{QStringLiteral("command"), QStringLiteral("programmer.clear"),
                                                   QStringLiteral("programmer.intensity"), QStringLiteral("programmer.attribute"),
                                                   QStringLiteral("selection.add"), QStringLiteral("selection.remove"),
                                                   QStringLiteral("selection.clear"), QStringLiteral("selection.group"),
                                                   QStringLiteral("patch.heads"),
                                                   QStringLiteral("subscribe"), QStringLiteral("unsubscribe"),
                                                   QStringLiteral("menu.add"), QStringLiteral("menu.remove"),
                                                   QStringLiteral("log"), QStringLiteral("ping")}},
            {QStringLiteral("events"), QJsonArray{QStringLiteral("window.front"), QStringLiteral("menu.triggered")}},
        });
    }
    if (c->plugin.isEmpty()) return fail(c, id, HelloRequired, QStringLiteral("send hello first"));

    if (method == QLatin1String("ping"))
        return reply(c, id, QJsonObject{{QStringLiteral("pong"), true}});

    if (method == QLatin1String("log")) {
        log(QStringLiteral("[%1] %2").arg(c->plugin, p.value(QStringLiteral("msg")).toString()));
        return reply(c, id, QJsonObject{});
    }

    if (method == QLatin1String("command")) {
        const QByteArray cmd = p.value(QStringLiteral("cmd")).toString().toLatin1().trimmed();
        if (cmd.isEmpty() || cmd.size() > 900) return fail(c, id, InvalidParams, QStringLiteral("params.cmd: 1..900 chars"));
        QString why;
        if (isRestrictedCommand(cmd, &why)) return fail(c, id, NotPermitted, why);
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
        switch (native::remoteCommand(cmd)) {
        case native::CmdResult::Ok: return reply(c, id, QJsonObject{});
        case native::CmdResult::Disabled:
            return fail(c, id, DisabledByMagicQ, QStringLiteral("MagicQ's remote protocol is disabled on this system"));
        case native::CmdResult::Unavailable:
            return fail(c, id, Unavailable, native::status());
        }
    }

    if (method == QLatin1String("programmer.clear")) {
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
        if (!native::clearProgrammer()) return fail(c, id, Unavailable, native::status());
        log(QStringLiteral("[%1] programmer.clear").arg(c->plugin));
        return reply(c, id, QJsonObject{});
    }

    if (method == QLatin1String("patch.heads")) {
        QJsonArray heads;
        for (int h : native::patchedHeads()) heads << h;
        return reply(c, id, QJsonObject{{QStringLiteral("heads"), heads}});
    }

    // ---- selection ----
    if (method == QLatin1String("selection.add") || method == QLatin1String("selection.remove")) {
        const int from = p.value(QStringLiteral("from")).toInt(0);
        const int to = p.value(QStringLiteral("to")).toInt(from);
        if (from < 1 || to < from || to > 0x32001 || to - from > 4095)
            return fail(c, id, InvalidParams, QStringLiteral("need 1 <= from <= to, at most 4096 heads per call"));
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
        const int n = native::selectHeads(from, to, method == QLatin1String("selection.add"));
        if (n < 0) return fail(c, id, Unavailable, native::status());
        return reply(c, id, QJsonObject{{QStringLiteral("matched"), n}});
    }
    if (method == QLatin1String("selection.clear")) {
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
        if (!native::deselectAll()) return fail(c, id, Unavailable, native::status());
        return reply(c, id, QJsonObject{});
    }
    if (method == QLatin1String("selection.group")) {
        const int g = p.value(QStringLiteral("group")).toInt(0);
        if (g < 1 || g > 5000) return fail(c, id, InvalidParams, QStringLiteral("group: 1..5000"));
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
        if (!native::selectGroup(g)) return fail(c, id, Unavailable, native::status());
        return reply(c, id, QJsonObject{});
    }

    // ---- programmer values (apply to the current selection) ----
    if (method == QLatin1String("programmer.intensity") || method == QLatin1String("programmer.attribute")) {
        const double fade = p.contains(QStringLiteral("fade")) ? p.value(QStringLiteral("fade")).toDouble(-1) : -1;
        if (p.contains(QStringLiteral("fade")) && (fade < 0 || fade > 3600))
            return fail(c, id, InvalidParams, QStringLiteral("fade: 0..3600 seconds"));
        bool ok;
        if (method == QLatin1String("programmer.intensity")) {
            const QJsonValue lv = p.value(QStringLiteral("level"));
            if (!lv.isDouble() || lv.toDouble() < 0 || lv.toDouble() > 100)
                return fail(c, id, InvalidParams, QStringLiteral("level: 0..100 (percent)"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            ok = native::setIntensity(lv.toDouble(), fade);
        } else {
            const int attr = p.value(QStringLiteral("attr")).toInt(-1);
            const int value = p.value(QStringLiteral("value")).toInt(-1);
            if (attr < 0 || attr > 63 || value < 0 || value > 255)
                return fail(c, id, InvalidParams, QStringLiteral("attr: 0..63, value: 0..255"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            ok = native::setAttribute(attr, value, fade);
        }
        if (!ok) return fail(c, id, Unavailable, native::status());
        return reply(c, id, QJsonObject{});
    }

    if (method == QLatin1String("subscribe") || method == QLatin1String("unsubscribe")) {
        const bool add = method == QLatin1String("subscribe");
        for (const QJsonValue &e : p.value(QStringLiteral("events")).toArray())
            add ? (void)c->subs.insert(e.toString()) : (void)c->subs.remove(e.toString());
        QJsonArray now;
        for (const QString &s : std::as_const(c->subs)) now << s;
        return reply(c, id, QJsonObject{{QStringLiteral("events"), now}});
    }

    if (method == QLatin1String("menu.add")) {
        const QString mid = p.value(QStringLiteral("id")).toString();
        const QString title = p.value(QStringLiteral("title")).toString();
        if (mid.isEmpty() || title.isEmpty()) return fail(c, id, InvalidParams, QStringLiteral("params.id and params.title required"));
        QMenu *menu = pluginMenu();
        if (!menu) return fail(c, id, Unavailable, QStringLiteral("menu not ready"));
        if (QAction *old = c->menu.value(mid)) { menu->removeAction(old); old->deleteLater(); }
        auto act = new QAction(title, menu);
        act->setToolTip(c->plugin);
        menu->insertAction(pluginItemAnchor(), act);
        QPointer<QLocalSocket> sock = c->sock;
        QObject::connect(act, &QAction::triggered, act, [c, sock, mid] {
            if (sock) send(c, {{QStringLiteral("event"), QStringLiteral("menu.triggered")},
                               {QStringLiteral("data"), QJsonObject{{QStringLiteral("id"), mid}}}});
        });
        c->menu.insert(mid, act);
        return reply(c, id, QJsonObject{});
    }

    if (method == QLatin1String("menu.remove")) {
        if (QAction *a = c->menu.take(p.value(QStringLiteral("id")).toString())) {
            if (pluginMenu()) pluginMenu()->removeAction(a);
            a->deleteLater();
        }
        return reply(c, id, QJsonObject{});
    }

    fail(c, id, MethodNotFound, QStringLiteral("unknown method: ") + method);
}

void drop(Client *c)
{
    for (const QPointer<QAction> &a : std::as_const(c->menu))
        if (a) { if (pluginMenu()) pluginMenu()->removeAction(a); a->deleteLater(); }
    log(QStringLiteral("plugin disconnected: %1").arg(who(c)));
    g_clients.removeOne(c);
    if (c->sock) c->sock->deleteLater();
    delete c;
}

void onConnection()
{
    while (QLocalSocket *s = g_server->nextPendingConnection()) {
        uid_t uid = 0; gid_t gid = 0;
        if (getpeereid(int(s->socketDescriptor()), &uid, &gid) != 0 || uid != getuid()) {
            log(QStringLiteral("server: rejected connection from uid %1").arg(uid));
            s->abort(); s->deleteLater();
            continue;
        }
        auto c = new Client;
        c->sock = s;
        c->refill.start();
        g_clients << c;
        QObject::connect(s, &QLocalSocket::readyRead, s, [c] {
            c->buf += c->sock->readAll();
            qsizetype nl;
            while (c->sock && c->sock->state() == QLocalSocket::ConnectedState && (nl = c->buf.indexOf('\n')) >= 0) {
                const QByteArray line = c->buf.left(nl).trimmed();
                c->buf.remove(0, nl + 1);
                if (!line.isEmpty()) handle(c, line);
            }
            if (c->sock && c->buf.size() > kMaxLine) {
                log(QStringLiteral("plugin %1: request line too long, disconnecting").arg(who(c)));
                c->sock->abort();
            }
        });
        // Deferred: abort() can emit disconnected() synchronously inside readyRead.
        QObject::connect(s, &QLocalSocket::disconnected, g_server, [c] {
            QMetaObject::invokeMethod(g_server, [c] { drop(c); }, Qt::QueuedConnection);
        });
    }
}

} // namespace

QString socketPath() { return baseDir() + QStringLiteral("/magicplug.sock"); }

void start()
{
    if (g_server) return;
    QDir().mkpath(baseDir());
    const QString path = socketPath();
    QLocalServer::removeServer(path); // stale socket from a previous run
    g_server = new QLocalServer(QCoreApplication::instance());
    g_server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!g_server->listen(path)) {
        log(QStringLiteral("server: listen failed on %1: %2").arg(path, g_server->errorString()));
        return;
    }
    QObject::connect(g_server, &QLocalServer::newConnection, g_server, onConnection);
    log(QStringLiteral("server: listening on %1").arg(path));
}

void emitEvent(const QString &name, const QJsonObject &data)
{
    const QJsonObject msg{{QStringLiteral("event"), name}, {QStringLiteral("data"), data}};
    for (Client *c : std::as_const(g_clients))
        if (!c->plugin.isEmpty() && c->subs.contains(name)) send(c, msg);
}

} // namespace magicplug::server
