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
#include <QTimer>
#include <QRegularExpression>
#include <cmath>

#include <CoreFoundation/CoreFoundation.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace magicplug::server {
namespace {
void pollSelection();
void pollPlaybacks();
void pollChanges();
void pollExec();
void pollTimecode();
QJsonObject cueJson(int pb, int index);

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

// Events plugins can subscribe to (menu.triggered is always delivered to the item's owner).
const char *const kEventNames[] = {"cue.go", "playback.released", "playback.level", "stack.changed", "cues.changed",
                                   "programmer.changed", "selection.changed", "exec.changed", "window.front", "menu.triggered",
                                   "settings.changed", "plugins.changed", "timecode", "playback.timecode"};

// Events about one playback; "<event>:<n>" subscribes to playback n only (e.g. "playback.timecode:1").
const char *const kPlaybackEvents[] = {"cue.go", "playback.released", "playback.level", "stack.changed", "playback.timecode"};

// Permission a plugin needs for a method (manifest "permissions"). Methods not listed only read
// or concern the caller itself and are open to every plugin. Outside tools run by the user
// (mqctl, selftest, the Manager) are not plugins and are not restricted.
const QHash<QString, QString> &methodPermissions()
{
    static const QHash<QString, QString> map = [] {
        QHash<QString, QString> m;
        auto add = [&m](const char *perm, std::initializer_list<const char *> methods) {
            for (const char *x : methods) m.insert(QLatin1String(x), QLatin1String(perm));
        };
        add("playback.control", {"playback.go", "playback.release", "playback.level", "playback.jump", "fader.move",
                                  "playback.timecode.play", "playback.timecode.pause", "playback.timecode.set"});
        add("exec.control", {"exec.press", "exec.activate", "exec.release"});
        add("programmer", {"programmer.clear", "programmer.intensity", "programmer.attribute", "selection.add",
                           "selection.remove", "selection.clear", "selection.group"});
        add("cue.edit", {"cue.record", "cue.update", "cue.set", "cue.create", "stack.add", "stack.remove", "cue.delete",
                          "stack.timecode.set", "stack.steps.timecode", "stack.steps.times"});
        add("timecode", {"timecode.simulator", "timecode.play", "timecode.pause", "timecode.set", "timecode.generate"});
        add("remote.command", {"command"});
        add("ui", {"menu.add", "menu.remove"});
        add("app", {"app.quit", "ui.screenshot", "plugins.start", "plugins.stop", "plugins.restart", "plugins.reload",
                    "plugins.enable", "plugins.disable", "plugins.stopAll", "plugins.refresh", "debug.read"});
        return m;
    }();
    return map;
}

QString rgbHex(int rgb) { return QStringLiteral("#%1").arg(rgb & 0xffffff, 6, 16, QLatin1Char('0')).toUpper(); }

QJsonObject execGridJson(const native::ExecGrid &g)
{
    QJsonArray items;
    for (const native::ExecItem &e : g.items) {
        QJsonObject o{{QStringLiteral("item"), e.index + 1},
                      {QStringLiteral("row"), g.cols ? e.index / g.cols + 1 : 0},
                      {QStringLiteral("col"), g.cols ? e.index % g.cols + 1 : 0},
                      {QStringLiteral("height"), e.height},
                      {QStringLiteral("type"), e.type},
                      {QStringLiteral("label"), e.label},
                      {QStringLiteral("target"), e.target},
                      {QStringLiteral("name"), e.name},
                      {QStringLiteral("text"), e.text},
                      {QStringLiteral("active"), e.active},
                      {QStringLiteral("flash"), e.flash},
                      {QStringLiteral("solo"), e.solo},
                      {QStringLiteral("color"), rgbHex(e.colour)},
                      {QStringLiteral("baseColor"), rgbHex(e.baseColour)}};
        if (e.bitmap) o.insert(QStringLiteral("bitmap"), true);
        if (qEnvironmentVariableIntValue("MAGICPLUG_DEBUG") == 1) {
            o.insert(QStringLiteral("info"), QString::fromLatin1(e.info.toHex()));
            o.insert(QStringLiteral("raw"), QString::fromLatin1(e.raw.toHex()));
        }
        items << o;
    }
    return QJsonObject{{QStringLiteral("grid"), g.grid}, {QStringLiteral("exists"), g.exists}, {QStringLiteral("name"), g.name},
                       {QStringLiteral("cols"), g.cols}, {QStringLiteral("rows"), g.rows}, {QStringLiteral("items"), items}};
}

// MagicQ playback level 0..256 -> whole percent, as playback.get reports it.
int levelPercent(int raw) { return qRound(qBound(0, raw, 256) * 100.0 / 256.0); }

// MagicQ timecode (hundredths: h*360000 + m*6000 + s*100 + ff) as JSON, text as MagicQ shows it.
QJsonObject timecodeFields(int value)
{
    const int v = value < 0 ? -value : value;
    const int h = v / 360000, m = v % 360000 / 6000, sec = v % 6000 / 100, f = v % 100;
    const QString text = QStringLiteral("%1%2/%3/%4.%5").arg(value < 0 ? QStringLiteral("-") : QString())
                             .arg(h, 2, 10, QLatin1Char('0')).arg(m, 2, 10, QLatin1Char('0'))
                             .arg(sec, 2, 10, QLatin1Char('0')).arg(f, 2, 10, QLatin1Char('0'));
    const int sign = value < 0 ? -1 : 1;
    return QJsonObject{{QStringLiteral("value"), value}, {QStringLiteral("text"), text},
                       {QStringLiteral("hours"), sign * h}, {QStringLiteral("minutes"), sign * m},
                       {QStringLiteral("seconds"), sign * sec}, {QStringLiteral("frames"), sign * f}};
}
// Timecode from params: "value" (MagicQ hundredths) or "text" ("[-]hh/mm/ss.ff", ':' also accepted;
// shorter forms count from the right: "ss.ff", "mm/ss.ff", "ss").
bool parseTime(const QJsonValue &v, int *out);
bool parseTimecode(const QJsonObject &p, int *out)
{
    const QJsonValue v = p.value(QStringLiteral("value"));
    return parseTime(v.isUndefined() ? p.value(QStringLiteral("text")) : v, out);
}

// A time as a number (MagicQ hundredths) or a string ("[-]hh/mm/ss.ff", ':' also accepted; shorter forms
// count from the right: "ss.ff", "mm/ss.ff", "ss").
bool parseTime(const QJsonValue &v, int *out)
{
    if (v.isDouble()) {
        const double d = v.toDouble();
        if (d != std::floor(d) || std::abs(d) > 99 * 360000.0) return false;
        *out = int(d);
        return true;
    }
    if (!v.isString()) return false;
    QString t = v.toString().trimmed();
    if (t.isEmpty()) return false;
    const bool neg = t.startsWith(QLatin1Char('-'));
    if (neg) t.remove(0, 1);
    int frames = 0;
    if (const qsizetype dot = t.indexOf(QLatin1Char('.')); dot >= 0) {
        const QString f = t.mid(dot + 1);
        bool ok = false;
        frames = f.toInt(&ok);
        if (!ok || f.size() > 2 || frames > 99) return false;
        if (f.size() == 1) frames *= 10; // "1.5" = 1.50
        t.truncate(dot);
    }
    const QStringList parts = t.split(QRegularExpression(QStringLiteral("[/:]")));
    if (parts.size() > 3) return false;
    static const int unit[] = {100, 6000, 360000};
    long long value = frames;
    for (qsizetype i = 0; i < parts.size(); ++i) {
        bool ok = false;
        const int n = parts[parts.size() - 1 - i].toInt(&ok);
        if (!ok || n < 0 || (i < 2 && parts.size() > i + 1 && n > 59)) return false;
        value += (long long)n * unit[i];
    }
    if (value > 99LL * 360000) return false;
    *out = int(neg ? -value : value);
    return true;
}

QJsonObject timecodeJson(const native::Timecode &t)
{
    QJsonObject o = timecodeFields(t.value);
    o.insert(QStringLiteral("simulator"), t.simulator);
    o.insert(QStringLiteral("running"), t.running);
    if (t.generatePlayback) o.insert(QStringLiteral("generatePlayback"), t.generatePlayback);
    return o;
}
QJsonObject playbackTimecodeJson(const native::PlaybackTimecode &t)
{
    QJsonObject o = timecodeFields(t.value);
    o.insert(QStringLiteral("playback"), t.playback);
    o.insert(QStringLiteral("stopped"), t.stopped);
    return o;
}

// A name subscribe accepts: a known event, or a per-playback event scoped to one playback ("cue.go:3").
bool validEvent(const QString &name)
{
    for (const char *e : kEventNames)
        if (name == QLatin1String(e)) return true;
    const qsizetype colon = name.indexOf(QLatin1Char(':'));
    if (colon < 0) return false;
    bool ok = false;
    const int pb = name.mid(colon + 1).toInt(&ok);
    if (!ok || pb < 1 || pb > native::kPlaybacks) return false;
    for (const char *e : kPlaybackEvents)
        if (QStringView(name).left(colon) == QLatin1String(e)) return true;
    return false;
}

QJsonArray eventNames()
{
    QJsonArray a;
    for (const char *e : kEventNames) a << QLatin1String(e);
    return a;
}

struct Client {
    QPointer<QLocalSocket> sock;
    QByteArray buf;
    QString plugin;               // set by hello (the manifest id for plugins we launched)
    QString id;                   // plugin id if the peer is a plugin we launched, else empty (outside tool)
    QSet<QString> perms;          // that plugin's permissions
    pid_t pid = 0;
    QSet<QString> subs;        // subscribed events
    QHash<QString, QPointer<QAction>> menu; // id -> action this plugin added
    double tokens = kActionBurst;
    QElapsedTimer refill;
    double levelTokens = 120;     // playback.level: own budget (effects send many updates)
    QElapsedTimer levelRefill;
};

// Attribute numbers from the MagicQ manual ("ChamSys Remote Protocol" → "Attribute Numbers").
// 24 and 25 are undocumented; they are still accepted as plain numbers.
struct AttrName { const char *name; int num; };
const AttrName kAttributes[] = {
    {"Intensity", 0},
    {"Intensity Mode", 1},
    {"Shutter", 2},
    {"Iris", 3},
    {"Pan", 4},
    {"Tilt", 5},
    {"Col1", 6},
    {"Col2", 7},
    {"Gobo1", 8},
    {"Gobo2", 9},
    {"Rotate1", 10},
    {"Rotate2", 11},
    {"Focus", 12},
    {"Zoom", 13},
    {"FX1", 14},
    {"FX2", 15},
    {"Cyan", 16},
    {"Magenta", 17},
    {"Yellow", 18},
    {"Col mix", 19},
    {"Cont1", 20},
    {"Cont2", 21},
    {"Macro1", 22},
    {"Macro2", 23},
    {"Col3", 26},
    {"Col4", 27},
    {"Gobo3", 28},
    {"Gobo4", 29},
    {"Rotate3", 30},
    {"Rotate4", 31},
    {"Frost1", 32},
    {"Frost2", 33},
    {"FX3", 34},
    {"FX4", 35},
    {"FX5", 36},
    {"FX6", 37},
    {"FX7", 38},
    {"FX8", 39},
    {"Cont3", 40},
    {"Cont4", 41},
    {"Cont5", 42},
    {"Cont6", 43},
    {"Cont7", 44},
    {"Cont8", 45},
    {"Pos1", 46},
    {"Pos2", 47},
    {"Pos3", 48},
    {"Pos4", 49},
    {"Pos5", 50},
    {"Pos6", 51},
};

const char *attributeName(int num)
{
    for (const AttrName &a : kAttributes)
        if (a.num == num) return a.name;
    return nullptr;
}

// "pan", "Col mix", "colmix", "col_mix" and "19" all resolve; -1 if unknown.
int attributeNumber(const QJsonValue &v)
{
    if (v.isDouble()) return v.toInt(-1);
    auto norm = [](QString s) { return s.remove(QLatin1Char(' ')).remove(QLatin1Char('_')).remove(QLatin1Char('-')).toLower(); };
    const QString want = norm(v.toString());
    bool isNum = false;
    const int n = want.toInt(&isNum);
    if (isNum) return n;
    for (const AttrName &a : kAttributes)
        if (norm(QString::fromLatin1(a.name)) == want) return a.num;
    return -1;
}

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

// playback.level budget: 100/s sustained, burst 120 (enough for a 60 fps effect on one playback).
bool takeLevelToken(Client *c)
{
    if (!c->levelRefill.isValid()) c->levelRefill.start();
    c->levelTokens = qMin(120.0, c->levelTokens + c->levelRefill.restart() / 1000.0 * 100.0);
    if (c->levelTokens < 1.0) return false;
    c->levelTokens -= 1.0;
    return true;
}

// ---- recording ----
QList<double> stackIds(int pb, bool *hasStack = nullptr)
{
    QList<double> ids;
    const native::CueInfo first = native::cueInfo(pb - 1, 0); // cueInfo is 0-based
    if (hasStack) *hasStack = first.ok;
    for (int i = 0; i < first.count && i < 2000; ++i) ids << native::cueInfo(pb - 1, i).id;
    return ids;
}

bool sameCue(double a, double b) { return qAbs(a - b) < 0.0005; }
bool hasCue(const QList<double> &ids, double id)
{
    for (double d : ids)
        if (sameCue(d, id)) return true;
    return false;
}

// Id of the playback's current cue, or -1 if it isn't active / has no stack.
double currentCueId(int pb)
{
    native::PlaybackFrame f;
    if (!native::readPlaybackFrame(&f) || !f.active[pb - 1]) return -1;
    const native::CueInfo ci = native::cueInfo(pb - 1, f.cue[pb - 1]);
    return (ci.ok && ci.index >= 0) ? ci.id : -1;
}

// {head, values: [{attr, name, value, fine?}]} grouped by head, keeping order (programmer.get, cue.get).
QJsonArray headsJson(const QList<native::ProgValue> &vals)
{
    // Group by head, keeping programmer order.
    QList<int> order;
    QHash<int, QJsonArray> byHead;
    for (const native::ProgValue &v : vals) {
        if (!byHead.contains(v.head)) order << v.head;
        QJsonObject o{{QStringLiteral("attr"), v.attr}, {QStringLiteral("value"), v.value}};
        if (v.fine >= 0) o.insert(QStringLiteral("fine"), v.fine);
        if (v.isFine) o.insert(QStringLiteral("isFine"), true);
        if (const char *n = attributeName(v.attr)) o.insert(QStringLiteral("name"), QString::fromLatin1(n));
        byHead[v.head] << o;
    }
    QJsonArray heads;
    for (int h : order) heads << QJsonObject{{QStringLiteral("head"), h}, {QStringLiteral("values"), byHead.value(h)}};
    return heads;
}

QString pbError(native::PbResult r)
{
    switch (r) {
    case native::PbResult::NotAllowed: return QStringLiteral("only playbacks 1..%1 can be controlled").arg(native::kControllablePlaybacks);
    case native::PbResult::NoStack: return QStringLiteral("playback has no cue stack");
    case native::PbResult::NotActive: return QStringLiteral("playback is not active");
    case native::PbResult::BadCue: return QStringLiteral("no such cue in this stack");
    case native::PbResult::Locked: return QStringLiteral("console is locked");
    case native::PbResult::Refused: return QStringLiteral("MagicQ did not record");
    case native::PbResult::ExternalTimecode: return QStringLiteral("cue stack is set to External timecode");
    case native::PbResult::OutOfOrder: return QStringLiteral("timecode steps would be out of order (each Tc step must be later than the one before)");
    case native::PbResult::SimulatorOff: return QStringLiteral("the Timecode Simulator is off (timecode.simulator on:true)");
    default: return native::status();
    }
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

QString pluginParam(const QJsonObject &p)
{
    return p.value(QStringLiteral("id")).toString(p.value(QStringLiteral("name")).toString());
}

void dispatch(Client *c, const QByteArray &line);
void handle(Client *c, const QByteArray &line)
{
    dispatch(c, line);
    crash::end();
}

void dispatch(Client *c, const QByteArray &line)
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
        if (plugin.isEmpty() && c->id.isEmpty()) return fail(c, id, InvalidParams, QStringLiteral("params.plugin (string) required"));
        if (api != kApiVersion)
            return fail(c, id, ApiMismatch, QStringLiteral("api %1 not supported (server api %2)").arg(api).arg(kApiVersion));
        if (!c->id.isEmpty() && plugin != c->id && !plugin.isEmpty())
            log(QStringLiteral("plugin %1 says hello as \"%2\"; using its manifest id").arg(c->id, plugin));
        c->plugin = c->id.isEmpty() ? plugin : c->id;
        log(QStringLiteral("plugin connected: %1%2").arg(c->plugin, c->id.isEmpty() ? QStringLiteral(" (outside tool, pid %1)").arg(c->pid) : QString()));
        QStringList perms(c->perms.cbegin(), c->perms.cend());
        perms.sort();
        return reply(c, id, QJsonObject{
            {QStringLiteral("plugin"), c->plugin},
            {QStringLiteral("launched"), !c->id.isEmpty()},
            {QStringLiteral("permissions"), c->id.isEmpty() ? QJsonValue(QStringLiteral("all")) : QJsonValue(QJsonArray::fromStringList(perms))},
            {QStringLiteral("safeMode"), plugins::safeMode()},
            {QStringLiteral("api"), kApiVersion},
            {QStringLiteral("magicplug"), QStringLiteral(MAGICPLUG_VERSION)},
            {QStringLiteral("magicq"), magicqVersion()},
            {QStringLiteral("native"), native::status()},
            {QStringLiteral("methods"), QJsonArray{QStringLiteral("command"), QStringLiteral("programmer.clear"),
                                                   QStringLiteral("programmer.intensity"), QStringLiteral("programmer.attribute"),
                                                   QStringLiteral("selection.add"), QStringLiteral("selection.remove"),
                                                   QStringLiteral("selection.clear"), QStringLiteral("selection.group"),
                                                   QStringLiteral("patch.heads"), QStringLiteral("attributes.list"), QStringLiteral("selection.get"), QStringLiteral("programmer.get"), QStringLiteral("playback.get"), QStringLiteral("timecode.get"), QStringLiteral("playback.go"), QStringLiteral("playback.release"),
                                                   QStringLiteral("playback.level"), QStringLiteral("playback.jump"), QStringLiteral("playback.timecode.play"), QStringLiteral("playback.timecode.pause"), QStringLiteral("playback.timecode.set"), QStringLiteral("timecode.simulator"), QStringLiteral("timecode.play"), QStringLiteral("timecode.pause"), QStringLiteral("timecode.set"), QStringLiteral("timecode.generate"), QStringLiteral("stack.timecode.get"), QStringLiteral("stack.timecode.set"), QStringLiteral("stack.steps"), QStringLiteral("stack.steps.timecode"), QStringLiteral("stack.steps.times"), QStringLiteral("stack.tracks"), QStringLiteral("fader.move"), QStringLiteral("ui.screenshot"), QStringLiteral("app.quit"), QStringLiteral("cue.record"), QStringLiteral("cue.update"), QStringLiteral("cue.set"), QStringLiteral("cue.get"), QStringLiteral("cue.create"), QStringLiteral("stack.add"), QStringLiteral("stack.remove"), QStringLiteral("cue.delete"), QStringLiteral("exec.get"), QStringLiteral("exec.press"), QStringLiteral("exec.activate"), QStringLiteral("exec.release"), QStringLiteral("plugins.list"),
                                                   QStringLiteral("plugins.start"), QStringLiteral("plugins.stop"), QStringLiteral("plugins.restart"), QStringLiteral("plugins.reload"),
                                                   QStringLiteral("plugins.enable"), QStringLiteral("plugins.disable"), QStringLiteral("plugins.stopAll"), QStringLiteral("plugins.refresh"),
                                                   QStringLiteral("settings.get"), QStringLiteral("settings.set"),
                                                   QStringLiteral("subscribe"), QStringLiteral("unsubscribe"),
                                                   QStringLiteral("menu.add"), QStringLiteral("menu.remove"),
                                                   QStringLiteral("log"), QStringLiteral("ping")}},
            {QStringLiteral("events"), eventNames()},
        });
    }
    if (c->plugin.isEmpty()) return fail(c, id, HelloRequired, QStringLiteral("send hello first"));

    // Plugins we launched: check the manifest's permissions. Stopping/restarting yourself is allowed.
    if (!c->id.isEmpty()) {
        const QString need = methodPermissions().value(method);
        const bool self = method.startsWith(QLatin1String("plugins.")) && pluginParam(p) == c->id
                          && (method == QLatin1String("plugins.stop") || method == QLatin1String("plugins.restart"));
        if (!need.isEmpty() && !c->perms.contains(need) && !self)
            return fail(c, id, NotPermitted, QStringLiteral("%1 needs the \"%2\" permission (add it to \"permissions\" in manifest.json)").arg(method, need));
        crash::begin(c->id, method);
    }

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

    if (method == QLatin1String("debug.read")) { // MAGICPLUG_DEBUG=1 only
        QString err;
        const QByteArray b = native::debugRead(p.value(QStringLiteral("base")).toString().toULongLong(nullptr, 0),
                                               p.value(QStringLiteral("deref")).toBool(),
                                               p.value(QStringLiteral("offset")).toInteger(0),
                                               p.value(QStringLiteral("len")).toInt(16), &err);
        if (!err.isEmpty()) return fail(c, id, NotPermitted, err);
        return reply(c, id, QJsonObject{{QStringLiteral("hex"), QString::fromLatin1(b.toHex())}});
    }
    if (method == QLatin1String("attributes.list")) {
        QJsonArray list;
        for (const AttrName &a : kAttributes)
            list << QJsonObject{{QStringLiteral("name"), QString::fromLatin1(a.name)}, {QStringLiteral("num"), a.num}};
        return reply(c, id, QJsonObject{{QStringLiteral("attributes"), list}});
    }
    if (method == QLatin1String("patch.heads")) {
        QJsonArray list;
        for (const native::HeadInfo &h : native::heads())
            list << QJsonObject{{QStringLiteral("number"), h.number}, {QStringLiteral("name"), h.name},
                                {QStringLiteral("personality"), h.personality}, {QStringLiteral("channels"), h.channels}};
        return reply(c, id, QJsonObject{{QStringLiteral("heads"), list}});
    }
    // ---- development helpers: screenshots and plugin control ----
    if (method == QLatin1String("ui.screenshot")) {
        QString err;
        const QString path = takeScreenshot(&err);
        if (path.isEmpty()) return fail(c, id, Unavailable, err);
        return reply(c, id, QJsonObject{{QStringLiteral("path"), path}});
    }
    if (method == QLatin1String("app.quit")) {
        QTimer::singleShot(0, g_server, [] { requestQuit(); }); // answer first
        return reply(c, id, QJsonObject{});
    }
    if (method == QLatin1String("plugins.list"))
        return reply(c, id, QJsonObject{{QStringLiteral("plugins"), plugins::list()}});
    if (method == QLatin1String("plugins.reload")) {
        // Deferred: reloading may stop the caller itself; answer first.
        QTimer::singleShot(0, g_server, [] { plugins::reload(); });
        return reply(c, id, QJsonObject{});
    }
    if (method == QLatin1String("plugins.refresh")) { // the Manager installed, updated or removed one plugin
        const QString target = pluginParam(p);
        if (target == c->plugin) return fail(c, id, InvalidParams, QStringLiteral("a plugin cannot refresh itself"));
        QString err;
        if (!plugins::refresh(target, &err)) return fail(c, id, InvalidParams, err);
        return reply(c, id, QJsonObject{});
    }
    if (method == QLatin1String("plugins.stopAll")) {
        QTimer::singleShot(0, g_server, [] { plugins::stopAll(); }); // may stop the caller; answer first
        return reply(c, id, QJsonObject{});
    }
    if (method == QLatin1String("settings.get") || method == QLatin1String("settings.set")) {
        // Own settings; outside tools (the Manager) name the plugin.
        const QString target = c->id.isEmpty() ? p.value(QStringLiteral("plugin")).toString(c->plugin) : c->id;
        if (method == QLatin1String("settings.get"))
            return reply(c, id, QJsonObject{{QStringLiteral("plugin"), target}, {QStringLiteral("values"), plugins::settings(target)},
                                            {QStringLiteral("schema"), plugins::settingsSchema(target)}});
        QString err;
        if (!plugins::setSettings(target, p.value(QStringLiteral("values")).toObject(), &err)) return fail(c, id, InvalidParams, err);
        return reply(c, id, QJsonObject{{QStringLiteral("values"), plugins::settings(target)}});
    }
    if (method == QLatin1String("plugins.start") || method == QLatin1String("plugins.stop")
        || method == QLatin1String("plugins.restart") || method == QLatin1String("plugins.enable")
        || method == QLatin1String("plugins.disable")) {
        const QString name = pluginParam(p);
        const QString action = method.mid(8);
        if (name.isEmpty()) return fail(c, id, InvalidParams, QStringLiteral("need id"));
        if (name == c->plugin) { // stopping yourself: reply first, act after
            QTimer::singleShot(0, g_server, [name, action] { QString e; plugins::control(name, action, &e); });
            return reply(c, id, QJsonObject{});
        }
        QString err;
        if (!plugins::control(name, action, &err)) return fail(c, id, InvalidParams, err);
        return reply(c, id, QJsonObject{});
    }

    if (method == QLatin1String("cue.record") || method == QLatin1String("cue.update")) {
        const bool update = method == QLatin1String("cue.update");
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        if (pb < 1 || pb > native::kControllablePlaybacks)
            return fail(c, id, NotPermitted, QStringLiteral("only playbacks 1..%1 can be recorded to").arg(native::kControllablePlaybacks));
        native::RecordMode mode = native::RecordMode::New;
        const QString ms = update ? QStringLiteral("merge") : p.value(QStringLiteral("mode")).toString(QStringLiteral("new"));
        if (ms == QLatin1String("new")) mode = native::RecordMode::New;
        else if (ms == QLatin1String("replace")) mode = native::RecordMode::Replace;
        else if (ms == QLatin1String("merge")) mode = native::RecordMode::Merge;
        else if (ms == QLatin1String("remove")) mode = native::RecordMode::Remove;
        else return fail(c, id, InvalidParams, QStringLiteral("mode: new, replace, merge or remove"));
        double cue = 0;
        if (!update && p.contains(QStringLiteral("cue"))) {
            const QJsonValue cv = p.value(QStringLiteral("cue"));
            if (!cv.isDouble() || cv.toDouble() <= 0 || cv.toDouble() >= 10000)
                return fail(c, id, InvalidParams, QStringLiteral("cue: a cue id such as 3 or 2.5"));
            cue = cv.toDouble();
        }
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many requests"));
        bool hasStack = false;
        const QList<double> before = stackIds(pb, &hasStack);
        if (mode != native::RecordMode::New) {
            if (cue == 0) {
                cue = currentCueId(pb);
                if (cue < 0)
                    return fail(c, id, InvalidParams, update ? pbError(native::PbResult::NotActive)
                                                            : QStringLiteral("give a cue id, or activate the playback to use its current cue"));
            }
            if (!hasCue(before, cue)) return fail(c, id, InvalidParams, pbError(native::PbResult::BadCue));
            if (update && native::programmer().isEmpty())
                return fail(c, id, InvalidParams, QStringLiteral("programmer is empty, nothing to update"));
        } else if (cue > 0 && hasCue(before, cue)) {
            return fail(c, id, InvalidParams, QStringLiteral("cue %1 already exists (use mode replace or merge)").arg(cue));
        }
        log(QStringLiteral("plugin %1: %2 playback %3 mode %4 cue %5").arg(who(c), method).arg(pb).arg(ms).arg(cue));
        const native::RecordResult r = native::recordCue(pb, mode, cue);
        if (r.result == native::PbResult::Locked) return fail(c, id, NotPermitted, pbError(r.result));
        if (r.result == native::PbResult::Refused)
            return fail(c, id, InvalidParams, r.message.isEmpty() ? pbError(r.result) : r.message);
        if (r.result != native::PbResult::Ok) return fail(c, id, Unavailable, native::status());
        const QList<double> after = stackIds(pb);
        QJsonArray added;
        for (double d : after)
            if (!hasCue(before, d)) added << d;
        QJsonObject res{{QStringLiteral("cues"), after.size()}, {QStringLiteral("added"), added}};
        if (cue > 0) res.insert(QStringLiteral("cue"), cue);
        if (!r.message.isEmpty()) res.insert(QStringLiteral("message"), r.message);
        return reply(c, id, res);
    }
    if (method == QLatin1String("cue.create")) {
        const QString name = p.value(QStringLiteral("name")).toString();
        if (name.size() > 15 || !QRegularExpression(QStringLiteral("^[\\x20-\\x7e]*$")).match(name).hasMatch())
            return fail(c, id, InvalidParams, QStringLiteral("name: up to 15 plain ASCII characters"));
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many requests"));
        native::PbResult r;
        const int q = native::createCue(name, &r);
        if (r == native::PbResult::Locked) return fail(c, id, NotPermitted, pbError(r));
        if (r == native::PbResult::Refused) return fail(c, id, Unavailable, QStringLiteral("MagicQ could not create a cue (no free cue numbers or out of memory)"));
        if (r != native::PbResult::Ok) return fail(c, id, Unavailable, native::status());
        log(QStringLiteral("plugin %1: cue.create Q%2 \"%3\"").arg(who(c)).arg(q).arg(name));
        return reply(c, id, QJsonObject{{QStringLiteral("q"), q}});
    }
    if (method == QLatin1String("stack.add")) {
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        const int q = p.value(QStringLiteral("q")).toInt(0);
        if (pb < 1 || pb > native::kControllablePlaybacks)
            return fail(c, id, NotPermitted, QStringLiteral("only playbacks 1..%1 can be changed").arg(native::kControllablePlaybacks));
        if (q <= 0) return fail(c, id, InvalidParams, QStringLiteral("q: the cue store number (from cue.create)"));
        double cue = 0;
        if (p.contains(QStringLiteral("cue"))) {
            const QJsonValue cv = p.value(QStringLiteral("cue"));
            if (!cv.isDouble() || cv.toDouble() <= 0 || cv.toDouble() >= 10000)
                return fail(c, id, InvalidParams, QStringLiteral("cue: a cue id such as 3 or 2.5 (omit for the next one)"));
            cue = cv.toDouble();
        }
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many requests"));
        const QList<double> before = stackIds(pb);
        if (cue > 0 && hasCue(before, cue))
            return fail(c, id, InvalidParams, QStringLiteral("cue %1 already exists on playback %2").arg(cue).arg(pb));
        const native::PbResult r = native::attachCue(pb, q, cue);
        if (r == native::PbResult::BadCue) return fail(c, id, InvalidParams, QStringLiteral("no cue Q%1 in the cue store").arg(q));
        if (r == native::PbResult::Locked) return fail(c, id, NotPermitted, pbError(r));
        if (r == native::PbResult::Refused) return fail(c, id, InvalidParams, QStringLiteral("MagicQ did not add the cue"));
        if (r != native::PbResult::Ok) return fail(c, id, Unavailable, native::status());
        const QList<double> after = stackIds(pb);
        QJsonValue added;
        for (double d : after)
            if (!hasCue(before, d)) added = d;
        log(QStringLiteral("plugin %1: stack.add Q%2 to PB%3 as cue %4").arg(who(c)).arg(q).arg(pb).arg(added.toDouble()));
        return reply(c, id, QJsonObject{{QStringLiteral("cue"), added}, {QStringLiteral("cues"), after.size()}});
    }
    if (method == QLatin1String("stack.remove")) {
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        const QJsonValue cv = p.value(QStringLiteral("cue"));
        if (pb < 1 || pb > native::kControllablePlaybacks)
            return fail(c, id, NotPermitted, QStringLiteral("only playbacks 1..%1 can be changed").arg(native::kControllablePlaybacks));
        if (!cv.isDouble() || cv.toDouble() <= 0) return fail(c, id, InvalidParams, QStringLiteral("cue: the cue id to remove"));
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many requests"));
        int q = 0;
        const native::PbResult r = native::removeStep(pb, cv.toDouble(), &q);
        if (r == native::PbResult::BadCue || r == native::PbResult::NoStack) return fail(c, id, InvalidParams, pbError(r));
        if (r == native::PbResult::Locked) return fail(c, id, NotPermitted, pbError(r));
        if (r != native::PbResult::Ok) return fail(c, id, Unavailable, r == native::PbResult::Refused ? QStringLiteral("MagicQ did not remove the cue") : native::status());
        log(QStringLiteral("plugin %1: stack.remove PB%2 cue %3 (Q%4 kept in the cue store)").arg(who(c)).arg(pb).arg(cv.toDouble()).arg(q));
        return reply(c, id, QJsonObject{{QStringLiteral("q"), q}, {QStringLiteral("cues"), stackIds(pb).size()}});
    }
    if (method == QLatin1String("cue.delete")) {
        const int q = p.value(QStringLiteral("q")).toInt(0);
        if (q <= 0) return fail(c, id, InvalidParams, QStringLiteral("q: the cue store number"));
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many requests"));
        const native::PbResult r = native::deleteCue(q);
        if (r == native::PbResult::BadCue) return fail(c, id, InvalidParams, QStringLiteral("no cue Q%1 in the cue store").arg(q));
        if (r == native::PbResult::Refused)
            return fail(c, id, InvalidParams, QStringLiteral("cue Q%1 is still used by a cue stack or FX (remove it from the stack first)").arg(q));
        if (r == native::PbResult::Locked) return fail(c, id, NotPermitted, pbError(r));
        if (r != native::PbResult::Ok) return fail(c, id, Unavailable, native::status());
        log(QStringLiteral("plugin %1: cue.delete Q%2").arg(who(c)).arg(q));
        return reply(c, id, QJsonObject{});
    }
    if (method == QLatin1String("exec.get")) {
        const int grid = p.value(QStringLiteral("grid")).toInt(1);
        if (grid < 1 || grid > 100) return fail(c, id, InvalidParams, QStringLiteral("grid: 1..100"));
        native::ExecGrid g;
        if (!native::execGrid(grid, &g)) return fail(c, id, Unavailable, native::status());
        return reply(c, id, execGridJson(g));
    }
    if (method == QLatin1String("exec.press") || method == QLatin1String("exec.activate") || method == QLatin1String("exec.release")) {
        const int grid = p.value(QStringLiteral("grid")).toInt(0);
        const int item = p.value(QStringLiteral("item")).toInt(0);
        if (grid < 1 || grid > 100 || item < 1) return fail(c, id, InvalidParams, QStringLiteral("grid: 1..100, item: 1.."));
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
        const bool down = p.value(QStringLiteral("down")).toBool(true);
        const native::ExecAction a = method == QLatin1String("exec.press")      ? (down ? native::ExecAction::Down : native::ExecAction::Up)
                                     : method == QLatin1String("exec.activate") ? native::ExecAction::Activate
                                                                                : native::ExecAction::Release;
        const native::PbResult r = native::execPress(grid, item - 1, a);
        if (r == native::PbResult::NoStack) return fail(c, id, InvalidParams, QStringLiteral("no exec grid %1").arg(grid));
        if (r == native::PbResult::BadCue) return fail(c, id, InvalidParams, QStringLiteral("grid %1 has no item %2").arg(grid).arg(item));
        if (r == native::PbResult::Locked) return fail(c, id, NotPermitted, pbError(r));
        if (r != native::PbResult::Ok) return fail(c, id, Unavailable, native::status());
        return reply(c, id, QJsonObject{});
    }
    if (method == QLatin1String("cue.get")) {
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        const QJsonValue cv = p.value(QStringLiteral("cue"));
        const int q = p.value(QStringLiteral("q")).toInt(0);
        if (q <= 0 && (pb < 1 || pb > native::kPlaybacks || !cv.isDouble()))
            return fail(c, id, InvalidParams, QStringLiteral("give q, or playback (1..%1) and cue id").arg(native::kPlaybacks));
        native::PbResult r;
        const QList<native::ProgValue> vals = q > 0 ? native::cueValuesQ(q, &r) : native::cueValues(pb, cv.toDouble(), &r);
        if (r == native::PbResult::Ok)
            return reply(c, id, QJsonObject{{QStringLiteral("q"), q > 0 ? q : native::cueQ(pb, cv.toDouble())},
                                            {QStringLiteral("heads"), headsJson(vals)}});
        if (r == native::PbResult::BadCue && q > 0) return fail(c, id, InvalidParams, QStringLiteral("no cue Q%1 in the cue store").arg(q));
        if (r == native::PbResult::BadCue || r == native::PbResult::NoStack) return fail(c, id, InvalidParams, pbError(r));
        return fail(c, id, Unavailable, native::status());
    }
    if (method == QLatin1String("cue.set")) {
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        const int q = p.value(QStringLiteral("q")).toInt(0);
        const QJsonValue cv = p.value(QStringLiteral("cue"));
        if (q <= 0) {
            if (pb < 1 || pb > native::kControllablePlaybacks)
                return fail(c, id, NotPermitted, QStringLiteral("only cues on playbacks 1..%1 can be edited (or give q)").arg(native::kControllablePlaybacks));
            if (!cv.isDouble() || cv.toDouble() <= 0) return fail(c, id, InvalidParams, QStringLiteral("cue: the cue id, e.g. 1 or 2.5"));
        }
        const QJsonArray arr = p.value(QStringLiteral("values")).toArray();
        if (arr.isEmpty() || arr.size() > 4096) return fail(c, id, InvalidParams, QStringLiteral("values: 1..4096 of {head, attr, value, fine?}"));
        QList<native::CueValue> vals;
        for (const QJsonValue &e : arr) {
            const QJsonObject o = e.toObject();
            native::CueValue v;
            v.head = o.value(QStringLiteral("head")).toInt(0);
            v.attr = attributeNumber(o.value(QStringLiteral("attr")));
            const QJsonValue val = o.value(QStringLiteral("value"));
            const QJsonValue fine = o.value(QStringLiteral("fine"));
            if (v.head < 1 || v.attr < 0 || !val.isDouble() || val.toInt(-1) < 0 || val.toInt(-1) > 255
                || (!fine.isUndefined() && (fine.toInt(-1) < 0 || fine.toInt(-1) > 255)))
                return fail(c, id, InvalidParams, QStringLiteral("each value needs head (number), attr (name or number), value 0..255, optional fine 0..255"));
            v.value = val.toInt();
            v.fine = fine.isUndefined() ? -1 : fine.toInt();
            vals << v;
        }
        if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many requests"));
        const native::CueEditResult r = q > 0 ? native::setCueValuesQ(q, vals) : native::setCueValues(pb, cv.toDouble(), vals);
        if (r.result == native::PbResult::Ok) {
            log(QStringLiteral("plugin %1: cue.set %2: %3 channel value(s)").arg(who(c),
                q > 0 ? QStringLiteral("Q%1").arg(q) : QStringLiteral("PB%1 cue %2").arg(pb).arg(cv.toDouble())).arg(r.written));
            return reply(c, id, QJsonObject{{QStringLiteral("written"), r.written}});
        }
        if (r.result == native::PbResult::Locked) return fail(c, id, NotPermitted, pbError(r.result));
        if (r.result == native::PbResult::NotAllowed) return fail(c, id, NotPermitted, r.error.isEmpty() ? pbError(r.result) : r.error);
        if (r.result == native::PbResult::BadCue || r.result == native::PbResult::NoStack)
            return fail(c, id, InvalidParams, r.error.isEmpty() ? pbError(r.result) : r.error);
        return fail(c, id, Unavailable, r.error.isEmpty() ? native::status() : r.error);
    }
    if (method == QLatin1String("fader.move")) {
        const int fader = p.value(QStringLiteral("fader")).toInt(0);
        const QJsonValue lv = p.value(QStringLiteral("level"));
        if (!lv.isDouble() || lv.toDouble() < 0 || lv.toDouble() > 100)
            return fail(c, id, InvalidParams, QStringLiteral("level: 0..100 (percent)"));
        if (!takeLevelToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many level updates per second"));
        const native::PbResult r = native::faderMove(fader, lv.toDouble());
        if (r == native::PbResult::NotAllowed)
            return fail(c, id, NotPermitted, QStringLiteral("only faders 1..%1 can be moved").arg(native::kControllablePlaybacks));
        if (r == native::PbResult::Locked) return fail(c, id, NotPermitted, pbError(r));
        if (r != native::PbResult::Ok) return fail(c, id, Unavailable, native::status());
        return reply(c, id, QJsonObject{{QStringLiteral("position"), native::faderPosition(fader)}});
    }

    // ---- playback control (1..kControllablePlaybacks) ----
    if (method.startsWith(QLatin1String("playback.")) && method != QLatin1String("playback.get")) {
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        native::PbResult r;
        if (method == QLatin1String("playback.level")) {
            const QJsonValue lv = p.value(QStringLiteral("level"));
            if (!lv.isDouble() || lv.toDouble() < 0 || lv.toDouble() > 100)
                return fail(c, id, InvalidParams, QStringLiteral("level: 0..100 (percent)"));
            if (!takeLevelToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many level updates per second"));
            r = native::playbackLevel(pb, lv.toDouble());
        } else if (method == QLatin1String("playback.go") || method == QLatin1String("playback.release")
                   || method == QLatin1String("playback.jump")) {
            int index = -1;
            if (method == QLatin1String("playback.jump")) {
                if (p.contains(QStringLiteral("index"))) index = p.value(QStringLiteral("index")).toInt(-1);
                else if (p.value(QStringLiteral("cue")).isDouble()) index = native::cueIndexById(pb, p.value(QStringLiteral("cue")).toDouble());
                else return fail(c, id, InvalidParams, QStringLiteral("need cue (id as shown) or index (0-based)"));
                if (index < 0) return fail(c, id, InvalidParams, pbError(native::PbResult::BadCue));
            }
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = method == QLatin1String("playback.go")        ? native::playbackGo(pb)
                : method == QLatin1String("playback.release") ? native::playbackRelease(pb)
                                                              : native::playbackJump(pb, index);
        } else if (method == QLatin1String("playback.timecode.play") || method == QLatin1String("playback.timecode.pause")) {
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::playbackTimecodeControl(pb, method.endsWith(QLatin1String("play")) ? native::TimecodeAction::Play
                                                                                           : native::TimecodeAction::Pause);
        } else if (method == QLatin1String("playback.timecode.set")) {
            int value = 0;
            if (!parseTimecode(p, &value))
                return fail(c, id, InvalidParams, QStringLiteral("need value (hundredths, as events report it) or text (\"hh/mm/ss.ff\" or \"hh:mm:ss.ff\")"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::playbackTimecodeSet(pb, value);
        } else {
            return fail(c, id, MethodNotFound, QStringLiteral("unknown method"));
        }
        if (r == native::PbResult::Ok) return reply(c, id, QJsonObject{});
        return fail(c, id, r == native::PbResult::Unavailable ? Unavailable
                         : r == native::PbResult::NotAllowed ? NotPermitted : InvalidParams, pbError(r));
    }

    if (method == QLatin1String("timecode.simulator") || method == QLatin1String("timecode.play")
        || method == QLatin1String("timecode.pause") || method == QLatin1String("timecode.set")
        || method == QLatin1String("timecode.generate")) {
        native::PbResult r;
        if (method == QLatin1String("timecode.simulator")) {
            const QJsonValue on = p.value(QStringLiteral("on"));
            if (!on.isBool()) return fail(c, id, InvalidParams, QStringLiteral("on: true or false"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::timecodeSimulator(on.toBool());
        } else if (method == QLatin1String("timecode.play") || method == QLatin1String("timecode.pause")) {
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::timecodeRun(method == QLatin1String("timecode.play"));
        } else if (method == QLatin1String("timecode.set")) {
            int value = 0;
            if (!parseTimecode(p, &value))
                return fail(c, id, InvalidParams, QStringLiteral("need value (hundredths) or text (\"hh/mm/ss.ff\" or \"hh:mm:ss.ff\")"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::timecodeSet(value);
        } else {
            const QString mode = p.value(QStringLiteral("mode")).toString();
            int value = 0;
            const bool hasValue = p.contains(QStringLiteral("value")) || p.contains(QStringLiteral("text"));
            if (hasValue && (mode != QLatin1String("on") || !parseTimecode(p, &value)))
                return fail(c, id, InvalidParams, QStringLiteral("value/text: only with mode \"on\", hundredths or \"hh/mm/ss.ff\""));
            native::GenerateMode m;
            if (mode == QLatin1String("off")) m = native::GenerateMode::Off;
            else if (mode == QLatin1String("on")) m = native::GenerateMode::On;
            else if (mode == QLatin1String("playback")) m = native::GenerateMode::Playback;
            else return fail(c, id, InvalidParams, QStringLiteral("mode: \"off\", \"on\" or \"playback\""));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::timecodeGenerate(m, p.value(QStringLiteral("playback")).toInt(0), hasValue, value);
        }
        if (r == native::PbResult::Ok) return reply(c, id, QJsonObject{});
        return fail(c, id, r == native::PbResult::Unavailable ? Unavailable
                         : r == native::PbResult::NotAllowed ? NotPermitted : InvalidParams, pbError(r));
    }
    if (method == QLatin1String("stack.steps") || method == QLatin1String("stack.steps.timecode")
        || method == QLatin1String("stack.steps.times")) {
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        native::PbResult r = native::PbResult::Ok;
        if (method == QLatin1String("stack.steps.timecode")) {
            QList<native::StepTimecode> steps;
            for (const QJsonValue &v : p.value(QStringLiteral("steps")).toArray()) {
                const QJsonObject o = v.toObject();
                int tc = 0;
                const QJsonValue t = o.value(QStringLiteral("timecode"));
                if (t.isNull()) tc = native::kNoTimecode;
                if (!o.value(QStringLiteral("index")).isDouble() || (!t.isNull() && (!parseTime(t, &tc) || tc < 0)))
                    return fail(c, id, InvalidParams, QStringLiteral("steps: [{index (0-based), timecode (hundredths, \"hh/mm/ss.ff\", or null for no Tc)}]"));
                steps << native::StepTimecode{o.value(QStringLiteral("index")).toInt(), tc};
            }
            if (steps.isEmpty()) return fail(c, id, InvalidParams, QStringLiteral("steps: [{index, timecode}], at least one"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::setStepTimecodes(pb, steps);
        } else if (method == QLatin1String("stack.steps.times")) {
            QList<native::StepTimes> steps;
            for (const QJsonValue &v : p.value(QStringLiteral("steps")).toArray()) {
                const QJsonObject o = v.toObject();
                const QJsonValue d = o.value(QStringLiteral("delay")), f = o.value(QStringLiteral("fade"));
                const bool ok = o.value(QStringLiteral("index")).isDouble() && (d.isUndefined() || (d.isDouble() && d.toDouble() >= 0))
                                && (f.isUndefined() || (f.isDouble() && f.toDouble() >= 0)) && !(d.isUndefined() && f.isUndefined());
                if (!ok) return fail(c, id, InvalidParams, QStringLiteral("steps: [{index (0-based), delay and/or fade (seconds, 0..1900)}]"));
                steps << native::StepTimes{o.value(QStringLiteral("index")).toInt(), d.isUndefined() ? -1 : d.toDouble(),
                                           f.isUndefined() ? -1 : f.toDouble()};
            }
            if (steps.isEmpty()) return fail(c, id, InvalidParams, QStringLiteral("steps: [{index, delay?, fade?}], at least one"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::setStepTimes(pb, steps);
        }
        QList<native::StepInfo> list;
        if (r == native::PbResult::Ok) r = native::stackSteps(pb, &list);
        if (r != native::PbResult::Ok)
            return fail(c, id, r == native::PbResult::Unavailable ? Unavailable
                             : r == native::PbResult::NotAllowed ? NotPermitted : InvalidParams,
                        r == native::PbResult::NotAllowed && method == QLatin1String("stack.steps")
                            ? QStringLiteral("playback: 1..%1").arg(native::kPlaybacks)
                            : r == native::PbResult::BadCue ? QStringLiteral("no such step index, step without a cue, or value out of range") : pbError(r));
        static const char *const haltNames[] = {"yes", "no", "timecode", "remote", "schedule"};
        QJsonArray steps;
        for (const native::StepInfo &s : list) {
            QJsonObject o{{QStringLiteral("index"), s.index}, {QStringLiteral("cue"), s.id}, {QStringLiteral("text"), s.text},
                          {QStringLiteral("q"), s.q}, {QStringLiteral("halt"), QLatin1String(haltNames[int(s.halt)])}};
            if (s.ignoreTimecode) o.insert(QStringLiteral("ignoreTimecode"), true);
            if (s.follow) o.insert(QStringLiteral("follow"), true);
            if (s.halt == native::Halt::Timecode) o.insert(QStringLiteral("timecode"), timecodeFields(s.timecode));
            if (s.delay >= 0) { o.insert(QStringLiteral("delay"), s.delay); o.insert(QStringLiteral("fade"), s.fade); }
            steps << o;
        }
        return reply(c, id, QJsonObject{{QStringLiteral("playback"), pb}, {QStringLiteral("steps"), steps}});
    }
    if (method == QLatin1String("stack.tracks")) {
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        QList<native::TcTrack> list;
        const native::PbResult r = native::stackTcTracks(pb, &list);
        if (r != native::PbResult::Ok)
            return fail(c, id, r == native::PbResult::Unavailable ? Unavailable : InvalidParams,
                        r == native::PbResult::NotAllowed ? QStringLiteral("playback: 1..%1").arg(native::kPlaybacks) : pbError(r));
        QJsonArray tracks;
        for (const native::TcTrack &t : list) {
            QJsonArray steps;
            for (const native::TcTrackStep &s : t.steps) {
                QJsonObject o{{QStringLiteral("step"), s.step}, {QStringLiteral("time"), s.time}, {QStringLiteral("type"), s.type},
                              {QStringLiteral("label"), s.label},
                              {QStringLiteral("raw"), QJsonArray{double(s.a), double(s.b), double(s.c)}}};
                if (s.type == 0x101 || s.type == 0x102) o.insert(QStringLiteral("action"), s.action);
                if (s.playback) o.insert(QStringLiteral("playback"), s.playback);
                if (s.page) o.insert(QStringLiteral("page"), s.page);
                if (s.level >= 0) o.insert(QStringLiteral("level"), qRound(s.level * 100.0 / 255.0));
                if (s.duration > 0) o.insert(QStringLiteral("duration"), s.duration);
                if (s.stack) o.insert(QStringLiteral("stack"), s.stack);
                steps << o;
            }
            tracks << QJsonObject{{QStringLiteral("track"), t.track}, {QStringLiteral("macro"), t.macro}, {QStringLiteral("name"), t.name},
                                  {QStringLiteral("offset"), t.offset}, {QStringLiteral("muted"), t.muted}, {QStringLiteral("steps"), steps}};
        }
        return reply(c, id, QJsonObject{{QStringLiteral("playback"), pb}, {QStringLiteral("tracks"), tracks}});
    }
    if (method == QLatin1String("stack.timecode.get") || method == QLatin1String("stack.timecode.set")) {
        const int pb = p.value(QStringLiteral("playback")).toInt(0);
        native::PbResult r = native::PbResult::Ok;
        if (method == QLatin1String("stack.timecode.set")) {
            native::StackTimecodeChange ch;
            auto time = [&](const char *key, bool *set, int *v) {
                const QJsonValue x = p.value(QLatin1String(key));
                if (x.isUndefined()) return true;
                *set = true;
                return parseTime(x, v);
            };
            if (!time("offset", &ch.setOffset, &ch.offset) || !time("loopIn", &ch.setLoopIn, &ch.loopIn)
                || !time("loopOut", &ch.setLoopOut, &ch.loopOut))
                return fail(c, id, InvalidParams, QStringLiteral("offset, loopIn, loopOut: hundredths or \"hh/mm/ss.ff\""));
            if (p.contains(QStringLiteral("loop"))) {
                if (!p.value(QStringLiteral("loop")).isBool()) return fail(c, id, InvalidParams, QStringLiteral("loop: true or false"));
                ch.setLoop = true;
                ch.loop = p.value(QStringLiteral("loop")).toBool();
            }
            if (!ch.setOffset && !ch.setLoop && !ch.setLoopIn && !ch.setLoopOut)
                return fail(c, id, InvalidParams, QStringLiteral("nothing to change: offset, loop, loopIn, loopOut"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            r = native::setStackTimecodeOptions(pb, ch);
        }
        native::StackTimecodeOptions o;
        if (r == native::PbResult::Ok) r = native::stackTimecodeOptions(pb, &o);
        if (r != native::PbResult::Ok)
            return fail(c, id, r == native::PbResult::Unavailable ? Unavailable
                             : r == native::PbResult::NotAllowed ? NotPermitted : InvalidParams,
                        r == native::PbResult::NotAllowed && method == QLatin1String("stack.timecode.get")
                            ? QStringLiteral("playback: 1..%1").arg(native::kPlaybacks) : pbError(r));
        return reply(c, id, QJsonObject{{QStringLiteral("playback"), pb}, {QStringLiteral("external"), o.external},
                                        {QStringLiteral("offset"), timecodeFields(o.offset)}, {QStringLiteral("loop"), o.loop},
                                        {QStringLiteral("loopIn"), timecodeFields(o.loopIn)},
                                        {QStringLiteral("loopOut"), timecodeFields(o.loopOut)}});
    }
    if (method == QLatin1String("timecode.get")) {
        native::Timecode tc;
        bool ok = false;
        const QList<native::PlaybackTimecode> pbs = native::playbackTimecodes(&ok);
        if (!native::mainTimecode(&tc) || !ok) return fail(c, id, Unavailable, native::status());
        QJsonArray list;
        for (const native::PlaybackTimecode &t : pbs) list << playbackTimecodeJson(t);
        return reply(c, id, QJsonObject{{QStringLiteral("main"), timecodeJson(tc)}, {QStringLiteral("playbacks"), list}});
    }
    if (method == QLatin1String("playback.get")) {
        native::PlaybackFrame f;
        if (!native::readPlaybackFrame(&f)) return fail(c, id, Unavailable, native::status());
        const int only = p.value(QStringLiteral("playback")).toInt(0);
        if (only < 0 || only > native::kPlaybacks) return fail(c, id, InvalidParams, QStringLiteral("playback: 1..202"));
        QJsonArray list;
        for (int pb = 0; pb < native::kPlaybacks; ++pb) {
            if (only && pb != only - 1) continue;
            QJsonObject o = cueJson(pb, f.cue[pb]);
            if (!only && !f.active[pb] && o.value(QStringLiteral("cues")).toInt() == 0) continue;
            o.insert(QStringLiteral("active"), f.active[pb] != 0);
            o.insert(QStringLiteral("level"), levelPercent(f.level[pb]));
            if (!f.active[pb]) { o.remove(QStringLiteral("index")); o.remove(QStringLiteral("cue")); o.remove(QStringLiteral("text")); }
            list << o;
        }
        return reply(c, id, QJsonObject{{QStringLiteral("playbacks"), list}});
    }
    if (method == QLatin1String("programmer.get")) {
        bool ok = false;
        const QList<native::ProgValue> vals = native::programmer(&ok);
        if (!ok) return fail(c, id, Unavailable, native::status());
        return reply(c, id, QJsonObject{{QStringLiteral("heads"), headsJson(vals)}});
    }
    if (method == QLatin1String("selection.get")) {
        bool ok = false;
        const QList<int> sel = native::selectedHeads(&ok);
        if (!ok) return fail(c, id, Unavailable, native::status());
        QJsonArray a;
        for (int h : sel) a << h;
        return reply(c, id, QJsonObject{{QStringLiteral("heads"), a}});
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
            const int attr = attributeNumber(p.value(QStringLiteral("attr")));
            const int value = p.value(QStringLiteral("value")).toInt(-1);
            if (attr < 0 || attr > 63 || value < 0 || value > 255)
                return fail(c, id, InvalidParams, QStringLiteral("attr: name (see attributes.list) or 0..63; value: 0..255"));
            if (!takeToken(c)) return fail(c, id, RateLimited, QStringLiteral("too many actions per second"));
            ok = native::setAttribute(attr, value, fade);
        }
        if (!ok) return fail(c, id, Unavailable, native::status());
        return reply(c, id, QJsonObject{});
    }

    if (method == QLatin1String("subscribe") || method == QLatin1String("unsubscribe")) {
        const bool add = method == QLatin1String("subscribe");
        QStringList unknown;
        for (const QJsonValue &e : p.value(QStringLiteral("events")).toArray())
            if (!validEvent(e.toString())) unknown << e.toString();
        if (add && !unknown.isEmpty())
            return fail(c, id, InvalidParams, QStringLiteral("unknown events: %1 (see hello.events)").arg(unknown.join(QStringLiteral(", "))));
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
        pid_t peer = 0;
        socklen_t len = sizeof peer;
        if (getsockopt(int(s->socketDescriptor()), SOL_LOCAL, LOCAL_PEERPID, &peer, &len) == 0) {
            c->pid = peer;
            const plugins::Identity who = plugins::identify(peer);
            c->id = who.id;
            c->perms = who.perms;
        }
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
    auto poll = new QTimer(g_server);
    QObject::connect(poll, &QTimer::timeout, g_server, pollSelection);
    poll->start(250);
    QObject::connect(poll, &QTimer::timeout, g_server, pollChanges);
    auto execPoll = new QTimer(g_server);
    QObject::connect(execPoll, &QTimer::timeout, g_server, pollExec);
    execPoll->start(50);
    auto pbPoll = new QTimer(g_server);
    pbPoll->setTimerType(Qt::PreciseTimer);
    QObject::connect(pbPoll, &QTimer::timeout, g_server, pollPlaybacks);
    QObject::connect(pbPoll, &QTimer::timeout, g_server, pollTimecode);
    pbPoll->start(10);
}

namespace {
QJsonObject cueJson(int pb, int index)
{
    const native::CueInfo ci = native::cueInfo(pb, index);
    QJsonObject o{{QStringLiteral("playback"), pb + 1}, {QStringLiteral("index"), index}};
    if (ci.index >= 0) {
        o.insert(QStringLiteral("cue"), ci.id);
        o.insert(QStringLiteral("text"), ci.text);
    }
    o.insert(QStringLiteral("cues"), ci.count);
    return o;
}

bool anySubscribed(std::initializer_list<const char *> events)
{
    for (Client *c : std::as_const(g_clients))
        for (const char *e : events)
            for (const QString &s : std::as_const(c->subs))
                if (s.startsWith(QLatin1String(e)) && (s.size() == qsizetype(strlen(e)) || s.at(qsizetype(strlen(e))) == QLatin1Char(':')))
                    return true;
    return false;
}

// Every 10 ms while subscribed: MagicQ's Go flag is set for a single ~30 ms frame.
void pollPlaybacks()
{
    static native::PlaybackFrame prev;
    static bool havePrev = false;
    if (!anySubscribed({"cue.go", "playback.released", "playback.level"})) { havePrev = false; return; }
    native::PlaybackFrame f;
    if (!native::readPlaybackFrame(&f)) return;
    if (havePrev) {
        for (int pb = 0; pb < native::kPlaybacks; ++pb) {
            const bool was = prev.active[pb] != 0, is = f.active[pb] != 0;
            const bool went = is && ((f.go[pb] && !prev.go[pb]) || f.cue[pb] != prev.cue[pb] || !was);
            if (went) emitEvent(QStringLiteral("cue.go"), cueJson(pb, f.cue[pb]));
            if (was && !is) emitEvent(QStringLiteral("playback.released"), QJsonObject{{QStringLiteral("playback"), pb + 1}});
            const int pct = levelPercent(f.level[pb]);
            if (pct != levelPercent(prev.level[pb]))
                emitEvent(QStringLiteral("playback.level"), QJsonObject{{QStringLiteral("playback"), pb + 1}, {QStringLiteral("level"), pct}});
        }
    }
    prev = f;
    havePrev = true;
}
}

namespace {
// Every 10 ms while subscribed (internal timecode runs at 100 frames per second): one event per change.
void pollTimecode()
{
    static native::Timecode lastMain;
    static bool haveMain = false;
    if (anySubscribed({"timecode"})) {
        native::Timecode t;
        if (native::mainTimecode(&t)) {
            if (haveMain && (t.value != lastMain.value || t.simulator != lastMain.simulator || t.running != lastMain.running))
                emitEvent(QStringLiteral("timecode"), timecodeJson(t));
            lastMain = t;
            haveMain = true;
        }
    } else {
        haveMain = false;
    }

    static QHash<int, native::PlaybackTimecode> lastPb;
    static bool havePb = false;
    if (!anySubscribed({"playback.timecode"})) { havePb = false; return; }
    bool ok = false;
    const QList<native::PlaybackTimecode> now = native::playbackTimecodes(&ok);
    if (!ok) return;
    QHash<int, native::PlaybackTimecode> cur;
    for (const native::PlaybackTimecode &t : now) {
        cur.insert(t.playback, t);
        const auto it = lastPb.constFind(t.playback);
        if (havePb && (it == lastPb.constEnd() || it->value != t.value || it->stopped != t.stopped))
            emitEvent(QStringLiteral("playback.timecode"), playbackTimecodeJson(t));
    }
    lastPb = cur;
    havePb = true;
}

// Polls the selection (cheap linked-list walk) while anyone is subscribed to selection.changed.
void pollSelection()
{
    static QList<int> last;
    static bool haveLast = false;
    const QString ev = QStringLiteral("selection.changed");
    bool wanted = false;
    for (Client *c : std::as_const(g_clients)) wanted |= c->subs.contains(ev);
    if (!wanted) { haveLast = false; return; }
    bool ok = false;
    const QList<int> sel = native::selectedHeads(&ok);
    if (!ok || (haveLast && sel == last)) return;
    const bool first = !haveLast;
    last = sel;
    haveLast = true;
    if (first) return; // baseline only; subscribers can call selection.get for the current state
    QJsonArray a;
    for (int h : sel) a << h;
    emitEvent(ev, QJsonObject{{QStringLiteral("heads"), a}});
}
}

namespace {
// Every 250 ms: cue stacks, the cue store and the programmer, each only while someone listens.
// Cue/stack changes come from the revision counters MagicQ bumps for network sync.
void pollChanges()
{
    static native::StackRev stacks[native::kPlaybacks];
    static bool haveStacks = false;
    if (anySubscribed({"stack.changed"})) {
        native::StackRev now[native::kPlaybacks];
        if (native::stackRevisions(now)) {
            for (int pb = 0; haveStacks && pb < native::kPlaybacks; ++pb)
                if (!(now[pb] == stacks[pb]))
                    emitEvent(QStringLiteral("stack.changed"),
                              QJsonObject{{QStringLiteral("playback"), pb + 1}, {QStringLiteral("cues"), now[pb].count}});
            std::copy(now, now + native::kPlaybacks, stacks);
            haveStacks = true;
        }
    } else {
        haveStacks = false;
    }

    static QHash<int, uint32_t> cues;
    static bool haveCues = false;
    if (anySubscribed({"cues.changed"})) {
        QHash<int, uint32_t> now;
        if (native::cueRevisions(&now)) {
            if (haveCues) {
                QJsonArray created, changed, deleted;
                for (auto it = now.cbegin(); it != now.cend(); ++it) {
                    const auto old = cues.constFind(it.key());
                    if (old == cues.cend()) created << it.key();
                    else if (old.value() != it.value()) changed << it.key();
                }
                for (auto it = cues.cbegin(); it != cues.cend(); ++it)
                    if (!now.contains(it.key())) deleted << it.key();
                if (!created.isEmpty() || !changed.isEmpty() || !deleted.isEmpty()) {
                    auto sorted = [](QJsonArray a) {
                        QList<int> v;
                        for (const QJsonValue &x : a) v << x.toInt();
                        std::sort(v.begin(), v.end());
                        QJsonArray r;
                        for (int q : v) r << q;
                        return r;
                    };
                    emitEvent(QStringLiteral("cues.changed"), QJsonObject{{QStringLiteral("created"), sorted(created)},
                                                                          {QStringLiteral("changed"), sorted(changed)},
                                                                          {QStringLiteral("deleted"), sorted(deleted)}});
                }
            }
            cues = now;
            haveCues = true;
        }
    } else {
        haveCues = false;
    }

    static size_t prog = 0;
    static bool haveProg = false;
    if (anySubscribed({"programmer.changed"})) {
        bool ok = false;
        const QList<native::ProgValue> vals = native::programmer(&ok);
        if (ok) {
            size_t h = qHash(vals.size());
            QSet<int> heads;
            for (const native::ProgValue &v : vals) {
                h = qHashMulti(h, v.head, v.channel, v.attr, v.value, v.fine);
                heads.insert(v.head);
            }
            if (haveProg && h != prog)
                emitEvent(QStringLiteral("programmer.changed"),
                          QJsonObject{{QStringLiteral("heads"), int(heads.size())}, {QStringLiteral("values"), int(vals.size())}});
            prog = h;
            haveProg = true;
        }
    } else {
        haveProg = false;
    }
}
}

namespace {
// Every 50 ms while subscribed: one exec.changed per grid whose items (state, colour, text, layout) changed.
void pollExec()
{
    static QHash<int, size_t> last;
    static bool have = false;
    if (!anySubscribed({"exec.changed"})) { have = false; last.clear(); return; }
    QHash<int, size_t> now;
    for (int grid = 1; grid <= 100; ++grid) {
        native::ExecGrid g;
        if (!native::execGrid(grid, &g) || !g.exists) continue;
        size_t h = qHashMulti(0, g.cols, g.rows, g.name);
        for (const native::ExecItem &e : std::as_const(g.items))
            h = qHashMulti(h, e.index, e.type, e.target, e.name, e.text, e.active, e.colour, e.height, e.flash, e.solo);
        now.insert(grid, h);
    }
    if (have) {
        QSet<int> grids;
        for (auto it = now.cbegin(); it != now.cend(); ++it) grids.insert(it.key());
        for (auto it = last.cbegin(); it != last.cend(); ++it) grids.insert(it.key());
        QList<int> sorted(grids.cbegin(), grids.cend());
        std::sort(sorted.begin(), sorted.end());
        for (int grid : sorted)
            if (now.value(grid, 0) != last.value(grid, 0) || now.contains(grid) != last.contains(grid))
                emitEvent(QStringLiteral("exec.changed"), QJsonObject{{QStringLiteral("grid"), grid}});
    }
    last = now;
    have = true;
}
}

int apiVersion() { return kApiVersion; }

void emitEventTo(const QString &plugin, const QString &name, const QJsonObject &data)
{
    const QJsonObject msg{{QStringLiteral("event"), name}, {QStringLiteral("data"), data}};
    for (Client *c : std::as_const(g_clients))
        if (c->plugin == plugin && c->subs.contains(name)) send(c, msg);
}

void emitEvent(const QString &name, const QJsonObject &data)
{
    const QJsonObject msg{{QStringLiteral("event"), name}, {QStringLiteral("data"), data}};
    const QJsonValue pb = data.value(QStringLiteral("playback"));
    const QString scoped = pb.isDouble() ? name + QLatin1Char(':') + QString::number(pb.toInt()) : QString();
    for (Client *c : std::as_const(g_clients))
        if (!c->plugin.isEmpty() && (c->subs.contains(name) || (!scoped.isEmpty() && c->subs.contains(scoped)))) send(c, msg);
}

} // namespace magicplug::server
