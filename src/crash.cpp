// Crash marker: remembers which plugin request MagicQ was handling. If MagicQ dies on a fatal
// signal during that request, the signal handler writes <baseDir>/crash.json, and on the next
// start the plugin manager disables that plugin (see plugins.cpp). Crashes outside plugin
// requests leave no marker, so no plugin is blamed for them.
#include "core.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>

#include <csignal>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <unistd.h>

namespace magicplug::crash {
namespace {
char g_path[1024];
char g_current[192]; // JSON object for the request in progress, "" when idle
const int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP};
struct sigaction g_old[sizeof kSignals / sizeof kSignals[0]];

void onSignal(int sig)
{
    if (g_current[0]) { // only async-signal-safe calls here
        const int fd = ::open(g_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            (void)::write(fd, g_current, strlen(g_current));
            ::close(fd);
        }
    }
    // Hand over to whoever was installed before us; returning re-raises a fault, and abort()
    // terminates after a handler returns.
    for (size_t i = 0; i < sizeof kSignals / sizeof kSignals[0]; ++i)
        if (kSignals[i] == sig) sigaction(sig, &g_old[i], nullptr);
}

// Keep names JSON-safe without allocating in the handler.
void appendSafe(char *dst, size_t cap, const QByteArray &s)
{
    size_t n = strlen(dst);
    for (char ch : s) {
        if (n + 1 >= cap) break;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_')
            dst[n++] = ch;
    }
    dst[n] = 0;
}
} // namespace

QString markerPath() { return baseDir() + QStringLiteral("/crash.json"); }

void install()
{
    const QByteArray p = QFile::encodeName(markerPath());
    if (size_t(p.size()) >= sizeof g_path) return;
    memcpy(g_path, p.constData(), size_t(p.size()) + 1);
    for (size_t i = 0; i < sizeof kSignals / sizeof kSignals[0]; ++i) {
        struct sigaction sa {};
        sa.sa_handler = onSignal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_ONSTACK;
        sigaction(kSignals[i], &sa, &g_old[i]);
    }
}

void begin(const QString &plugin, const QString &method)
{
    char buf[sizeof g_current] = "{\"plugin\":\"";
    appendSafe(buf, sizeof buf - 64, plugin.toUtf8());
    strlcat(buf, "\",\"method\":\"", sizeof buf);
    appendSafe(buf, sizeof buf - 32, method.toUtf8());
    char tail[40];
    snprintf(tail, sizeof tail, "\",\"time\":%lld}\n", static_cast<long long>(time(nullptr)));
    strlcat(buf, tail, sizeof buf);
    memcpy(g_current, buf, sizeof buf);
}

void end() { g_current[0] = 0; }

QJsonObject takeLast()
{
    QFile f(markerPath());
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    QFile::remove(baseDir() + QStringLiteral("/crash-last.json"));
    QFile::rename(markerPath(), baseDir() + QStringLiteral("/crash-last.json"));
    return o;
}

} // namespace magicplug::crash
