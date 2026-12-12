// Bindings to MagicQ internals. This is the ONLY place that knows addresses.
// Findings and how they were derived: the maintainer's local notes (not published).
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

// void pb_activate(uint pb, int, uint)   (A / G on an inactive playback: (pb,0,0))
Binding g_pbActivate{"pb_activate", 0x1006de8c0,
    "ff4302d1fc6f03a9fa6704a9f85f05a9f65706a9f44f07a9fd7b08a9fd030291"
    "f30300aa169a00b0d6c23591c05a60f8202d00b4086c4239e82c0837f4990090"};

// void pb_go(uint pb)   (G on an active playback)
Binding g_pbGo{"pb_go", 0x1006e0f44,
    "ffc301d1fa6702a9f85f03a9f65704a9f44f05a9fd7b06a9fd830191f30300aa"
    "96aa00d0d6d23091c102407961001037e00313aad4c5fe97f79900f0f7c23591"};

// ulong pb_release(uint pb, int useTime, int)   (R: (pb,0,0))
Binding g_pbRelease{"pb_release", 0x1006dde40,
    "ff4302d1e923026dfc6f03a9fa6704a9f85f05a9f65706a9f44f07a9fd7b08a9"
    "fd030291f60302aaf70301aaf30300aa970dee971b9a00d07bc33591685b73f8"};

// void pb_set_level(uint pb, uint level /*0..256*/)   (L; same array the fader writes)
Binding g_pbSetLevel{"pb_set_level", 0x1006dfb6c,
    "f657bda9f44f01a9fd7b02a9fd830091e89900d008c13d9115d96078bf02016b"
    "80030054f30301aaf40300aa967e40930179367888aa00f008e1309108014039"};

// void pb_fader_feedback(uint pb, uint level, int)   (L calls it after set_level with 1)
Binding g_pbFaderFeedback{"pb_fader_feedback", 0x10069e284,
    "f44fbea9fd7b01a9fd430091f30302aaf40301aaa411ef97c000f837e10314aa"
    "e20313aafd7b41a9f44fc2a8a6ffff17fd7b41a9f44fc2a8c0035fd6f657bda9"};

// void go_to_cue(uint pb, uint cueIndex, int, ulong)   (B/F/J: (pb, idx, 1, 0))
Binding g_pbGoToCue{"pb_go_to_cue", 0x1006df478,
    "f85fbca9f65701a9f44f02a9fd7b03a9fdc30091169a0090d6c23591c85a60f8"
    "881000b4093140793f00096b22100054f40303aaf50302aaf30300aa01690479"};

// The on-screen fader panel emulates console hardware. Dragging fader f to pos (0..255) does:
//   panel_set_fader(f, pos)    DAT_101e51946[f] = pos, redraws that fader item
//   panel_fader_input(f, pos)  queues the 3-byte "fader moved" message in the front-panel input
//                              ring buffer; MagicQ's main loop handles it like a hardware fader
//                              (console lock, pick-up via fader_moved, …)
Binding g_panelSetFader{"panel_set_fader", 0x1004e181c,
    "1ff00071e803005488cb0090081925910159207868cb009008695e79083d0012"
    "1f21007100184c7a0499467aa002005468cb009008394fb91f0500712b020054"};

Binding g_panelFaderInput{"panel_fader_input", 0x100657b18,
    "fc6fbaa9fa6701a9f85f02a9f65703a9f44f04a9fd7b05a9fd430191f30301aa"
    "f40300aa68890090089d2991290019320901003909781f53291c073329011932"};

// int pb_record(uint pb0, uint mode, uint 0, uint notPlain, float cueId): what Remote Protocol 200..203H call.
// mode 0 + notPlain 0 = record (next free / given id), 0+1 = replace, 1+1 = merge, 2+1 = remove.
// Saves/restores the command line and record-mode globals itself; status text left in 0x101951670.
Binding g_pbRecord{"pb_record", 0x1006e69e0,
    "e923b96dfc6f01a9fa6702a9f85f03a9f65704a9f44f05a9fd7b06a9fd830191097e8252f08100b010fe43f900023fd6ff0740d1ffc30fd11f24037169000054"};

// Cue editing, as the Cue window does it (FUN_10063def8, head value edit):
//   user_may_edit(channel) -> cue_set_channel(channel, value, 0, nullptr, &cueStore[Q])
//   -> cue+0x8c |= 1 -> cues_refresh() -> cue_changed(cue)
// int cue_set_channel(uint chanRec, u8 value, u16 extra, void *times, Cue **slot): insert/update, reallocates the cue.
Binding g_cueSetChannel{"cue_set_channel", 0x100237c84,
    "ffc301d1fc6f01a9fa6702a9f85f03a9f65704a9f44f05a9fd7b06a9fd830191f30304aaf50303aaf60302aaf80301aa"};
// void cues_refresh(): reloads running playback steps whose cues are flagged modified, network sync.
Binding g_cuesRefresh{"cues_refresh", 0x1006e6020, "48e7009008e13691080140f9298b00d02aa144f91f010aeba100005428008052"};
// int cue_changed(Cue *): revision counter, backup/undo bookkeeping.
Binding g_cueChanged{"cue_changed", 0x100241888, "800600b4f657bda9f44f01a9fd7b02a9fd830091f30300aad4d700f0948a1891"};
// int user_may_edit(uint chanRec): per-user head permissions (tail-calls FUN_1002aba50 with the current user).
Binding g_userMayEdit{"user_may_edit", 0x1002abc00, "88d400b008d12d910101407991ffff17f657bda9f44f01a9fd7b02a9fd830091"};

// Creating a cue in the cue store and attaching it to a playback, as the timecode "create cues"
// loop does (FUN_100532bdc): free_q -> cue_alloc(Q,0,0) -> default times -> +0x8c|=1 -> store slot
// -> pb_add_cue(pageOf[pb], pb, Q, 0).
// uint free_q(uint start): first free cue store number (also sets the "current Q" global 0x101d3c26e).
Binding g_freeQ{"free_q", 0x1002871bc,
    "ff8301d1f44f04a9fd7b05a9fd43019148cd00f0090558791f0400710a849f1aa8d500b00bdd44793f01007169018a1a"};
// Cue *cue_alloc(u16 Q, uint entries, uint times): zeroed cue, header set, revision 1. Not registered.
Binding g_cueAlloc{"cue_alloc", 0x10017e84c, "ff0302d1f85f04a9f65705a9f44f06a9fd7b07a9fdc30191f60302aaf50301aa"};
// void cue_summary(Cue *): recompute max times / content flags.
Binding g_cueSummary{"cue_summary", 0x10028ac38, "202200b4ffc301d1fc6f01a9fa6702a9f85f03a9f65704a9f44f05a9fd7b06a9"};
// int pb_add_cue(uint page, uint pb0, uint Q, uint flag): add store cue Q as a step on the playback
// (creates the stack if needed); cue id from the command line (empty = next), via FUN_1001a73f8.
Binding g_pbAddCue{"pb_add_cue", 0x1001a7c8c, "3f240371a804005468d000f008210591085962f8280400b4fa67bba9f85f01a9"};

// Removing a step, as the Cue Stack window does after "Remove Cue id … Are you sure?" (FUN_100537de8):
// pb_remove_step(stack, idx, 1) -> stack+0x234 (current) reset if out of range -> pb_fix_cue_index()
// -> stack+0x228 |= 8 -> stack_changed(stack) -> cues_refresh(). The cue stays in the cue store.
Binding g_pbRemoveStep{"pb_remove_step", 0x1001a943c, "e01a00b4fa67bba9f85f01a9f65702a9f44f03a9fd7b04a9fd030191f50301aa"};
Binding g_pbFixCueIndex{"pb_fix_cue_index", 0x1006e8bdc, "080080d2a99900f029c135918a9900b04a61319104000014080500911f2903f1"};
Binding g_stackChanged{"stack_changed", 0x10024195c,
    "600600b4f657bda9f44f01a9fd7b02a9fd830091f30300aad4d700f0948a18918802407968000034210080520a000014684a40b9080500110900801268260929"};
// int cue_delete(uint Q, int force): force 0 refuses if a stack step or FX uses the cue ("Cue used in stack %i");
// then network sync, free, store slot = 0.
Binding g_cueDelete{"cue_delete", 0x10028b5d0, "f657bda9f44f01a9fd7b02a9fd830091f30300aae0feff976001003455c900f0"};
// void cues_recount(): recount how many steps use each cue (cue+0x90).
Binding g_cuesRecount{"cues_recount", 0x10028fd3c, "28c900f008210591092100910ae28452030000144a0500f1a00000542b8540f8"};

// Execute window ("View Execute"): exec grids at 0x101bf55e0[1..100]. Grid: +0xc u16 cols, +0xe u16 rows,
// +0x170 Item*[cols*rows], +0xb4 name[16]. Item: +1 flags, +6 u16 type, +8 u32 target, +0x18 name[16].
// exec_activate / exec_release are what MagicQ's playback-button exec grids, exec groups and the 74H
// Remote Protocol code call; they hand the item to the window that owns it (cue stacks, palettes, ...).
Binding g_execActivate{"exec_activate", 0x100697df8, "e8aa00d008811791085960f8880300b4f657bda9f44f01a9fd7b02a9fd830091"};
Binding g_execRelease{"exec_release", 0x100695b9c, "08ab009008811791085960f8680300b4ff0301d1f44f02a9fd7b03a9fdc30091"};
// int exec_cell_info(int window 0x1b, uint grid, uint item, CellInfo *out, char *nameOut): what the
// Execute window draws for an item (state, level, colour, text); also used by its remote feedback.
Binding g_execCellInfo{"exec_cell_info", 0x10053d710, "880801f008a1049109d1208b280140f9680700b4f657bda9f44f01a9fd7b02a9"};
// int exec_window_press(int window 0x1b, uint grid, uint item): the Execute window's own touch handler
// (FUN_10053d924 on the window object): toggles, solos, opens the target as the UI does.
// Flash items: the Execute window calls these on key down (0x13d -> flash_on) / up (0x13e -> flash_off)
// for every item; both do nothing unless the item is a flash item.
Binding g_execFlashUp{"exec_flash_off", 0x10069a484,
    "c8aa00f008811791085960f8280200b4f657bda9f44f01a9fd7b02a9fd830091091940790a1d4079497d091b3f00096bc200005408b940f9155961f8550400b4"};
Binding g_execFlashDown{"exec_flash_on", 0x10069a614,
    "c8aa00f008811791085960f8280200b4f657bda9f44f01a9fd7b02a9fd830091091940790a1d4079497d091b3f00096bc200005408b940f9145961f8540500b4"};
Binding g_execWindowPress{"exec_window_press", 0x10053d8e8, "880801f008a1049109d1208b280140f9280100b40a0540b9ea000034290540f9"};

// uint pb_timecode(uint pb)   (0-based; the time the Cue Stack window shows: internal timecode for an active
// stack set to Internal, external timecode minus the stack's offset for one set to External)
Binding g_pbTimecode{"pb_timecode", 0x1006f4ca4,
    "f44fbea9fd7b01a9fd4300911f24037128060054539900f073c23591685a60f8"
    "a80500b4094d423909062837299900b029112b9129596078e9040034c9e600d0"};

// void pb_timecode_set(uint pb, uint tc)   (Cue Stack window: type a time, press soft button X)
// Internal: sets the stack's clock (and its paused value), then lets the stack follow the new time.
Binding g_pbTimecodeSet{"pb_timecode_set", 0x1006f4a34,
    "f44fbea9fd7b01a9fd4300911f240371c8080054489900f008c13591135960f8"
    "530800b4684e423928062837615a02b9e8a900f00891049108014039c8000036"};

// int pb_timecode_play(uint pb)   (macro I1001; GO on a paused timecode stack) -> 1 if it was paused
Binding g_pbTimecodePlay{"pb_timecode_play", 0x1006f4e2c,
    "1f2403716900005400008052c0035fd6f44fbea9fd7b01a9fd430091489900f0"
    "08c13591135960f8b30800b4684e423928062837682a42b92808603608791312"};

// int pb_timecode_pause(uint pb)  (macro I1000; PAUSE on a running timecode stack) -> 1 if it was running
Binding g_pbTimecodePause{"pb_timecode_pause", 0x1006f4f78,
    "1f2403716900005400008052c0035fd6f657bda9f44f01a9fd7b02a9fd830091"
    "549900f094c23591935a60f8730500b4684e4239a804283768a64839e8042037"};

// void tc_set_current(uint tc)   (macro Q, Setup/Exec simulator "Set TC"): main timecode = tc, flags |= 2
Binding g_tcSetCurrent{"tc_set_current", 0x1002b3cc0, "c80801f008413791490080520831e9b8c80801f00821379100fd9f8820008052"};
// void tc_generate(int enable, int setValue, uint tc)   (macros W0/W1 = (on,0,0), Q = (1,1,tc)): all generators
Binding g_tcGenerate{"tc_generate", 0x1004ff150,
    "f657bda9f44f01a9fd7b02a9fd830091f30302aaf50301aaf40300aa28cb00b0"
    "08615679e800003428cb00b000715679e10314aae20315aae30313aa7bffff97"};
// void window_dirty(uint window)   (4 = Setup; what the simulator soft buttons call)
Binding g_windowDirty{"window_dirty", 0x10071b764, "1fd00071a8000054a8f900f008a13d912900805209592078c0035fd6"};
// int stack_set_tc_offset(stack *, int)   (SHIFT + encoder D in the Cue Stack window; also the stack's TC tracks)
Binding g_stackSetTcOffset{"stack_set_tc_offset", 0x1001aee5c,
    "e00a00b4f44fbea9fd7b01a9fd430091f30300aa019801b90834407954d100f0"
    "94a20f91a80000b4807a68f8600000b4013800b9194e0294683a4079c80000b4"};
// void stacks_apply(void)   (after a stack option change: re-syncs playbacks whose stack has +0x228 bit 3)
Binding g_stacksApply{"stacks_apply", 0x1006e6020,
    "48e7009008e13691080140f9298b00d02aa144f91f010aeba10000542800805289eb00d028d91179c0035fd6"};
// void stack_windows_dirty(void)
Binding g_stackWindowsDirty{"stack_windows_dirty", 0x10071ba60, "a8f900f008113e912900805209010079093100790945007909750079c0035fd6"};

// void stack_recalc_times(stack *)   (cumulative step times, +0x58 of each step)
Binding g_stackRecalcTimes{"stack_recalc_times", 0x1001a926c,
    "e00600b4fa67bba9f85f01a9f65702a9f44f03a9fd7b04a9fd030191f30300aa"
    "0830407908050034000080521500805214008052690640f93761019116008452"};
// void stack_recalc_flags(stack *)   (stack +0x228 bits 5..7 from its steps; bit 7 = has Tc steps)
Binding g_stackRecalcFlags{"stack_recalc_flags", 0x1001a9bdc,
    "800300b4082842b90b7118120b2802b90a304079ea020034090440f9480900125f2100718202005448020034297100910300001408050071c00100542a0547b8"};

// void cue_recalc_times(cue *)   (summary +0x44 delay, +0x46 fade, … from the per-group times)
Binding g_cueRecalcTimes{"cue_recalc_times", 0x10028ac38,
    "202200b4ffc301d1fc6f01a9fa6702a9f85f03a9f65704a9f44f05a9fd7b06a9"
    "fd830191e70300aa1f5000b908584079001440fd095c40790a5440790b504079"};
// void refresh_soon(void)   (schedules a refresh ~33 ms later; the Timeline calls it after a time edit)
Binding g_refreshSoon{"refresh_soon", 0x1002aaa0c, "2809019008e13691000140fd00d8617ee81b9cd26861b2f22855d5f20808e8f20101679e0028611e00b8e17ee8"};

Binding *const kBindings[] = {&g_cueRecalcTimes, &g_refreshSoon, &g_stackRecalcTimes, &g_stackRecalcFlags, &g_pbTimecode, &g_pbTimecodeSet, &g_pbTimecodePlay, &g_pbTimecodePause, &g_tcSetCurrent,
                              &g_tcGenerate, &g_windowDirty, &g_stackSetTcOffset, &g_stacksApply, &g_stackWindowsDirty, &g_remoteExecLocal, &g_clearProgrammer, &g_resetProgCache, &g_selectHead,
                              &g_deselectHead, &g_deselectAll, &g_selectGroup, &g_markWindowsDirty,
                              &g_timingInit, &g_setAttr, &g_pbActivate, &g_pbGo, &g_pbRelease,
                              &g_pbSetLevel, &g_pbFaderFeedback, &g_pbGoToCue, &g_panelSetFader, &g_panelFaderInput,
                              &g_pbRecord, &g_cueSetChannel, &g_cuesRefresh, &g_cueChanged, &g_userMayEdit,
                              &g_freeQ, &g_cueAlloc, &g_cueSummary, &g_pbAddCue,
                              &g_pbRemoveStep, &g_pbFixCueIndex, &g_stackChanged, &g_cueDelete, &g_cuesRecount,
                              &g_execActivate, &g_execRelease, &g_execCellInfo, &g_execWindowPress,
                              &g_execFlashDown, &g_execFlashUp};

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
// Data layout (1.9.9.1 arm64):
//   0x101c30d48  heads: record array, 0xf8 bytes each, index 1..count
//   0x1023cfcbc  count: capacity of that array
//   0x101d318f0  map:   uint32[0x32002], Patch head number -> record index (0 = none)
//   0x101c30d68  first selected record (linked list, next at +0x10), one record per element
//   record +0x18 type*, +0x30 head number, +0xd8 name (char[32])
//   type   +0x10 channel count (u16), +0x3ea personality name
namespace {
constexpr uint64_t kHeadsPtr = 0x101c30d48, kHeadCount = 0x1023cfcbc, kHeadMapPtr = 0x101d318f0,
                   kSelFirst = 0x101c30d68, kProgFirst = 0x101c30d50, kProgCount = 0x101d31c8c;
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
        // After loading another show the number map keeps stale entries; MagicQ treats a record
        // without a type (personality) as "not patched" (select_head checks +0x18 too).
        uint64_t type = 0;
        if (!rd(rec + 0x18, &type) || !type) continue;
        HeadInfo h;
        h.number = int(k);
        h.name = cstr(rec + 0xd8, 32);
        uint16_t ch = 0;
        h.personality = cstr(type + 0x3ea, 64);
        if (rd(type + 0x10, &ch)) h.channels = ch;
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

// ---- playbacks / cue stacks ----------------------------
namespace {
constexpr uint64_t kPbLevel = 0x101a19930, kPbActive = 0x101a19ac4, kPbCue = 0x101a19c58, kPbGo = 0x101a1a114,
                   kPbStacks = 0x101a1fd70;
constexpr uint64_t kCueEntrySize = 0x70;
// Fader state: 0xca entries of 0x28 bytes at 0x102431858. +0 position (0..255), +4 level it
// controls, +8 pick-up state (bit0 matched, bit1 above), +0xc assignment type, +0x10 target.
constexpr uint64_t kFaders = 0x102431858;
constexpr uint64_t kConsoleLocked = 0x101c334aa;
constexpr uint64_t kPanelFaderPos = 0x101e51946; // uint16[0x3d], on-screen fader positions 0..255
constexpr uint64_t kFaderEntrySize = 0x28;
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

// ---- playback control: mirrors the A/G/R/L/J remote handlers, minus their gate ----------
// The remote gate (FUN_1006513bc) is feature_enabled(1) + licence/hardware limits on playback
// numbers. We never call or copy that licence logic; instead we only control playbacks 1..10,
// which that gate (and MagicQ PC's UI) always allows.
namespace {
PbResult pbCheck(int pb1, std::initializer_list<const Binding *> need, const char *what, int *pb)
{
    if (pb1 < 1 || pb1 > kControllablePlaybacks) return PbResult::NotAllowed;
    if (!ready(need, what) || !onGuiThread(what)) return PbResult::Unavailable;
    *pb = pb1 - 1;
    return PbResult::Ok;
}
uint64_t stackOf(int pb)
{
    uint64_t st = 0;
    rd(kPbStacks + uint64_t(g_slide) + uint64_t(pb) * 8, &st);
    return st;
}
int16_t pbShort(uint64_t arr, int pb)
{
    int16_t v = 0;
    rd(arr + uint64_t(g_slide) + uint64_t(pb) * 2, &v);
    return v;
}
}

PbResult playbackGo(int pb1)
{
    int pb;
    if (auto r = pbCheck(pb1, {&g_pbGo, &g_pbActivate}, "playbackGo", &pb); r != PbResult::Ok) return r;
    if (!stackOf(pb)) return PbResult::NoStack;
    if (pbShort(kPbActive, pb)) fn<void (*)(uint32_t)>(g_pbGo)(uint32_t(pb));
    else fn<void (*)(uint32_t, int, uint32_t)>(g_pbActivate)(uint32_t(pb), 0, 0);
    log(QStringLiteral("playback %1 go").arg(pb1));
    return PbResult::Ok;
}

PbResult playbackRelease(int pb1)
{
    int pb;
    if (auto r = pbCheck(pb1, {&g_pbRelease}, "playbackRelease", &pb); r != PbResult::Ok) return r;
    if (!pbShort(kPbActive, pb)) return PbResult::NotActive;
    fn<uint64_t (*)(uint32_t, int, int)>(g_pbRelease)(uint32_t(pb), 0, 0);
    log(QStringLiteral("playback %1 release").arg(pb1));
    return PbResult::Ok;
}

PbResult playbackLevel(int pb1, double percent)
{
    int pb;
    if (auto r = pbCheck(pb1, {&g_pbSetLevel, &g_pbFaderFeedback}, "playbackLevel", &pb); r != PbResult::Ok) return r;
    if (!stackOf(pb)) return PbResult::NoStack;
    const uint32_t level = uint32_t(qBound(0.0, percent, 100.0) * 256.0 / 100.0); // L handler's formula
    fn<void (*)(uint32_t, uint32_t)>(g_pbSetLevel)(uint32_t(pb), level);
    fn<void (*)(uint32_t, uint32_t, int)>(g_pbFaderFeedback)(uint32_t(pb), level, 1);
    return PbResult::Ok; // not logged: plugins may call this many times per second
}

PbResult playbackJump(int pb1, int cueIndex)
{
    int pb;
    if (auto r = pbCheck(pb1, {&g_pbGoToCue}, "playbackJump", &pb); r != PbResult::Ok) return r;
    const CueInfo ci = cueInfo(pb, 0);
    if (!ci.ok || ci.count == 0) return PbResult::NoStack;
    if (cueIndex < 0 || cueIndex >= ci.count) return PbResult::BadCue;
    fn<void (*)(uint32_t, uint32_t, int, uint64_t)>(g_pbGoToCue)(uint32_t(pb), uint32_t(cueIndex), 1, 0);
    log(QStringLiteral("playback %1 jump to cue index %2").arg(pb1).arg(cueIndex));
    return PbResult::Ok;
}

PbResult faderMove(int fader1, double percent)
{
    if (fader1 < 1 || fader1 > kControllablePlaybacks) return PbResult::NotAllowed;
    if (!ready({&g_panelSetFader, &g_panelFaderInput}, "faderMove") || !onGuiThread("faderMove"))
        return PbResult::Unavailable;
    uint8_t locked = 0; // MagicQ also refuses it ("Console is locked"); answer the plugin clearly
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) return PbResult::Locked;
    const uint32_t pos = uint32_t(qRound(qBound(0.0, percent, 100.0) * 255.0 / 100.0));
    // Exactly what a drag on the on-screen fader does.
    fn<void (*)(uint32_t, uint16_t)>(g_panelSetFader)(uint32_t(fader1 - 1), uint16_t(pos));
    fn<void (*)(uint32_t, uint32_t)>(g_panelFaderInput)(uint32_t(fader1 - 1), pos);
    return PbResult::Ok;
}

int faderPosition(int fader1)
{
    uint32_t pos = 0;
    if (fader1 < 1 || fader1 > kControllablePlaybacks || !init() || !g_panelSetFader.fn) return -1;
    uint16_t panel = 0; // on-screen position written by panel_set_fader / drags
    if (!rd(kPanelFaderPos + uint64_t(g_slide) + uint64_t(fader1 - 1) * 2, &panel)) return -1;
    pos = panel;
    return qRound(qMin(pos, 255u) * 100.0 / 255.0);
}

int cueIndexById(int pb1, double id)
{
    const int pb = pb1 - 1;
    const CueInfo first = cueInfo(pb, 0);
    for (int i = 0; first.ok && i < first.count; ++i)
        if (qAbs(cueInfo(pb, i).id - id) < 0.0005) return i;
    return -1;
}

constexpr uint64_t kCueStore = 0x101bb6148; // Cue *[] indexed by Q
constexpr int kMaxQ = 10000;

// Fold each fine channel into its coarse partner (same head + attribute, the channel before it).
QList<ProgValue> foldFine(const QList<ProgValue> &in)
{
    QList<ProgValue> merged;
    QList<ProgValue> fines;
    for (const ProgValue &v : in) (v.isFine ? fines : merged) << v;
    for (const ProgValue &f : std::as_const(fines)) {
        bool paired = false;
        for (ProgValue &c : merged)
            if (c.head == f.head && c.attr == f.attr && c.channel == f.channel - 1 && c.sixteenBit) {
                c.fine = f.value;
                paired = true;
                break;
            }
        if (!paired) merged << f; // keep it visible rather than dropping data
    }
    return merged;
}

// Programmer contents: linked list of channel records (first 0x101c30d50, next at +0x08), the
// list prog_remove_channel (FUN_100276294) unlinks from. Record +0x68 bit1 = in programmer,
// +0x30 head number, +0x20 channel within head, +0x3c attribute, +0x72 value (0..255).
QList<ProgValue> programmer(bool *ok)
{
    QList<ProgValue> out;
    if (ok) *ok = false;
    Tables t;
    if (!tables(&t) || !onGuiThread("programmer")) return out;
    const uint64_t lo = t.heads + kRecSize, hi = t.heads + (uint64_t(t.count) + 1) * kRecSize;
    uint64_t node = 0;
    if (!rd(kProgFirst + g_slide, &node)) return out;
    for (uint32_t steps = 0; node; ++steps) {
        if (node < lo || node >= hi || (node - t.heads) % kRecSize || steps > t.count) return {};
        uint32_t head = 0, attr = 0, flags = 0, kind = 0;
        uint16_t chan = 0;
        uint8_t value = 0;
        if (!rd(node + 0x30, &head) || !rd(node + 0x3c, &attr) || !rd(node + 0x68, &flags) || !rd(node + 0x20, &chan)
            || !rd(node + 0x34, &kind) || !rd(node + 0x72, &value) || !rd(node + 0x08, &node))
            return {};
        if (!(flags & 0x2)) continue; // not (any longer) in the programmer
        ProgValue v{int(head), int(chan), int(attr), int(value)};
        v.isFine = kind & 0x8;        // +0x34 bit3: fine channel of a 16-bit attribute
        v.sixteenBit = kind & 0x4;    // +0x34 bit2: coarse channel of a 16-bit attribute
        out << v;
    }
    if (ok) *ok = true;
    return foldFine(out);
}

RecordResult recordCue(int pb1, RecordMode mode, double cueId)
{
    RecordResult out;
    if (pb1 < 1 || pb1 > kControllablePlaybacks) { out.result = PbResult::NotAllowed; return out; }
    if (!ready({&g_pbRecord}, "recordCue") || !onGuiThread("recordCue")) { out.result = PbResult::Unavailable; return out; }
    uint8_t locked = 0;
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) { out.result = PbResult::Locked; return out; }
    uint32_t m = 0, notPlain = 1;
    switch (mode) {
    case RecordMode::New: m = 0; notPlain = 0; break;
    case RecordMode::Replace: m = 0; break;
    case RecordMode::Merge: m = 1; break;
    case RecordMode::Remove: m = 2; break;
    }
    const uint64_t msgAddr = 0x101951670 + uint64_t(g_slide);
    const QString msgBefore = cstr(msgAddr, 256);
    const int ok = fn<int (*)(uint32_t, uint32_t, uint32_t, uint32_t, float)>(g_pbRecord)(
        uint32_t(pb1 - 1), m, 0, notPlain, float(cueId));
    const QString msg = cstr(msgAddr, 256);
    // On success MagicQ always rewrites it; on early refusal it may be left from the last record.
    if (ok || msg != msgBefore) out.message = msg.trimmed();
    out.result = ok ? PbResult::Ok : PbResult::Refused;
    return out;
}

// Cue store slot (&cueStore[Q]) of the cue with id cueId on playback pb1; 0 if none.
uint64_t cueSlot(int pb1, double cueId, PbResult *why)
{
    uint64_t stack = 0, entries = 0;
    uint16_t count = 0;
    *why = PbResult::NoStack;
    if (!rd(kPbStacks + uint64_t(g_slide) + uint64_t(pb1 - 1) * 8, &stack) || !stack || !rd(stack + 0x08, &entries)
        || !rd(stack + 0x18, &count) || !entries)
        return 0;
    *why = PbResult::BadCue;
    for (uint16_t i = 0; i < count; ++i) {
        float id = 0;
        uint16_t q = 0;
        if (!rd(entries + uint64_t(i) * kCueEntrySize, &id) || !rd(entries + uint64_t(i) * kCueEntrySize + 0x14, &q)) return 0;
        if (qAbs(double(id) - cueId) >= 0.0005) continue;
        if (q == 0 || q > 10000) return 0;
        const uint64_t slot = kCueStore + uint64_t(g_slide) + uint64_t(q) * 8;
        uint64_t cue = 0;
        return (rd(slot, &cue) && cue) ? slot : 0;
    }
    return 0;
}

// Store slot of cue Q, 0 if Q is out of range or empty.
uint64_t qSlot(int q)
{
    if (q < 1 || q > kMaxQ) return 0;
    const uint64_t slot = kCueStore + uint64_t(g_slide) + uint64_t(q) * 8;
    uint64_t cue = 0;
    return (rd(slot, &cue) && cue) ? slot : 0;
}

QList<ProgValue> slotValues(uint64_t slot, PbResult *result);

QList<ProgValue> cueValues(int pb1, double cueId, PbResult *result)
{
    *result = PbResult::Unavailable;
    if (pb1 < 1 || pb1 > kPlaybacks) { *result = PbResult::NotAllowed; return {}; }
    if (!init() || !onGuiThread("cueValues")) return {};
    PbResult why;
    const uint64_t slot = cueSlot(pb1, cueId, &why);
    if (!slot) { *result = why; return {}; }
    return slotValues(slot, result);
}

QList<ProgValue> cueValuesQ(int q, PbResult *result)
{
    *result = PbResult::Unavailable;
    if (!init() || !onGuiThread("cueValues")) return {};
    const uint64_t slot = qSlot(q);
    if (!slot) { *result = PbResult::BadCue; return {}; }
    return slotValues(slot, result);
}

QList<ProgValue> slotValues(uint64_t slot, PbResult *result)
{
    QList<ProgValue> out;
    Tables t;
    if (!tables(&t)) return out;
    uint64_t cue = 0, entries = 0;
    uint32_t n = 0;
    if (!rd(slot, &cue) || !rd(cue + 0x08, &entries) || !rd(cue + 0x10, &n) || n > 0x100000) return out;
    for (uint32_t i = 0; i < n && entries; ++i) {
        uint32_t chan = 0;
        uint8_t value = 0;
        if (!rd(entries + uint64_t(i) * 8, &chan) || !rd(entries + uint64_t(i) * 8 + 4, &value)) return {};
        if (chan == 0 || chan > t.count) continue;
        const uint64_t rec = t.heads + uint64_t(chan) * kRecSize;
        uint32_t head = 0, attr = 0, kind = 0;
        uint16_t ch = 0;
        if (!rd(rec + 0x30, &head) || !rd(rec + 0x3c, &attr) || !rd(rec + 0x34, &kind) || !rd(rec + 0x20, &ch)) return {};
        ProgValue v{int(head), int(ch), int(attr), int(value)};
        v.isFine = kind & 0x8;
        v.sixteenBit = kind & 0x4;
        out << v;
    }
    *result = PbResult::Ok;
    return foldFine(out);
}

CueEditResult setSlotValues(uint64_t slot, const QList<CueValue> &values);

CueEditResult setCueValues(int pb1, double cueId, const QList<CueValue> &values)
{
    CueEditResult out;
    if (pb1 < 1 || pb1 > kControllablePlaybacks) { out.result = PbResult::NotAllowed; return out; }
    if (!init() || !onGuiThread("setCueValues")) return out;
    PbResult why;
    const uint64_t slot = cueSlot(pb1, cueId, &why);
    if (!slot) { out.result = why; return out; }
    return setSlotValues(slot, values);
}

CueEditResult setCueValuesQ(int q, const QList<CueValue> &values)
{
    CueEditResult out;
    if (!init() || !onGuiThread("setCueValues")) return out;
    const uint64_t slot = qSlot(q);
    if (!slot) { out.result = PbResult::BadCue; out.error = QStringLiteral("no cue Q%1 in the cue store").arg(q); return out; }
    return setSlotValues(slot, values);
}

CueEditResult setSlotValues(uint64_t slot, const QList<CueValue> &values)
{
    CueEditResult out;
    auto failWith = [&](PbResult r, const QString &msg) { out.result = r; out.error = msg; return out; };
    if (!ready({&g_cueSetChannel, &g_cuesRefresh, &g_cueChanged, &g_userMayEdit}, "setCueValues"))
        return failWith(PbResult::Unavailable, {});
    uint8_t locked = 0;
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) return failWith(PbResult::Locked, {});
    Tables t;
    if (!tables(&t)) return failWith(PbResult::Unavailable, {});
    uint64_t cue = 0;

    // Resolve every value to channel records first, so nothing is written if any value is bad.
    struct Write { uint32_t chan; uint8_t value; };
    QList<Write> writes;
    for (const CueValue &v : values) {
        uint32_t first = 0;
        if (v.head < 1 || v.head > 0x32001 || !rd(t.map + uint64_t(v.head) * 4, &first) || !first || first > t.count)
            return failWith(PbResult::BadCue, QStringLiteral("head %1 is not patched").arg(v.head));
        bool found = false;
        // A head's channel records are consecutive (all elements); stop at the next head.
        for (uint32_t idx = first; idx <= t.count && idx < first + 4096; ++idx) {
            const uint64_t rec = t.heads + uint64_t(idx) * kRecSize;
            uint32_t head = 0, attr = 0, kind = 0;
            uint64_t type = 0;
            if (!rd(rec + 0x30, &head) || head != uint32_t(v.head)) break;
            if (!rd(rec + 0x18, &type) || !type) break;
            if (!rd(rec + 0x3c, &attr) || attr != uint32_t(v.attr) || !rd(rec + 0x34, &kind)) continue;
            const bool fine = kind & 0x8;
            // Fine byte default: intensity expands 8->16 bit (255 = 255.255 = FULL, as MagicQ records it);
            // other attributes get .0, as the programmer records them.
            const int fineValue = v.fine >= 0 ? v.fine : (v.attr == 0 ? v.value : 0);
            writes << Write{idx, uint8_t(fine ? fineValue : v.value)};
            found = true;
        }
        if (!found) return failWith(PbResult::BadCue, QStringLiteral("head %1 has no attribute %2").arg(v.head).arg(v.attr));
    }
    for (const Write &w : std::as_const(writes))
        if (!fn<int (*)(uint32_t)>(g_userMayEdit)(w.chan))
            return failWith(PbResult::NotAllowed, QStringLiteral("not allowed by the current MagicQ user"));

    for (const Write &w : std::as_const(writes)) {
        if (!fn<int (*)(uint32_t, uint32_t, uint32_t, void *, uint64_t *)>(g_cueSetChannel)(
                w.chan, w.value, 0, nullptr, reinterpret_cast<uint64_t *>(slot))) {
            out.error = QStringLiteral("MagicQ could not store the value (out of memory?)");
            break; // the ones before are stored; still run the bookkeeping below
        }
        ++out.written;
    }
    if (!rd(slot, &cue) || !cue) return failWith(PbResult::Unavailable, {}); // reallocated by cue_set_channel
    *reinterpret_cast<volatile uint32_t *>(cue + 0x8c) |= 1;               // "modified", as the Cue window does
    fn<void (*)()>(g_cuesRefresh)();
    fn<int (*)(uint64_t)>(g_cueChanged)(cue);
    out.result = out.error.isEmpty() ? PbResult::Ok : PbResult::Refused;
    return out;
}

constexpr uint64_t kDefaultCueTimes = 0x101c33404; // 0x30 bytes -> cue+0x28 (setup default times)
constexpr uint64_t kCmdLine = 0x101943958, kCmdLineSize = 0x3e9;       // saved/restored like pb_record does
constexpr uint64_t kCmdTokens = 0x10194646c, kCmdTokensSize = 0xfa4;
constexpr uint64_t kPbPage = 0x101a1979c;                               // u16[202]: page shown on each playback

int createCue(const QString &name, PbResult *result)
{
    *result = PbResult::Unavailable;
    if (!ready({&g_freeQ, &g_cueAlloc, &g_cueSummary, &g_cueChanged}, "createCue") || !onGuiThread("createCue")) return 0;
    uint8_t locked = 0;
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) { *result = PbResult::Locked; return 0; }
    const uint32_t q = fn<uint32_t (*)(uint32_t)>(g_freeQ)(1);
    if (q == 0 || q > uint32_t(kMaxQ)) { *result = PbResult::Refused; return 0; } // MagicQ: "No free Qs"
    const uint64_t slot = kCueStore + uint64_t(g_slide) + uint64_t(q) * 8;
    uint64_t existing = 0;
    if (!rd(slot, &existing) || existing) { *result = PbResult::Refused; return 0; }
    auto *cue = reinterpret_cast<uint8_t *>(fn<void *(*)(uint32_t, uint32_t, uint32_t)>(g_cueAlloc)(q, 0, 0));
    if (!cue) { *result = PbResult::Refused; return 0; } // "Out of memory for scene data"
    // As the timecode "create cues" loop: default times, name, modified flag, then into the store.
    memcpy(cue + 0x28, reinterpret_cast<const void *>(kDefaultCueTimes + uint64_t(g_slide)), 0x30);
    const QByteArray n = name.toLatin1().left(15);
    memset(cue + 0x7c, 0, 16);
    memcpy(cue + 0x7c, n.constData(), size_t(n.size()));
    fn<void (*)(void *)>(g_cueSummary)(cue);
    *reinterpret_cast<uint32_t *>(cue + 0x8c) |= 1;
    *reinterpret_cast<uint64_t *>(slot) = reinterpret_cast<uint64_t>(cue);
    fn<int (*)(void *)>(g_cueChanged)(cue);
    *result = PbResult::Ok;
    return int(q);
}

PbResult attachCue(int pb1, int q, double cueId)
{
    if (pb1 < 1 || pb1 > kControllablePlaybacks) return PbResult::NotAllowed;
    if (!ready({&g_pbAddCue}, "attachCue") || !onGuiThread("attachCue")) return PbResult::Unavailable;
    uint8_t locked = 0;
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) return PbResult::Locked;
    if (!qSlot(q)) return PbResult::BadCue;
    uint16_t page = 0;
    if (!rd(kPbPage + uint64_t(g_slide) + uint64_t(pb1 - 1) * 2, &page)) return PbResult::Unavailable;
    // pb_add_cue reads the cue id from the command line: set it and restore the user's text after,
    // exactly as MagicQ's own record wrapper (FUN_1006e69e0) does.
    auto *cmd = reinterpret_cast<char *>(kCmdLine + uint64_t(g_slide));
    auto *tokens = reinterpret_cast<uint8_t *>(kCmdTokens + uint64_t(g_slide));
    QByteArray savedCmd(cmd, int(kCmdLineSize)), savedTokens(reinterpret_cast<const char *>(tokens), int(kCmdTokensSize));
    memset(cmd, 0, kCmdLineSize);
    if (cueId > 0) snprintf(cmd, kCmdLineSize, "%.3f", cueId);
    memset(tokens, 0, kCmdTokensSize);
    const int ok = fn<int (*)(uint32_t, uint32_t, uint32_t, uint32_t)>(g_pbAddCue)(page, uint32_t(pb1 - 1), uint32_t(q), 0);
    memcpy(cmd, savedCmd.constData(), kCmdLineSize);
    memcpy(tokens, savedTokens.constData(), kCmdTokensSize);
    if (ok && g_cuesRecount.fn) fn<void (*)()>(g_cuesRecount)();
    return ok ? PbResult::Ok : PbResult::Refused;
}

bool cueRevisions(QHash<int, uint32_t> *rev)
{
    rev->clear();
    if (!init() || !g_selectHead.fn) return false;
    static uint64_t slots[kMaxQ + 1];
    if (!safeRead(kCueStore + uint64_t(g_slide), slots, sizeof slots)) return false;
    for (int q = 1; q <= kMaxQ; ++q) {
        uint32_t r = 0;
        if (slots[q] && rd(slots[q] + 0x74, &r)) rev->insert(q, r);
    }
    return true;
}

bool stackRevisions(StackRev out[kPlaybacks])
{
    if (!init() || !g_selectHead.fn) return false;
    uint64_t stacks[kPlaybacks];
    if (!safeRead(kPbStacks + uint64_t(g_slide), stacks, sizeof stacks)) return false;
    for (int pb = 0; pb < kPlaybacks; ++pb) {
        out[pb] = StackRev{};
        if (!stacks[pb]) continue;
        uint16_t count = 0;
        out[pb].stack = stacks[pb];
        rd(stacks[pb] + 0x48, &out[pb].rev);
        rd(stacks[pb] + 0x18, &count);
        out[pb].count = count;
    }
    return true;
}

// ---- timecode ----------------------------------------------------------------
namespace {
constexpr uint64_t kMainTimecode = 0x1023cedc8; // u32, written atomically by MagicQ's timecode thread
constexpr uint64_t kTimecodeFlags = 0x1023cedd0; // bit 2: Timecode Simulator on (Status Display "SIMTC"), bit 3: running
constexpr uint64_t kTcGenSource = 0x1023cedec;   // macro W2: 0x10000 | playback index (0-based), else 0
constexpr uint32_t kSimOn = 4, kSimRunning = 8;
constexpr int kSetupWindow = 4;

uint32_t *tcFlags() { return reinterpret_cast<uint32_t *>(kTimecodeFlags + uint64_t(g_slide)); }

bool consoleLocked()
{
    uint8_t locked = 0;
    return rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked;
}
}

bool mainTimecode(Timecode *out)
{
    *out = Timecode{};
    if (!init() || !g_selectHead.fn) return false; // only on the verified build
    uint32_t v = 0, flags = 0;
    if (!rd(kMainTimecode + uint64_t(g_slide), &v) || !rd(kTimecodeFlags + uint64_t(g_slide), &flags)) return false;
    out->value = int32_t(v);
    out->simulator = flags & kSimOn;
    out->running = (flags & kSimOn) && (flags & kSimRunning);
    uint32_t gen = 0;
    if (rd(kTcGenSource + uint64_t(g_slide), &gen) && (gen & 0x10000)) out->generatePlayback = int(gen & 0xffff) + 1;
    return true;
}

QList<PlaybackTimecode> playbackTimecodes(bool *ok)
{
    if (ok) *ok = false;
    if (!init() || !g_pbTimecode.fn || !onGuiThread("playbackTimecodes")) return {}; // quiet: polled every 10 ms
    uint64_t stacks[kPlaybacks];
    int16_t active[kPlaybacks];
    const uint64_t s = uint64_t(g_slide);
    if (!safeRead(kPbStacks + s, stacks, sizeof stacks) || !safeRead(kPbActive + s, active, sizeof active)) return {};
    QList<PlaybackTimecode> out;
    for (int pb = 0; pb < kPlaybacks; ++pb) {
        uint8_t f93 = 0, f229 = 0;
        if (!stacks[pb] || !active[pb] || !rd(stacks[pb] + 0x93, &f93) || !rd(stacks[pb] + 0x229, &f229))
            continue;
        // Every active stack runs its internal timecode from 0 when activated, unless its "External timecode"
        // option is on (+0x93 bit 5). +0x229 bit 4: the internal timecode is stopped.
        if (f93 & 0x20) continue;
        out << PlaybackTimecode{pb + 1, int32_t(fn<uint32_t (*)(uint32_t)>(g_pbTimecode)(uint32_t(pb))), bool(f229 & 0x10)};
    }
    if (ok) *ok = true;
    return out;
}

PbResult timecodeSimulator(bool on)
{
    if (!ready({&g_windowDirty}, "timecodeSimulator") || !onGuiThread("timecodeSimulator")) return PbResult::Unavailable;
    if (consoleLocked()) return PbResult::Locked;
    // As Setup soft button Y (FUN_100526ad0 case 0x4003a): atomic bit 2, then redraw Setup.
    if (on) __atomic_fetch_or(tcFlags(), kSimOn, __ATOMIC_SEQ_CST);
    else __atomic_fetch_and(tcFlags(), ~kSimOn, __ATOMIC_SEQ_CST);
    fn<void (*)(uint32_t)>(g_windowDirty)(kSetupWindow);
    log(QStringLiteral("timecode simulator %1").arg(on ? QStringLiteral("on") : QStringLiteral("off")));
    return PbResult::Ok;
}

PbResult timecodeRun(bool run)
{
    if (!ready({&g_windowDirty}, "timecodeRun") || !onGuiThread("timecodeRun")) return PbResult::Unavailable;
    if (consoleLocked()) return PbResult::Locked;
    if (!(__atomic_load_n(tcFlags(), __ATOMIC_SEQ_CST) & kSimOn)) return PbResult::SimulatorOff;
    // As Setup soft button X with nothing typed / Execute TC items Start and Stop: atomic bit 3.
    if (run) __atomic_fetch_or(tcFlags(), kSimRunning, __ATOMIC_SEQ_CST);
    else __atomic_fetch_and(tcFlags(), ~kSimRunning, __ATOMIC_SEQ_CST);
    fn<void (*)(uint32_t)>(g_windowDirty)(kSetupWindow);
    log(QStringLiteral("timecode simulator %1").arg(run ? QStringLiteral("started") : QStringLiteral("stopped")));
    return PbResult::Ok;
}

PbResult timecodeSet(int value)
{
    if (!ready({&g_tcSetCurrent, &g_windowDirty}, "timecodeSet") || !onGuiThread("timecodeSet")) return PbResult::Unavailable;
    if (consoleLocked()) return PbResult::Locked;
    fn<void (*)(uint32_t)>(g_tcSetCurrent)(uint32_t(value));
    fn<void (*)(uint32_t)>(g_windowDirty)(kSetupWindow);
    log(QStringLiteral("timecode set to %1").arg(value));
    return PbResult::Ok;
}

PbResult timecodeGenerate(GenerateMode mode, int pb1, bool setValue, int value)
{
    if (!ready({&g_tcGenerate, &g_tcSetCurrent}, "timecodeGenerate") || !onGuiThread("timecodeGenerate")) return PbResult::Unavailable;
    if (consoleLocked()) return PbResult::Locked;
    auto *source = reinterpret_cast<uint32_t *>(kTcGenSource + uint64_t(g_slide));
    switch (mode) {
    case GenerateMode::Playback: // W2
        if (pb1 < 1 || pb1 > kControllablePlaybacks) return PbResult::NotAllowed;
        if (!stackOf(pb1 - 1)) return PbResult::NoStack;
        *source = 0x10000u | uint32_t(pb1 - 1);
        break;
    case GenerateMode::On:
        if (setValue) { // Q<tc>
            fn<void (*)(uint32_t)>(g_tcSetCurrent)(uint32_t(value));
            fn<void (*)(int, int, uint32_t)>(g_tcGenerate)(1, 1, uint32_t(value));
        } else { // W1
            fn<void (*)(int, int, uint32_t)>(g_tcGenerate)(1, 0, 0);
            *source = 0;
        }
        break;
    case GenerateMode::Off: // W0
        fn<void (*)(int, int, uint32_t)>(g_tcGenerate)(0, 0, 0);
        *source = 0;
        break;
    }
    log(QStringLiteral("timecode generation %1").arg(mode == GenerateMode::Off ? QStringLiteral("off")
                                                     : mode == GenerateMode::On ? QStringLiteral("on")
                                                                                : QStringLiteral("from playback %1").arg(pb1)));
    return PbResult::Ok;
}

PbResult stackTimecodeOptions(int pb1, StackTimecodeOptions *out)
{
    *out = StackTimecodeOptions{};
    if (pb1 < 1 || pb1 > kPlaybacks) return PbResult::NotAllowed;
    if (!init() || !g_selectHead.fn) return PbResult::Unavailable;
    const uint64_t stack = stackOf(pb1 - 1);
    if (!stack) return PbResult::NoStack;
    uint8_t f93 = 0, f99 = 0;
    int32_t off = 0;
    uint32_t in = 0, outT = 0;
    if (!rd(stack + 0x93, &f93) || !rd(stack + 0x99, &f99) || !rd(stack + 0x198, &off) || !rd(stack + 0x19c, &in)
        || !rd(stack + 0x1a0, &outT))
        return PbResult::Unavailable;
    *out = StackTimecodeOptions{bool(f93 & 0x20), off, bool(f99 & 0x20), int(in), int(outT)};
    return PbResult::Ok;
}

PbResult setStackTimecodeOptions(int pb1, const StackTimecodeChange &ch)
{
    int pb;
    if (auto r = pbCheck(pb1, {&g_stackSetTcOffset, &g_stackChanged, &g_stacksApply, &g_stackWindowsDirty},
                         "setStackTimecodeOptions", &pb); r != PbResult::Ok)
        return r;
    if (consoleLocked()) return PbResult::Locked;
    const uint64_t stack = stackOf(pb);
    if (!stack) return PbResult::NoStack;
    // Stack fields: +0x198 offset, +0x19c loop in, +0x1a0 loop out, +0x98 bit 13 loop enabled (options 0x62..0x65).
    if (ch.setOffset) fn<int (*)(uint64_t, int32_t)>(g_stackSetTcOffset)(stack, ch.offset);
    auto *loopIn = reinterpret_cast<uint32_t *>(stack + 0x19c), *loopOut = reinterpret_cast<uint32_t *>(stack + 0x1a0);
    if (ch.setLoopIn) { // option 0x64: negative -> 0, out follows if below
        *loopIn = uint32_t(std::max(ch.loopIn, 0));
        if (*loopOut < *loopIn) *loopOut = *loopIn;
    }
    if (ch.setLoopOut) { // option 0x65: in follows if above
        *loopOut = uint32_t(std::max(ch.loopOut, 0));
        if (*loopOut < *loopIn) *loopIn = *loopOut;
    }
    auto *flags98 = reinterpret_cast<uint32_t *>(stack + 0x98);
    if (ch.setLoop) *flags98 = ch.loop ? (*flags98 | 0x2000u) : (*flags98 & ~0x2000u);
    // The option setter's commit (FUN_1001b0530 tail): mark for re-sync, network sync, apply, redraw.
    *reinterpret_cast<uint32_t *>(stack + 0x228) |= 8;
    fn<int (*)(uint64_t)>(g_stackChanged)(stack);
    fn<void (*)()>(g_stacksApply)();
    fn<void (*)()>(g_stackWindowsDirty)();
    log(QStringLiteral("playback %1 timecode options changed").arg(pb1));
    return PbResult::Ok;
}

// ---- cue stack steps ----------------------------------------------------------
namespace {
// Step entry (0x70 bytes): +0 float id, +4 text[16], +0x14 u16 Q, +0x1c u32 flags, +0x20 u32 timecode.
// Flags (Cue Stack window Wait/Halt columns): 0x10000 Tc, 0x20000 Rem, 0x40000 Sch, 0x100000 Ignore TC,
// 0x4000 Follow, 0x2000 halt off ("No").
constexpr uint32_t kStepTc = 0x10000, kStepRem = 0x20000, kStepSch = 0x40000, kStepIgnoreTc = 0x100000,
                   kStepFollow = 0x4000, kStepNoHalt = 0x2000;

// Cue times are u16 in units of 0.03 s. These match MagicQ's own conversions (FUN_1002ae104 / FUN_1002ae1d4),
// including the display rounding that turns 0.09 into 0.10.
double unitsToSeconds(uint32_t units)
{
    uint32_t h = uint32_t(float(units * 100) / 33.3333f);
    if (units >= 3) {
        static const int fix[10] = {0, 4, 3, 2, 1, 0, 4, 3, 2, 1};
        h += uint32_t(fix[h % 10]);
    }
    return h / 100.0;
}
uint16_t secondsToUnits(double s)
{
    const float f = float(s);
    if (f >= 0.09f) return uint16_t(int(f * 33.3333f));
    return f < 0.059f ? uint16_t(f >= 0.029f) : 2;
}

Halt haltOf(uint32_t f)
{
    if (f & kStepTc) return Halt::Timecode;
    if (f & kStepSch) return Halt::Schedule;
    if (f & kStepRem) return Halt::Remote;
    return (f & kStepNoHalt) ? Halt::No : Halt::Yes;
}
}

PbResult stackSteps(int pb1, QList<StepInfo> *out)
{
    out->clear();
    if (pb1 < 1 || pb1 > kPlaybacks) return PbResult::NotAllowed;
    if (!init() || !g_selectHead.fn) return PbResult::Unavailable;
    const uint64_t stack = stackOf(pb1 - 1);
    uint64_t entries = 0;
    uint16_t count = 0;
    if (!stack) return PbResult::NoStack;
    if (!rd(stack + 0x08, &entries) || !rd(stack + 0x18, &count)) return PbResult::Unavailable;
    for (int i = 0; i < count && entries; ++i) {
        uint8_t e[kCueEntrySize];
        if (!safeRead(entries + uint64_t(i) * kCueEntrySize, e, sizeof e)) return PbResult::Unavailable;
        float id;
        uint16_t q;
        uint32_t flags, tc;
        memcpy(&id, e, 4);
        memcpy(&q, e + 0x14, 2);
        memcpy(&flags, e + 0x1c, 4);
        memcpy(&tc, e + 0x20, 4);
        StepInfo s;
        s.index = i;
        s.id = double(id);
        s.text = QString::fromUtf8(reinterpret_cast<const char *>(e + 4), qstrnlen(reinterpret_cast<const char *>(e + 4), 16)).trimmed();
        s.q = q;
        s.halt = haltOf(flags);
        s.ignoreTimecode = flags & kStepIgnoreTc;
        s.follow = flags & kStepFollow;
        s.timecode = int(tc);
        uint64_t cue = 0;
        uint16_t delay = 0, fade = 0;
        if (q && rd(kCueStore + uint64_t(g_slide) + uint64_t(q) * 8, &cue) && cue && rd(cue + 0x44, &delay) && rd(cue + 0x46, &fade)) {
            s.delay = unitsToSeconds(delay);
            s.fade = unitsToSeconds(fade);
        }
        *out << s;
    }
    return PbResult::Ok;
}

PbResult setStepTimecodes(int pb1, const QList<StepTimecode> &steps)
{
    int pb;
    if (auto r = pbCheck(pb1, {&g_stackRecalcTimes, &g_stackRecalcFlags, &g_stackChanged, &g_stacksApply, &g_stackWindowsDirty},
                         "setStepTimecodes", &pb); r != PbResult::Ok)
        return r;
    if (consoleLocked()) return PbResult::Locked;
    const uint64_t stack = stackOf(pb);
    if (!stack) return PbResult::NoStack;
    uint64_t entries = 0;
    uint16_t count = 0;
    if (!rd(stack + 0x08, &entries) || !rd(stack + 0x18, &count) || !entries) return PbResult::NoStack;
    // Check everything first: indexes, then the Tc order the stack would end up with.
    QList<uint32_t> flags(count), tcs(count);
    for (int i = 0; i < count; ++i)
        if (!rd(entries + uint64_t(i) * kCueEntrySize + 0x1c, &flags[i]) || !rd(entries + uint64_t(i) * kCueEntrySize + 0x20, &tcs[i]))
            return PbResult::Unavailable;
    for (const StepTimecode &s : steps) {
        if (s.index < 0 || s.index >= count || s.timecode < -1) return PbResult::BadCue;
        if (s.timecode == kNoTimecode) { // off Tc: back to what the step was; the time stays stored, as MagicQ does
            flags[s.index] &= ~kStepTc;
            continue;
        }
        // Only the Halt kind changes; Wait settings (Follow, …) stay and show again once the step is off Tc.
        flags[s.index] = (flags[s.index] & ~(kStepRem | kStepSch | kStepIgnoreTc)) | kStepTc;
        tcs[s.index] = uint32_t(s.timecode);
    }
    int64_t last = -1;
    for (int i = 0; i < count; ++i) {
        if (!(flags[i] & kStepTc) || (flags[i] & kStepIgnoreTc)) continue;
        if (int64_t(tcs[i]) <= last) return PbResult::OutOfOrder;
        last = tcs[i];
    }
    for (const StepTimecode &s : steps) {
        auto *e = reinterpret_cast<uint8_t *>(entries + uint64_t(s.index) * kCueEntrySize);
        memcpy(e + 0x1c, &flags[s.index], 4);
        memcpy(e + 0x20, &tcs[s.index], 4);
    }
    // The Timeline window's commit after adding a cue at a time (FUN_1008dc0f8), without its Reorder TC.
    fn<void (*)(uint64_t)>(g_stackRecalcTimes)(stack);
    fn<void (*)(uint64_t)>(g_stackRecalcFlags)(stack);
    *reinterpret_cast<uint32_t *>(stack + 0x228) |= 8;
    fn<int (*)(uint64_t)>(g_stackChanged)(stack);
    fn<void (*)()>(g_stacksApply)();
    fn<void (*)()>(g_stackWindowsDirty)();
    log(QStringLiteral("playback %1: timecode of %2 step(s) set").arg(pb1).arg(steps.size()));
    return PbResult::Ok;
}

PbResult setStepTimes(int pb1, const QList<StepTimes> &steps)
{
    int pb;
    if (auto r = pbCheck(pb1, {&g_cueRecalcTimes, &g_refreshSoon, &g_stacksApply, &g_stackRecalcTimes, &g_stackChanged,
                               &g_stackWindowsDirty}, "setStepTimes", &pb); r != PbResult::Ok)
        return r;
    if (consoleLocked()) return PbResult::Locked;
    const uint64_t stack = stackOf(pb);
    uint64_t entries = 0;
    uint16_t count = 0;
    if (!stack || !rd(stack + 0x08, &entries) || !rd(stack + 0x18, &count) || !entries) return PbResult::NoStack;
    QList<uint64_t> cues;
    for (const StepTimes &s : steps) { // check all first
        uint16_t q = 0;
        uint64_t cue = 0;
        if (s.index < 0 || s.index >= count || s.delay > 1900 || s.fade > 1900) return PbResult::BadCue;
        if (!rd(entries + uint64_t(s.index) * kCueEntrySize + 0x14, &q) || !q
            || !rd(kCueStore + uint64_t(g_slide) + uint64_t(q) * 8, &cue) || !cue)
            return PbResult::BadCue;
        cues << cue;
    }
    for (qsizetype i = 0; i < steps.size(); ++i) {
        // FUN_10089ded8 (Timeline cue item, encoders C / D): one value for every group, then recalc + modified.
        auto *t = reinterpret_cast<uint16_t *>(cues[i] + 0x28); // delays [0..6], fades [7..13]
        if (steps[i].delay >= 0) std::fill(t, t + 7, secondsToUnits(steps[i].delay));
        if (steps[i].fade >= 0) std::fill(t + 7, t + 14, secondsToUnits(steps[i].fade));
        fn<void (*)(uint64_t)>(g_cueRecalcTimes)(cues[i]);
        *reinterpret_cast<uint32_t *>(cues[i] + 0x8c) |= 0x101;
    }
    // The step times (+0x58) and every stack window (Cue Stack, Timeline Editor) depend on the cue times: without
    // this MagicQ kept drawing the old fades until something else redrew them (e.g. starting the timecode).
    fn<void (*)(uint64_t)>(g_stackRecalcTimes)(stack);
    fn<int (*)(uint64_t)>(g_stackChanged)(stack);
    fn<void (*)()>(g_stacksApply)();
    fn<void (*)()>(g_stackWindowsDirty)();
    fn<void (*)()>(g_refreshSoon)();
    log(QStringLiteral("playback %1: times of %2 step(s) set").arg(pb1).arg(steps.size()));
    return PbResult::Ok;
}

namespace {
constexpr uint64_t kMacros = 0x101bd93e8;        // macro *[] by id (TC Tracks are key macros)
constexpr uint64_t kTcAddFlags = 0x101c33124, kTcFrameType = 0x101c33112, kTcFpsTable = 0x100add948;

// MagicQ's timecode "+" (FUN_1002b3e90 with '+'): frames wrap at 100 for internal 100 fps timecode, else at the
// setup frame rate; the result is clamped at 0.
int tcAdd(int t, int off, bool internal100)
{
    if (off == 0) return t;
    if (off < 0) { // FUN_1002b3e90 turns a negative offset into '-'
        const uint32_t o = uint32_t(-off);
        if (int(o) >= t) return 0;
        uint32_t fps = 25;
        uint8_t addFlags = 0;
        uint16_t ft = 0;
        rd(kTcAddFlags + uint64_t(g_slide), &addFlags);
        rd(kTcFrameType + uint64_t(g_slide), &ft);
        if (internal100 && !(addFlags & 1)) fps = 100;
        else if (uint16_t(ft - 1) < 3) rd(kTcFpsTable + uint64_t(g_slide) + uint64_t(ft - 1) * 4, &fps);
        const uint32_t fr = uint32_t(t) % 100, of = o % 100;
        if (fr < of) {
            const int v = int(fr - of) + ((t + int(of - o) - 100) / 100) * 100 + int(fps);
            return v < 0 ? 0 : v;
        }
        const int v = t - int(o);
        return v < 0 ? 0 : v;
    }
    uint32_t fps = 25;
    uint8_t addFlags = 0;
    uint16_t ft = 0;
    rd(kTcAddFlags + uint64_t(g_slide), &addFlags);
    rd(kTcFrameType + uint64_t(g_slide), &ft);
    if (internal100 && !(addFlags & 1)) fps = 100;
    else if (uint16_t(ft - 1) < 3) rd(kTcFpsTable + uint64_t(g_slide) + uint64_t(ft - 1) * 4, &fps);
    const int frames = off % 100 + t % 100;
    if (frames >= int(fps)) {
        const int base = (off - off % 100) + t;
        const int v = (frames + base - int(fps)) + ((base / 100) * 100 - base) + 100;
        return v < 0 ? 0 : v;
    }
    return off + t < 0 ? 0 : off + t;
}

// The Timeline Editor's item label (FUN_1008a2224).
QString trackStepLabel(uint16_t type, uint8_t action, uint32_t b, uint32_t c)
{
    auto pressed = [](uint32_t v) { return v ? QStringLiteral("Pressed") : QStringLiteral("Released"); };
    switch (type) {
    case 1: case 7: return pressed(b);
    case 9: case 10: return pressed(c);
    case 0x100: return pressed(b & 0x800000);
    case 2: return QString::number(b);
    case 3: case 6: return QString::number(int32_t(c));
    case 0x101: case 0x102:
        if (type == 0x102 && action == 6) return QStringLiteral("Activate");
        if (type == 0x102 && action == 7) return QStringLiteral("Toggle");
        if (type == 0x102 && action >= 6) break;
        switch (action) {
        case 1: return QStringLiteral("Flash");
        case 2: return QStringLiteral("Go %1").arg(double(c & 0xff) / 100.0 + double(c >> 8), 0, 'f', 2);
        case 3: return QStringLiteral("Stop");
        case 4: return QStringLiteral("Release");
        case 5: return QStringLiteral("Level");
        }
        break;
    }
    return QStringLiteral("None");
}
} // namespace

PbResult stackTcTracks(int pb1, QList<TcTrack> *out)
{
    out->clear();
    if (pb1 < 1 || pb1 > kPlaybacks) return PbResult::NotAllowed;
    if (!init()) return PbResult::Unavailable;
    const uint64_t stack = stackOf(pb1 - 1);
    if (!stack) return PbResult::NoStack;
    for (int i = 0; i < 10; ++i) {
        uint16_t id = 0;
        uint64_t m = 0;
        if (!rd(stack + 0x1a + uint64_t(i) * 2, &id) || !id) continue;
        if (!rd(kMacros + uint64_t(g_slide) + uint64_t(id) * 8, &m) || !m) continue;
        uint16_t count = 0;
        uint64_t steps = 0;
        uint32_t opts = 0, flags = 0;
        int32_t offset = 0;
        char name[33] = {};
        if (!rd(m, &count) || !rd(m + 0x08, &steps) || !rd(m + 0x10, &opts) || !rd(m + 0x20, &flags)
            || !rd(m + 0x38, &offset) || !safeRead(m + 0x48, name, 32))
            return PbResult::Unavailable;
        TcTrack t{i + 1, id, QString::fromLatin1(name, int(qstrnlen(name, 32))), offset, (opts & 0x20) != 0, {}};
        const bool internal100 = !(opts & 2); // FUN_1006d821c passes (options & 2) == 0
        for (int k = 0; k < count && steps; ++k) {
            uint8_t e[0x18];
            if (!safeRead(steps + uint64_t(k) * 0x18, e, sizeof e)) return PbResult::Unavailable;
            uint32_t time, b, c;
            uint16_t type, a;
            memcpy(&time, e, 4); memcpy(&type, e + 4, 2); memcpy(&a, e + 6, 2); memcpy(&b, e + 8, 4); memcpy(&c, e + 0xc, 4);
            TcTrackStep s{k + 1, tcAdd(int(time), offset, internal100), type, 0, {}, 0, 0, 0, -1, 0, a, b, c};
            if (type == 0x101 || type == 0x102) s.action = a & 0xff;
            if (type == 0x101) { // b: page << 16 | playback index; a: level << 8 | action; c: time (0.03 s) or cue id
                s.page = int(b >> 16);
                if (s.action == 1 || s.action == 5) s.level = a >> 8;
                if (s.action == 1 || s.action == 4 || s.action == 5) s.duration = qRound(c / 0.333333) / 100.0; // exact 0.03 s units
            }
            s.label = trackStepLabel(type, uint8_t(a & 0xff), b, c);
            if (type == 0x101 && (b & 0xffff) < uint32_t(kPlaybacks)) s.playback = int(b & 0xffff) + 1;
            if (type == 0x102) s.stack = int(b);
            t.steps << s;
        }
        *out << t;
    }
    return PbResult::Ok;
}

namespace {
// Shared checks for internal timecode control: controllable, active, has a stack on internal timecode.
PbResult timecodeCheck(int pb1, const Binding &b, const char *what, int *pb)
{
    if (auto r = pbCheck(pb1, {&b}, what, pb); r != PbResult::Ok) return r;
    uint8_t locked = 0;
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) return PbResult::Locked;
    const uint64_t stack = stackOf(*pb);
    if (!stack) return PbResult::NoStack;
    if (!pbShort(kPbActive, *pb)) return PbResult::NotActive;
    uint8_t f93 = 0;
    if (!rd(stack + 0x93, &f93)) return PbResult::Unavailable;
    if (f93 & 0x20) return PbResult::ExternalTimecode; // these functions would drive the simulator instead
    return PbResult::Ok;
}
}

PbResult playbackTimecodeControl(int pb1, TimecodeAction action)
{
    const Binding &b = action == TimecodeAction::Play ? g_pbTimecodePlay : g_pbTimecodePause;
    int pb;
    if (auto r = timecodeCheck(pb1, b, "playbackTimecodeControl", &pb); r != PbResult::Ok) return r;
    // Returns 0 when it was already playing / paused: nothing to do, still fine for the caller.
    fn<int (*)(uint32_t)>(b)(uint32_t(pb));
    log(QStringLiteral("playback %1 timecode %2").arg(pb1).arg(action == TimecodeAction::Play ? QStringLiteral("play") : QStringLiteral("pause")));
    return PbResult::Ok;
}

PbResult playbackTimecodeSet(int pb1, int value)
{
    int pb;
    if (auto r = timecodeCheck(pb1, g_pbTimecodeSet, "playbackTimecodeSet", &pb); r != PbResult::Ok) return r;
    fn<void (*)(uint32_t, uint32_t)>(g_pbTimecodeSet)(uint32_t(pb), uint32_t(value));
    log(QStringLiteral("playback %1 timecode set to %2").arg(pb1).arg(value));
    return PbResult::Ok;
}

namespace {
constexpr uint64_t kExecGrids = 0x101bf55e0; // ExecGrid *[101]
constexpr int kExecWindow = 0x1b;
constexpr uint64_t kExecTypeColours = 0x100ae9620; // u32 RGB[25]: default colour of item types 2..26

// Item colour as the Execute window computes it (FUN_10053fee4): item byte 0 picks a colour,
// 0 = the type's default.
int execBaseColour(int colourIdx, int type)
{
    switch (colourIdx) {
    case 0: {
        uint32_t c = 0x0099a3;
        if (type >= 2 && type <= 26) rd(kExecTypeColours + uint64_t(g_slide) + uint64_t(type - 2) * 4, &c);
        return int(c & 0xffffff);
    }
    case 1: return 0xbb0030;
    case 3: return 0x0047bb;
    case 4: return 0x0099a3;
    case 5: return 0xa10473;
    case 6: return 0xbb5c00;
    case 7: return 0xa8476a;
    case 8: return 0x804e02;
    case 9: return 0xcbb212;
    case 10: return 0x049672;
    case 11: return 0xffffff;
    default: return 0x246e20;
    }
}

// Inactive items are drawn at 51 % (FUN_10062cbe0(0.51), truncating).
int execDim(int rgb)
{
    auto ch = [&](int s) { return int(((rgb >> s) & 0xff) * 0.51) << s; };
    return ch(16) | ch(8) | ch(0);
}

QString execLabel(int type, int target)
{
    switch (type) { // the letters MagicQ draws in the cell corner (FUN_10053d244)
    case 1: return QStringLiteral("M");
    case 2: return QStringLiteral("CS");
    case 3: return QStringLiteral("Q");
    case 4: return QStringLiteral("F");
    case 5: return QStringLiteral("G");
    case 6: return QStringLiteral("C");
    case 7: return QStringLiteral("B");
    case 8: return QStringLiteral("P");
    case 0xb: return QStringLiteral("SP");
    case 0xd: return QStringLiteral("ST");
    case 0xf: return QStringLiteral("I");
    case 0x14: return target - 10u < 0x28u ? QStringLiteral("PB") : (target & ~1) == 6 ? QStringLiteral("TIME") : QStringLiteral("TC");
    default: return QString();
    }
}

uint64_t execGridPtr(int grid)
{
    uint64_t g = 0;
    if (grid < 1 || grid > 100) return 0;
    rd(kExecGrids + uint64_t(g_slide) + uint64_t(grid) * 8, &g);
    return g;
}
} // namespace

bool execGrid(int grid, ExecGrid *out)
{
    *out = ExecGrid{};
    out->grid = grid;
    if (!ready({&g_execCellInfo}, "execGrid") || !onGuiThread("execGrid")) return false;
    const uint64_t g = execGridPtr(grid);
    if (!g) return true; // no such grid: empty
    uint16_t cols = 0, rows = 0;
    uint64_t items = 0;
    char name[17] = {};
    if (!rd(g + 0xc, &cols) || !rd(g + 0xe, &rows) || !rd(g + 0x170, &items) || !safeRead(g + 0xb4, name, 16))
        return false;
    out->exists = true;
    out->cols = cols;
    out->rows = rows;
    out->name = QString::fromLatin1(name, int(qstrnlen(name, 16))).trimmed();
    for (int i = 0; i < int(cols) * int(rows) && items; ++i) {
        uint64_t it = 0;
        if (!rd(items + uint64_t(i) * 8, &it) || !it) continue;
        ExecItem e;
        e.index = i;
        uint8_t flags = 0, colourIdx = 0, extraRows = 0;
        uint16_t type = 0;
        uint32_t target = 0;
        uint64_t bitmap = 0;
        char iname[17] = {};
        rd(it + 0, &colourIdx);
        rd(it + 3, &extraRows);
        rd(it + 0x38, &bitmap);
        rd(it + 1, &flags);
        rd(it + 6, &type);
        rd(it + 8, &target);
        safeRead(it + 0x18, iname, 16);
        e.flags = flags;
        e.type = type;
        e.target = int(target);
        e.name = QString::fromLatin1(iname, int(qstrnlen(iname, 16))).trimmed();
        {
            uint8_t rawItem[0x60] = {};
            safeRead(it, rawItem, sizeof rawItem);
            e.raw = QByteArray(reinterpret_cast<const char *>(rawItem), sizeof rawItem);
        }
        alignas(8) uint8_t info[0x200] = {};
        char nameOut[256] = {};
        fn<int (*)(int, uint32_t, uint32_t, void *, char *)>(g_execCellInfo)(kExecWindow, uint32_t(grid), uint32_t(i), info, nameOut);
        e.info = QByteArray(reinterpret_cast<const char *>(info), 0x90);
        uint16_t level = 0, iflags = 0;
        int32_t value = 0, state = 0;
        memcpy(&level, info + 0, 2);
        memcpy(&iflags, info + 2, 2);
        memcpy(&value, info + 4, 4);
        memcpy(&state, info + 8, 4);
        e.level = level;
        e.infoFlags = iflags;
        e.infoValue = value;
        e.state = state;
        e.text = QString::fromLatin1(reinterpret_cast<const char *>(info + 0x3c), int(qstrnlen(reinterpret_cast<const char *>(info + 0x3c), 40))).trimmed();
        e.height = extraRows + 1;
        e.flash = flags & 0x02;
        e.solo = flags & 0x04;
        e.label = execLabel(type, int(target));
        e.baseColour = execBaseColour(colourIdx, type);
        e.active = state == 1;
        e.colour = (type == 0xe || e.active) ? e.baseColour : execDim(e.baseColour);
        e.bitmap = bitmap != 0;
        out->items << e;
    }
    return true;
}

PbResult execPress(int grid, int item, ExecAction action)
{
    if (!ready({&g_execActivate, &g_execRelease, &g_execWindowPress, &g_execFlashDown, &g_execFlashUp}, "execPress") || !onGuiThread("execPress")) return PbResult::Unavailable;
    uint8_t locked = 0;
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) return PbResult::Locked;
    const uint64_t g = execGridPtr(grid);
    if (!g) return PbResult::NoStack;
    uint16_t cols = 0, rows = 0;
    uint64_t items = 0, it = 0;
    if (!rd(g + 0xc, &cols) || !rd(g + 0xe, &rows) || !rd(g + 0x170, &items)) return PbResult::Unavailable;
    if (item < 0 || item >= int(cols) * int(rows) || !rd(items + uint64_t(item) * 8, &it) || !it) return PbResult::BadCue;
    switch (action) {
    case ExecAction::Down: // as the Execute window: key down, then the click
        fn<int (*)(uint32_t, uint32_t)>(g_execFlashDown)(uint32_t(grid), uint32_t(item));
        fn<int (*)(int, uint32_t, uint32_t)>(g_execWindowPress)(kExecWindow, uint32_t(grid), uint32_t(item));
        break;
    case ExecAction::Up: fn<int (*)(uint32_t, uint32_t)>(g_execFlashUp)(uint32_t(grid), uint32_t(item)); break;
    case ExecAction::Activate: fn<int (*)(uint32_t, uint32_t)>(g_execActivate)(uint32_t(grid), uint32_t(item)); break;
    case ExecAction::Release: fn<int (*)(uint32_t, uint32_t)>(g_execRelease)(uint32_t(grid), uint32_t(item)); break;
    }
    if (g_markWindowsDirty.fn) fn<void (*)()>(g_markWindowsDirty)();
    return PbResult::Ok;
}

int slotQ(uint64_t slot) { return slot ? int((slot - kCueStore - uint64_t(g_slide)) / 8) : 0; }

int cueQ(int pb1, double cueId)
{
    if (pb1 < 1 || pb1 > kPlaybacks || !init() || !onGuiThread("cueQ")) return 0;
    PbResult why;
    return slotQ(cueSlot(pb1, cueId, &why));
}

PbResult removeStep(int pb1, double cueId, int *removedQ)
{
    *removedQ = 0;
    if (pb1 < 1 || pb1 > kControllablePlaybacks) return PbResult::NotAllowed;
    if (!ready({&g_pbRemoveStep, &g_pbFixCueIndex, &g_stackChanged, &g_cuesRefresh}, "removeStep") || !onGuiThread("removeStep"))
        return PbResult::Unavailable;
    uint8_t locked = 0;
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) return PbResult::Locked;
    uint64_t stack = 0, entries = 0;
    uint16_t count = 0;
    if (!rd(kPbStacks + uint64_t(g_slide) + uint64_t(pb1 - 1) * 8, &stack) || !stack || !rd(stack + 0x08, &entries)
        || !rd(stack + 0x18, &count) || !entries || !count)
        return PbResult::NoStack;
    int idx = -1;
    for (uint16_t i = 0; i < count; ++i) {
        float id = 0;
        if (!rd(entries + uint64_t(i) * kCueEntrySize, &id)) return PbResult::Unavailable;
        if (qAbs(double(id) - cueId) < 0.0005) { idx = i; break; }
    }
    if (idx < 0) return PbResult::BadCue;
    uint16_t q = 0;
    rd(entries + uint64_t(idx) * kCueEntrySize + 0x14, &q);
    if (!fn<int (*)(uint64_t, uint32_t, uint32_t)>(g_pbRemoveStep)(stack, uint32_t(idx), 1)) return PbResult::Refused;
    uint16_t current = 0, newCount = 0;
    if (rd(stack + 0x234, &current) && rd(stack + 0x18, &newCount) && newCount <= current)
        *reinterpret_cast<uint16_t *>(stack + 0x234) = 0; // as the window does
    fn<void (*)()>(g_pbFixCueIndex)();
    *reinterpret_cast<uint32_t *>(stack + 0x228) |= 8;
    fn<int (*)(uint64_t)>(g_stackChanged)(stack);
    fn<void (*)()>(g_cuesRefresh)();
    if (g_markWindowsDirty.fn) fn<void (*)()>(g_markWindowsDirty)();
    *removedQ = q;
    return PbResult::Ok;
}

PbResult deleteCue(int q)
{
    if (!ready({&g_cueDelete}, "deleteCue") || !onGuiThread("deleteCue")) return PbResult::Unavailable;
    uint8_t locked = 0;
    if (rd(kConsoleLocked + uint64_t(g_slide), &locked) && locked) return PbResult::Locked;
    if (!qSlot(q)) return PbResult::BadCue;
    // force 0: MagicQ refuses if a cue stack step or an FX still uses the cue.
    if (!fn<int (*)(uint32_t, uint32_t)>(g_cueDelete)(uint32_t(q), 0)) return PbResult::Refused;
    if (g_markWindowsDirty.fn) fn<void (*)()>(g_markWindowsDirty)();
    return PbResult::Ok;
}

// ConfirmDialog (MagicQ's yes/no prompt): active flag 0x102452814, question text 0x10245274c (char[200]).
// Its command handler takes 'Y'/'y'/'1' as Yes and 'N'/'n'/'0' as No (FUN_1006c522c).
QString confirmDialogText()
{
    if (!init() || !g_selectHead.fn) return {};
    uint32_t active = 0;
    if (!rd(0x102452814 + uint64_t(g_slide), &active) || !active) return {};
    return cstr(0x10245274c + uint64_t(g_slide), 200);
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
bool execGrid(int grid, ExecGrid *out) { *out = ExecGrid{}; out->grid = grid; return false; }
PbResult execPress(int, int, ExecAction) { return PbResult::Unavailable; }
int cueQ(int, double) { return 0; }
PbResult removeStep(int, double, int *q) { *q = 0; return PbResult::Unavailable; }
PbResult deleteCue(int) { return PbResult::Unavailable; }
QList<ProgValue> cueValues(int, double, PbResult *r) { *r = PbResult::Unavailable; return {}; }
QList<ProgValue> cueValuesQ(int, PbResult *r) { *r = PbResult::Unavailable; return {}; }
CueEditResult setCueValuesQ(int, const QList<CueValue> &) { return {}; }
int createCue(const QString &, PbResult *r) { *r = PbResult::Unavailable; return 0; }
PbResult attachCue(int, int, double) { return PbResult::Unavailable; }
RecordResult recordCue(int, RecordMode, double) { return {}; }
CueEditResult setCueValues(int, double, const QList<CueValue> &) { return {}; }
QString confirmDialogText() { return {}; }
QList<ProgValue> programmer(bool *ok) { if (ok) *ok = false; return {}; }
PbResult playbackGo(int) { return PbResult::Unavailable; }
PbResult playbackRelease(int) { return PbResult::Unavailable; }
PbResult playbackLevel(int, double) { return PbResult::Unavailable; }
PbResult playbackJump(int, int) { return PbResult::Unavailable; }
int cueIndexById(int, double) { return -1; }
PbResult faderMove(int, double) { return PbResult::Unavailable; }
int faderPosition(int) { return -1; }
bool readPlaybackFrame(PlaybackFrame *f) { f->ok = false; return false; }
bool cueRevisions(QHash<int, uint32_t> *rev) { rev->clear(); return false; }
bool stackRevisions(StackRev *) { return false; }
bool mainTimecode(Timecode *out) { *out = Timecode{}; return false; }
QList<PlaybackTimecode> playbackTimecodes(bool *ok) { if (ok) *ok = false; return {}; }
PbResult playbackTimecodeControl(int, TimecodeAction) { return PbResult::Unavailable; }
PbResult playbackTimecodeSet(int, int) { return PbResult::Unavailable; }
PbResult timecodeSimulator(bool) { return PbResult::Unavailable; }
PbResult timecodeRun(bool) { return PbResult::Unavailable; }
PbResult timecodeSet(int) { return PbResult::Unavailable; }
PbResult timecodeGenerate(GenerateMode, int, bool, int) { return PbResult::Unavailable; }
PbResult stackTimecodeOptions(int, StackTimecodeOptions *o) { *o = StackTimecodeOptions{}; return PbResult::Unavailable; }
PbResult setStackTimecodeOptions(int, const StackTimecodeChange &) { return PbResult::Unavailable; }
PbResult stackSteps(int, QList<StepInfo> *o) { o->clear(); return PbResult::Unavailable; }
PbResult setStepTimecodes(int, const QList<StepTimecode> &) { return PbResult::Unavailable; }
PbResult setStepTimes(int, const QList<StepTimes> &) { return PbResult::Unavailable; }
PbResult stackTcTracks(int, QList<TcTrack> *o) { o->clear(); return PbResult::Unavailable; }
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
