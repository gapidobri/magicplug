// DEBUG ONLY: log outgoing UDP packets (destination + first bytes) when MAGICPLUG_DEBUG=1.
// Uses dyld interposing (our library is preloaded), so MagicQ's code is not modified.
// Observe-only: every call is passed through unchanged.
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define DYLD_INTERPOSE(_replacement, _replacee)                                                         \
    __attribute__((used)) static struct {                                                               \
        const void *replacement;                                                                        \
        const void *replacee;                                                                           \
    } _interpose_##_replacee __attribute__((section("__DATA,__interpose"))) = {                         \
        (const void *)(unsigned long)&_replacement, (const void *)(unsigned long)&_replacee};

namespace {
int g_fd = -2; // -2 = not decided, -1 = off
pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

int logFd()
{
    if (g_fd != -2) return g_fd;
    pthread_mutex_lock(&g_mu);
    if (g_fd == -2) {
        const char *dbg = getenv("MAGICPLUG_DEBUG");
        const char *home = getenv("HOME");
        int fd = -1;
        if (dbg && strcmp(dbg, "1") == 0 && home) {
            char path[1024];
            snprintf(path, sizeof path, "%s/Library/Logs/magicplug/udp-sends.log", home);
            fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        }
        g_fd = fd;
    }
    pthread_mutex_unlock(&g_mu);
    return g_fd;
}

bool isUdp(int s)
{
    int type = 0;
    socklen_t len = sizeof type;
    return getsockopt(s, SOL_SOCKET, SO_TYPE, &type, &len) == 0 && type == SOCK_DGRAM;
}

void record(const char *fn, int s, const void *buf, size_t n, const sockaddr *to)
{
    const int fd = logFd();
    if (fd < 0 || !isUdp(s)) return;
    const int saved = errno;
    char dest[80] = "(connected)";
    sockaddr_storage peer;
    if (!to) {
        socklen_t pl = sizeof peer;
        if (getpeername(s, reinterpret_cast<sockaddr *>(&peer), &pl) == 0) to = reinterpret_cast<sockaddr *>(&peer);
    }
    if (to && to->sa_family == AF_INET) {
        auto in = reinterpret_cast<const sockaddr_in *>(to);
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &in->sin_addr, ip, sizeof ip);
        snprintf(dest, sizeof dest, "%s:%u", ip, ntohs(in->sin_port));
    } else if (to && to->sa_family == AF_INET6) {
        auto in6 = reinterpret_cast<const sockaddr_in6 *>(to);
        char ip[INET6_ADDRSTRLEN];
        inet_ntop(AF_INET6, &in6->sin6_addr, ip, sizeof ip);
        snprintf(dest, sizeof dest, "[%s]:%u", ip, ntohs(in6->sin6_port));
    }
    timeval tv;
    gettimeofday(&tv, nullptr);
    char line[512];
    int k = snprintf(line, sizeof line, "%ld.%03d %s fd=%d -> %s len=%zu |", long(tv.tv_sec), int(tv.tv_usec / 1000), fn, s,
                     dest, n);
    const auto *p = static_cast<const unsigned char *>(buf);
    for (size_t i = 0; i < n && i < 64 && k < int(sizeof line) - 2; ++i)
        line[k++] = (p[i] >= 32 && p[i] < 127) ? char(p[i]) : '.';
    line[k++] = '\n';
    (void)write(fd, line, size_t(k));
    errno = saved;
}

ssize_t my_sendto(int s, const void *buf, size_t n, int flags, const sockaddr *to, socklen_t tl)
{
    record("sendto", s, buf, n, to);
    return sendto(s, buf, n, flags, to, tl);
}
ssize_t my_send(int s, const void *buf, size_t n, int flags)
{
    record("send", s, buf, n, nullptr);
    return send(s, buf, n, flags);
}
ssize_t my_sendmsg(int s, const msghdr *m, int flags)
{
    if (m && m->msg_iovlen > 0)
        record("sendmsg", s, m->msg_iov[0].iov_base, m->msg_iov[0].iov_len, static_cast<const sockaddr *>(m->msg_name));
    return sendmsg(s, m, flags);
}
} // namespace

DYLD_INTERPOSE(my_sendto, sendto)
DYLD_INTERPOSE(my_send, send)
DYLD_INTERPOSE(my_sendmsg, sendmsg)
