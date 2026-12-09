// Bindings to MagicQ internals. This is the ONLY place that knows addresses.
// Findings and how they were derived: re/NOTES.md.
//
// Rule: only bind functions for actions a user can already perform in MagicQ's UI,
// and never bypass MagicQ's feature/licence checks (feature_enabled).
#include "native.h"
#include "core.h"

#include <QCoreApplication>
#include <QSet>
#include <QThread>

#include <CoreFoundation/CoreFoundation.h>
#include <cstring>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

namespace magicplug::native {
namespace {

struct Binding {
    const char *name;
    uint64_t vmaddr;     // unslid address in the MagicQ binary
    const char *sigHex;  // expected leading bytes (hex) at that address
    void *fn = nullptr;  // resolved, verified address
};

#if defined(__arm64__)
constexpr const char *kSupportedVersion = "1.9.9.1";

// int remote_exec_local(const char *buf, uint32_t len)
//   if (!feature_enabled(1)) return 0; remote_parse(buf, len, 0xffffffff, 0); return 1;
Binding g_remoteExecLocal{"remote_exec_local", 0x100654f24,
    "f44fbea9fd7b01a9fd430091f30301aaf40300aa20008052a8f1e797e0000034"
    "e00314aae10313aa020080120300805209fcff9720008052fd7b41a9f44fc2a8"};

// void clear_programmer(uint mode, int noUndo)   (what "9H" calls with (0,0))
Binding g_clearProgrammer{"clear_programmer", 0x10027e98c,
    "ffc301d1fc6f01a9fa6702a9f85f03a9f65704a9f44f05a9fd7b06a9fd830191"
    "f40301aaf30300aa99cd00d0394335911acf00b05a63229121010035280340f9"};

// void reset_prog_display_cache(void)   (memset_pattern16 of a 0x68-byte table; "9H" calls it after clear)
Binding g_resetProgCache{"reset_prog_display_cache", 0x10071bb94,
    "fd7bbfa9fd030091a0f900f000a83d91e11d00b021c03c91020d80528f2a0e94"
    "fd7bc1a8c0035fd6"};

// bool select_head(uint headNo)   (1H) — returns 0 if head not patched
Binding g_selectHead{"select_head", 0x100296798,
    "280084526800a0721f00086b6900005400008052c0035fd6f657bda9f44f01a9"
    "fd7b02a9fd830091c8d400f008c12391080140f9085960b8c90901b029f13291"
    "290140b90a0500515f01096b82010054c9cc00d029213591290140f90a1f8052"
    "0825aa9b096940b9e90068378900b037002d40b97affff972000001400008052"};

// bool deselect_head(uint headNo) (2H) — differs from select_head at +0x74 (callee)
Binding g_deselectHead{"deselect_head", 0x100296d08,
    "280084526800a0721f00086b6900005400008052c0035fd6f657bda9f44f01a9"
    "fd7b02a9fd830091c8d400f008c12391080140f9085960b8c90901b029f13291"
    "290140b90a0500515f01096b82010054c9cc00d029213591290140f90a1f8052"
    "0825aa9b096940b9e90068378900b037002d40b937ffff972000001400008052"};

// void deselect_all(void)          (3H)
Binding g_deselectAll{"deselect_all", 0x100296438,
    "f44fbea9fd7b01a9fd43009140ce00b000a0229101009452143f209488ce00f0"
    "08a122911f0100b9c8cc00d008a13591090140f9090100b4cafb9f52eaffbd72"};

// void select_group(uint group)     (4H) — group <= 5000, checks existence
Binding g_selectGroup{"select_group", 0x10029b1c0,
    "087182521f00086bc809005488c900d008612191085960f8480900b408614139"
    "490280521f01096a81090054f44fbea9fd7b01a9fd430091f30300aa20ce0090"};

// void mark_windows_dirty(void)    common tail of the 1H..5H handlers (sets redraw flags)
Binding g_markWindowsDirty{"mark_windows_dirty", 0x10071b81c,
    "a9f900f029b13d9128008052280d00792084000f20a100fcea8300322a0100b9"
    "2a2900b92a2103b828290079285900792a3900b92a4900b92899007928c10079"};

// int timing_init(const char *text /*NULL ok*/, uint32_t t[6])
Binding g_timingInit{"timing_init", 0x100249a80,
    "e10c00b4fa67bba9f85f01a9f65702a9f44f03a9fd7b04a9fd030191ff0308d1"
    "f30301aaf40300aa3f7c00a988d700d0084937913f0800f90801407989008052"};

// void set_attr_selected(uint attr, uint value, uint32_t *timing, int mode)  (5H/6H, mode 0)
Binding g_setAttr{"set_attr_selected", 0x10027a0c8,
    "ff4302d1e923026dfc6f03a9fa6704a9f85f05a9f65706a9f44f07a9fd7b08a9"
    "fd030291f50303aaf30302aaf40300aa281c0012297c08533f1c1072f91f8052"};

Binding *const kBindings[] = {&g_remoteExecLocal, &g_clearProgrammer, &g_resetProgCache, &g_selectHead,
                              &g_deselectHead, &g_deselectAll, &g_selectGroup, &g_markWindowsDirty,
                              &g_timingInit, &g_setAttr};

// percent (0..100) -> intensity value, MagicQ's own table (used by 5H)
constexpr uint64_t kPercentTable = 0x101e28989;
#endif

bool g_tried = false;
intptr_t g_slide = 0;
bool g_ok = false;
QString g_status = QStringLiteral("not initialised");

QString appVersion()
{
    CFBundleRef b = CFBundleGetMainBundle();
    CFTypeRef v = b ? CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleShortVersionString")) : nullptr;
    return (v && CFGetTypeID(v) == CFStringGetTypeID()) ? QString::fromCFString(static_cast<CFStringRef>(v)) : QString();
}

// ASLR slide of the MagicQ main executable.
bool mainImageSlide(intptr_t &slide)
{
    static const char suffix[] = "/Contents/MacOS/MagicQ";
    for (uint32_t i = 0, n = _dyld_image_count(); i < n; ++i) {
        const char *path = _dyld_get_image_name(i);
        const size_t len = path ? std::strlen(path) : 0;
        if (len >= sizeof suffix - 1 && std::strcmp(path + len - (sizeof suffix - 1), suffix) == 0) {
            slide = _dyld_get_image_vmaddr_slide(i);
            return true;
        }
    }
    return false;
}

bool resolve(Binding &b, intptr_t slide)
{
    const QByteArray sig = QByteArray::fromHex(b.sigHex);
    auto p = reinterpret_cast<const uint8_t *>(b.vmaddr + slide);
    const bool match = std::memcmp(p, sig.constData(), size_t(sig.size())) == 0;
    log(QStringLiteral("native: %1 @0x%2 %3").arg(QLatin1String(b.name)).arg(quintptr(p), 0, 16)
            .arg(match ? QStringLiteral("ok") : QStringLiteral("SIGNATURE MISMATCH, disabled")));
    b.fn = match ? const_cast<uint8_t *>(p) : nullptr;
    return match;
}

template <typename Fn> Fn fn(const Binding &b) { return reinterpret_cast<Fn>(b.fn); }

bool ready(std::initializer_list<const Binding *> bs, const char *what)
{
    if (!init()) return false;
    for (const Binding *b : bs)
        if (!b->fn) { log(QStringLiteral("native: %1 unavailable (%2 missing)").arg(QLatin1String(what), QLatin1String(b->name))); return false; }
    return true;
}

bool onGuiThread(const char *what)
{
    if (QThread::currentThread() == QCoreApplication::instance()->thread()) return true;
    log(QStringLiteral("native: %1 called off the GUI thread, refused").arg(QLatin1String(what)));
    return false;
}

} // namespace

bool init()
{
    if (g_tried) return g_ok;
    g_tried = true;
#if !defined(__arm64__)
    g_status = QStringLiteral("unsupported architecture (only arm64 is mapped)");
#else
    const QString ver = appVersion();
    intptr_t slide = 0;
    if (ver != QLatin1String(kSupportedVersion)) {
        g_status = QStringLiteral("unsupported MagicQ version %1 (mapped: %2)").arg(ver, QLatin1String(kSupportedVersion));
    } else if (!mainImageSlide(slide)) {
        g_status = QStringLiteral("MagicQ main image not found");
    } else {
        g_slide = slide;
        int n = 0;
        for (Binding *b : kBindings) n += resolve(*b, slide);
        g_ok = n > 0;
        {
            auto t = reinterpret_cast<const uint8_t *>(kPercentTable + slide);
            log(QStringLiteral("native: percent table 0%=%1 50%=%2 100%=%3").arg(t[0]).arg(t[50]).arg(t[100]));
        }
        g_status = QStringLiteral("MagicQ %1 arm64, slide 0x%2, %3/%4 bindings ok")
                       .arg(ver).arg(quintptr(slide), 0, 16).arg(n).arg(int(std::size(kBindings)));
    }
#endif
    log(QStringLiteral("native: ") + g_status);
    return g_ok;
}

QString status() { return g_status; }

CmdResult remoteCommand(const QByteArray &cmd)
{
#if defined(__arm64__)
    if (!init() || !g_remoteExecLocal.fn || !onGuiThread("remoteCommand")) return CmdResult::Unavailable;
    using Fn = int (*)(const char *, uint32_t);
    const int r = reinterpret_cast<Fn>(g_remoteExecLocal.fn)(cmd.constData(), uint32_t(cmd.size()));
    log(QStringLiteral("remote command \"%1\" -> %2").arg(QString::fromLatin1(cmd),
        r ? QStringLiteral("executed") : QStringLiteral("refused by MagicQ (remote protocol disabled)")));
    return r ? CmdResult::Ok : CmdResult::Disabled;
#else
    Q_UNUSED(cmd);
    return CmdResult::Unavailable;
#endif
}

bool clearProgrammer()
{
#if defined(__arm64__)
    if (!init() || !g_clearProgrammer.fn || !g_resetProgCache.fn || !onGuiThread("clearProgrammer")) return false;
    reinterpret_cast<void (*)(uint32_t, int32_t)>(g_clearProgrammer.fn)(0, 0);
    reinterpret_cast<void (*)()>(g_resetProgCache.fn)();
    log(QStringLiteral("programmer cleared (direct)"));
    return true;
#else
    return false;
#endif
}

#if defined(__arm64__)
// ---- selection / programmer (same internals as the 1H..6H Remote Protocol handlers) ----

int selectHeads(int from, int to, bool select)
{
    const Binding &b = select ? g_selectHead : g_deselectHead;
    if (!ready({&b, &g_markWindowsDirty}, select ? "selectHeads" : "deselectHeads") || !onGuiThread("selectHeads")) return -1;
    if (to < from) to = from;
    int n = 0;
    for (int h = from; h <= to; ++h) n += fn<int (*)(uint32_t)>(b)(uint32_t(h)) ? 1 : 0;
    fn<void (*)()>(g_markWindowsDirty)();
    log(QStringLiteral("%1 heads %2..%3: %4 matched").arg(select ? "select" : "deselect").arg(from).arg(to).arg(n));
    return n;
}

bool deselectAll()
{
    if (!ready({&g_deselectAll, &g_markWindowsDirty}, "deselectAll") || !onGuiThread("deselectAll")) return false;
    fn<void (*)()>(g_deselectAll)();
    fn<void (*)()>(g_markWindowsDirty)();
    return true;
}

bool selectGroup(int group)
{
    if (!ready({&g_selectGroup, &g_markWindowsDirty}, "selectGroup") || !onGuiThread("selectGroup")) return false;
    fn<void (*)(uint32_t)>(g_selectGroup)(uint32_t(group));
    fn<void (*)()>(g_markWindowsDirty)();
    return true;
}

namespace {
// Mirrors the 5H/6H handlers: timing_init(NULL, t); optional fade in ms + "time set" flag.
bool setAttrSelected(uint32_t attr, uint32_t value, double fadeSec)
{
    uint32_t timing[8] = {}; // timing_init writes 6 words (24 bytes); extra slack
    fn<int (*)(const char *, uint32_t *)>(g_timingInit)(nullptr, timing);
    if (fadeSec >= 0) {
        timing[0] = uint32_t(fadeSec * 1000.0);
        reinterpret_cast<uint8_t *>(timing)[0x14] |= 0x01; // handler: *(u64*)(t+0x12) |= 0x10000
    }
    fn<void (*)(uint32_t, uint32_t, uint32_t *, int)>(g_setAttr)(attr, value, timing, 0);
    fn<void (*)()>(g_markWindowsDirty)();
    return true;
}
}

bool setIntensity(double percent, double fadeSec)
{
    if (!ready({&g_timingInit, &g_setAttr, &g_markWindowsDirty}, "setIntensity") || !onGuiThread("setIntensity")) return false;
    // MagicQ's percent -> value table. Sanity-check it before trusting it.
    auto table = reinterpret_cast<const uint8_t *>(kPercentTable + g_slide);
    bool sane = table[0] == 0 && table[100] == 255;
    for (int i = 1; sane && i <= 100; ++i) sane = table[i] >= table[i - 1];
    if (!sane) { log(QStringLiteral("native: percent table looks wrong, refusing setIntensity")); return false; }
    const int pct = qBound(0, int(percent), 100); // 5H truncates to whole percent
    setAttrSelected(0, table[pct], fadeSec);
    log(QStringLiteral("intensity %1% (value %2)%3").arg(pct).arg(table[pct])
            .arg(fadeSec >= 0 ? QStringLiteral(" fade %1s").arg(fadeSec) : QString()));
    return true;
}

bool setAttribute(int attr, int value, double fadeSec)
{
    if (attr < 0 || attr >= 64 || value < 0 || value > 255) return false; // 6H limits
    if (!ready({&g_timingInit, &g_setAttr, &g_markWindowsDirty}, "setAttribute") || !onGuiThread("setAttribute")) return false;
    setAttrSelected(uint32_t(attr), uint32_t(value), fadeSec);
    log(QStringLiteral("attribute %1 = %2").arg(attr).arg(value));
    return true;
}
// ---- reading show state -------------------------------------------------------------
// Data layout (1.9.9.1 arm64, see re/NOTES.md "Head records"):
//   0x101c30d48  heads: record array, 0xf8 bytes each, index 1..count
//   0x1023cfcbc  count: capacity of that array
//   0x101d318f0  map:   uint32[0x32002], Patch head number -> record index (0 = none)
//   0x101c30d68  first selected record (linked list, next at +0x10), one record per element
//   record +0x18 type*, +0x30 head number, +0xd8 name (char[32])
//   type   +0x10 channel count (u16), +0x3ea personality name
namespace {
constexpr uint64_t kHeadsPtr = 0x101c30d48, kHeadCount = 0x1023cfcbc, kHeadMapPtr = 0x101d318f0,
                   kSelFirst = 0x101c30d68;
constexpr uint64_t kRecSize = 0xf8;

// Reads that fail cleanly instead of crashing MagicQ if a pointer is stale.
bool safeRead(uint64_t addr, void *out, size_t n)
{
    mach_vm_size_t got = 0;
    return addr && mach_vm_read_overwrite(mach_task_self(), addr, n, mach_vm_address_t(out), &got) == KERN_SUCCESS
           && got == n;
}
template <typename T> bool rd(uint64_t addr, T *out) { return safeRead(addr, out, sizeof(T)); }

QString cstr(uint64_t addr, int max)
{
    QByteArray b(max, 0);
    if (!safeRead(addr, b.data(), size_t(max))) return {};
    return QString::fromUtf8(b.constData(), qstrnlen(b.constData(), size_t(max))).trimmed();
}

struct Tables { uint64_t heads = 0; uint32_t count = 0; uint64_t map = 0; };
bool tables(Tables *t)
{
    if (!init() || !g_selectHead.fn) return false; // only on the verified build
    return rd(kHeadsPtr + g_slide, &t->heads) && rd(kHeadCount + g_slide, &t->count)
           && rd(kHeadMapPtr + g_slide, &t->map) && t->heads && t->map && t->count && t->count <= 0x40000;
}
}

QList<HeadInfo> heads()
{
    QList<HeadInfo> out;
    Tables t;
    if (!tables(&t) || !onGuiThread("heads")) return out;
    for (uint32_t k = 1; k <= 0x32001; ++k) {
        uint32_t idx = 0;
        if (!rd(t.map + uint64_t(k) * 4, &idx)) break;
        if (idx == 0 || idx > t.count) continue;
        const uint64_t rec = t.heads + idx * kRecSize;
        HeadInfo h;
        h.number = int(k);
        h.name = cstr(rec + 0xd8, 32);
        uint64_t type = 0;
        uint16_t ch = 0;
        if (rd(rec + 0x18, &type) && type) {
            h.personality = cstr(type + 0x3ea, 64);
            if (rd(type + 0x10, &ch)) h.channels = ch;
        }
        out << h;
    }
    return out;
}

QList<int> patchedHeads()
{
    QList<int> out;
    for (const HeadInfo &h : heads()) out << h.number;
    return out;
}

QList<int> selectedHeads(bool *ok)
{
    QList<int> out;
    if (ok) *ok = false;
    Tables t;
    if (!tables(&t) || !onGuiThread("selectedHeads")) return out;
    const uint64_t lo = t.heads + kRecSize, hi = t.heads + (uint64_t(t.count) + 1) * kRecSize;
    uint64_t node = 0;
    if (!rd(kSelFirst + g_slide, &node)) return out;
    QSet<int> seen;
    for (uint32_t steps = 0; node; ++steps) {
        // Must be a record inside the array, and the walk must terminate.
        if (node < lo || node >= hi || (node - t.heads) % kRecSize || steps > t.count) return {};
        uint32_t number = 0;
        if (!rd(node + 0x30, &number) || !rd(node + 0x10, &node)) return {};
        if (!seen.contains(int(number))) { seen.insert(int(number)); out << int(number); }
    }
    if (ok) *ok = true;
    return out;
}

// ---- playbacks / cue stacks (see re/NOTES.md "Playbacks") ----------------------------
namespace {
constexpr uint64_t kPbLevel = 0x101a19930, kPbActive = 0x101a19ac4, kPbCue = 0x101a19c58, kPbGo = 0x101a1a114,
                   kPbStacks = 0x101a1fd70;
constexpr uint64_t kCueEntrySize = 0x70;
}

bool readPlaybackFrame(PlaybackFrame *f)
{
    f->ok = false;
    if (!init() || !g_selectHead.fn) return false; // only on the verified build
    const uint64_t s = uint64_t(g_slide);
    f->ok = safeRead(kPbLevel + s, f->level, sizeof f->level) && safeRead(kPbActive + s, f->active, sizeof f->active)
            && safeRead(kPbCue + s, f->cue, sizeof f->cue) && safeRead(kPbGo + s, f->go, sizeof f->go);
    return f->ok;
}

CueInfo cueInfo(int pb, int cueIndex)
{
    CueInfo ci;
    if (pb < 0 || pb >= kPlaybacks || !init() || !g_selectHead.fn) return ci;
    uint64_t stack = 0, cues = 0;
    uint16_t count = 0;
    if (!rd(kPbStacks + uint64_t(g_slide) + uint64_t(pb) * 8, &stack) || !stack) return ci;
    if (!rd(stack + 0x08, &cues) || !rd(stack + 0x18, &count) || !cues) return ci;
    ci.count = count;
    ci.ok = true;
    if (cueIndex < 0 || cueIndex >= count) return ci;
    uint8_t e[kCueEntrySize];
    if (!safeRead(cues + uint64_t(cueIndex) * kCueEntrySize, e, sizeof e)) return ci;
    float id;
    memcpy(&id, e, sizeof id);
    ci.index = cueIndex;
    ci.id = double(id);
    ci.text = QString::fromUtf8(reinterpret_cast<const char *>(e + 4), qstrnlen(reinterpret_cast<const char *>(e + 4), 16)).trimmed();
    return ci;
}

// DEBUG ONLY (MAGICPLUG_DEBUG=1): safe read of MagicQ memory for reverse engineering.
// base = unslid static address; deref = read the pointer stored there first; then + offset.
QByteArray debugRead(uint64_t base, bool deref, qint64 offset, int len, QString *err)
{
    if (qEnvironmentVariableIntValue("MAGICPLUG_DEBUG") != 1) { *err = QStringLiteral("debug disabled"); return {}; }
    if (!init()) { *err = g_status; return {}; }
    if (len <= 0 || len > 65536) { *err = QStringLiteral("len 1..65536"); return {}; }
    uint64_t addr = base + uint64_t(g_slide);
    if (deref && !rd(addr, &addr)) { *err = QStringLiteral("cannot read pointer"); return {}; }
    addr += uint64_t(offset);
    QByteArray buf(len, 0);
    if (!safeRead(addr, buf.data(), size_t(len))) { *err = QStringLiteral("unreadable 0x%1").arg(addr, 0, 16); return {}; }
    return buf;
}
#else
bool readPlaybackFrame(PlaybackFrame *f) { f->ok = false; return false; }
CueInfo cueInfo(int, int) { return {}; }
QByteArray debugRead(uint64_t, bool, qint64, int, QString *err) { *err = QStringLiteral("unsupported"); return {}; }
QList<HeadInfo> heads() { return {}; }
QList<int> patchedHeads() { return {}; }
QList<int> selectedHeads(bool *ok) { if (ok) *ok = false; return {}; }
int selectHeads(int, int, bool) { return -1; }
bool deselectAll() { return false; }
bool selectGroup(int) { return false; }
bool setIntensity(double, double) { return false; }
bool setAttribute(int, int, double) { return false; }
#endif

} // namespace magicplug::native
