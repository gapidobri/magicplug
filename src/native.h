#pragma once
#include <QByteArray>
#include <cstdint>
#include <QHash>
#include <QList>
#include <QString>

namespace magicplug::native {

// Resolve + verify the MagicQ internals we use. Safe to call repeatedly.
// Each binding is verified independently (64-byte signature at the slid address);
// a binding that doesn't match is simply unavailable.
bool init();
QString status();

enum class CmdResult { Ok, Disabled, Unavailable };

// Run a ChamSys Remote Protocol string (e.g. "1A", "4,50I") through MagicQ's own
// local entry point. Returns Disabled when MagicQ's remote-protocol feature is off
// (e.g. MagicQ PC without a Wing). We never bypass that check. GUI thread only.
CmdResult remoteCommand(const QByteArray &cmd);

// Clear the programmer, the same internal calls MagicQ makes for CLEAR / "9H":
// clear_programmer(0, 0) (full clear, with undo) then reset the display cache.
// GUI thread only. Returns false if the binding is unavailable.
bool clearProgrammer();

// Selection + programmer values: the same internals MagicQ's 1H..6H handlers use, each
// followed by MagicQ's "windows dirty" refresh. All GUI-thread only.
// selectHeads returns how many heads in [from,to] exist (were (de)selected), -1 if unavailable.
int selectHeads(int from, int to, bool select = true);
bool deselectAll();
bool selectGroup(int group);
// Intensity of the selected heads in percent (0..100, whole percent like 5H).
// fadeSec < 0 = MagicQ's default time.
bool setIntensity(double percent, double fadeSec = -1);
// Raw attribute (0..63) value (0..255) of the selected heads, like 6H.
bool setAttribute(int attr, int value, double fadeSec = -1);

// ---- show state (read-only, GUI thread) ----
struct HeadInfo {
    int number = 0;      // head number as shown in Patch
    QString name;        // head name, e.g. "Arri"
    QString personality; // personality file, e.g. "Delight_SBW400CMY_23ch"
    int channels = 0;
};
QList<HeadInfo> heads();        // all patched heads, ascending by number
QList<int> patchedHeads();      // just the numbers
// Selected heads in selection order (each head once). *ok=false if unreadable.
QList<int> selectedHeads(bool *ok = nullptr);

// ---- programmer contents (read-only) ----
struct ProgValue {
    int head = 0;    // head number as in Patch
    int channel = 0; // channel offset within the head
    int attr = 0;    // attribute number (see attributes.list)
    int value = 0;   // 0..255 (coarse byte for 16-bit attributes)
    int fine = -1;   // fine byte of a 16-bit attribute, -1 if 8-bit
    bool sixteenBit = false; // coarse channel of a 16-bit attribute
    bool isFine = false;     // an unpaired fine channel (normally folded into its coarse entry)
};
QList<ProgValue> programmer(bool *ok = nullptr); // in programmer order

// ---- playbacks (read-only) ----
constexpr int kPlaybacks = 202; // playback index 0 = PB1
struct PlaybackFrame {
    int16_t level[kPlaybacks];  // 0..256 (256 = 100%)
    int16_t active[kPlaybacks];
    int16_t cue[kPlaybacks];    // current cue index in the stack (0-based)
    int16_t go[kPlaybacks];     // 1 for one frame after a Go / activation
    bool ok = false;
};
bool readPlaybackFrame(PlaybackFrame *f); // a few static arrays, cheap
struct CueInfo {
    bool ok = false;  // playback has a cue stack
    int count = 0;    // cues in the stack
    int index = -1;   // -1 if cueIndex was out of range
    double id = 0;    // cue id as shown (1, 1.5, …)
    QString text;     // the cue's Text column
};
CueInfo cueInfo(int pb, int cueIndex);

// ---- timecode (read-only, GUI thread) ----
// MagicQ keeps timecode as a signed count of hundredths: h*360000 + m*6000 + s*100 + ff, where ff is
// the frame number for external timecode and 1/100 s for a cue stack's internal timecode.
struct Timecode {
    int value = 0;
    bool simulator = false;  // the Timecode Simulator is on (Setup soft button Y)
    bool running = false;    // ... and running (soft button X)
    int generatePlayback = 0; // 1-based: generation follows this playback's internal timecode (macro W2), else 0
};
// The timecode the Status Display shows (decoded, generated or simulated).
bool mainTimecode(Timecode *out);
struct PlaybackTimecode {
    int playback = 0;     // 1-based
    int value = 0;
    bool stopped = false; // the stack's internal timecode is paused
};
// Active playbacks whose cue stack is not set to External timecode (each runs its own internal timecode
// from 0 when activated), with the time the Cue Stack window shows.
QList<PlaybackTimecode> playbackTimecodes(bool *ok = nullptr);

// Change counters MagicQ itself bumps for network sync: cue+0x74 (cue_changed) and
// stack+0x48 (stack_changed). Cheap to poll.
bool cueRevisions(QHash<int, uint32_t> *rev); // Q -> revision, every cue in the cue store
struct StackRev {
    uint64_t stack = 0; // 0 = no cue stack
    uint32_t rev = 0;
    int count = 0;
    bool operator==(const StackRev &o) const { return stack == o.stack && rev == o.rev && count == o.count; }
};
bool stackRevisions(StackRev out[kPlaybacks]);

// ---- playback control (GUI thread). Playbacks are 1-based here. ----
// Only playbacks 1..10 can be controlled: those are always available in MagicQ PC; higher
// numbers depend on MagicQ's licence/hardware checks, which we don't call or copy.
constexpr int kControllablePlaybacks = 10;
enum class PbResult { Ok, Unavailable, NotAllowed, NoStack, NotActive, BadCue, Locked, Refused, ExternalTimecode, SimulatorOff, OutOfOrder };
PbResult playbackGo(int pb);                    // Go; activates an inactive playback
PbResult playbackRelease(int pb);
PbResult playbackLevel(int pb, double percent); // fader level 0..100
PbResult playbackJump(int pb, int cueIndex);    // go to cue by 0-based position
int cueIndexById(int pb, double cueId);         // -1 if not found

// Internal timecode control (GUI thread; playbacks 1..10, active, stack not set to External timecode).
// The functions the Cue Stack window's soft button X and the cue stack macro "I" use.
enum class TimecodeAction { Play, Pause };
PbResult playbackTimecodeControl(int playback, TimecodeAction action);
PbResult playbackTimecodeSet(int playback, int value); // MagicQ hundredths, as PlaybackTimecode::value

// ---- main timecode control (GUI thread) ----
// Simulator on/off and start/stop: MagicQ has no function for these; its Setup soft buttons and Execute-grid TC
// items flip bits 2 / 3 of the timecode flags atomically and mark the Setup window for redraw. We do the same.
PbResult timecodeSimulator(bool on);
PbResult timecodeRun(bool run);   // SimulatorOff unless the simulator is on
PbResult timecodeSet(int value);  // the simulator's time / free-running generation time (macro Q's setter)
// Timecode generation, the cue stack macros: Off = W0, On = W1 (or Q<value> with setValue), Playback = W2.
enum class GenerateMode { Off, On, Playback };
PbResult timecodeGenerate(GenerateMode mode, int playback = 0, bool setValue = false, int value = 0);

// ---- cue stack timecode options (Cue Stack, View Options, Timecode) ----
struct StackTimecodeOptions {
    bool external = false; // External timecode
    int offset = 0;        // Timecode offset (hundredths, may be negative)
    bool loop = false;     // Enable timecode loop
    int loopIn = 0, loopOut = 0;
};
PbResult stackTimecodeOptions(int playback, StackTimecodeOptions *out); // playbacks 1..202
struct StackTimecodeChange {
    bool setOffset = false, setLoop = false, setLoopIn = false, setLoopOut = false;
    int offset = 0, loopIn = 0, loopOut = 0;
    bool loop = false;
};
// Playbacks 1..10. Like the options window: loop in/out are >= 0 and kept in order (in <= out).
PbResult setStackTimecodeOptions(int playback, const StackTimecodeChange &change);

// ---- cue stack steps and their timecode (Halt "Tc") ----
enum class Halt { Yes, No, Timecode, Remote, Schedule };
struct StepInfo {
    int index = 0;          // 0-based position in the stack
    double id = 0;          // cue id as shown
    QString text;
    int q = 0;              // cue store number
    Halt halt = Halt::Yes;
    bool ignoreTimecode = false; // "Yes/No (Ignore TC)"
    bool follow = false;         // Wait column "Foll" (shown only when not on Tc)
    int timecode = 0;       // hundredths, meaningful when halt == Timecode
    double delay = -1, fade = -1; // seconds, as the Cue Stack window's Delay / Fade columns (-1: no cue)
};
PbResult stackSteps(int playback, QList<StepInfo> *out); // playbacks 1..202
constexpr int kNoTimecode = -1;
struct StepTimecode { int index; int timecode; }; // timecode kNoTimecode: take the step off Tc (Halt Yes)
// Sets the given steps to Halt "Tc" at the given times in one edit (playbacks 1..10), the way the Timeline
// window's "add cue at time" commits. Refused (BadCue) for a bad index, and (OutOfOrder) when the stack's Tc
// steps would no longer be in increasing time order.
PbResult setStepTimecodes(int playback, const QList<StepTimecode> &steps);
// Delay and/or fade of the steps' cues (seconds, 0..1900; < 0 = leave), every attribute group alike, the way the
// Timeline window's encoders C / D set them (playbacks 1..10). The cue is shared by every stack that uses its Q.
struct StepTimes { int index; double delay = -1, fade = -1; };
PbResult setStepTimes(int playback, const QList<StepTimes> &steps);
// A cue stack's TC Tracks (Timeline Editor rows "Track 1..10"): keyboard macros recorded against the stack's
// timecode. Read-only. Step times have the track offset applied, as MagicQ plays them.
struct TcTrackStep {
    int step;              // 1-based position in the macro: the Timeline Editor's "S<n>"
    int time;              // hundredths (timecode encoding)
    int type;              // MagicQ's macro step type: 1 key, 2 fader, 9/10 button, 0x101 playback, 0x102 cue stack, ...
    int action;            // byte +6 (playback/stack action), 0 otherwise
    QString label;         // as the Timeline Editor labels the item: "Pressed", "Go 2.00", "Release", "47", ...
    int playback = 0;      // 1..202 for playback actions (0x101), else 0
    int page = 0;          // exec/playback page of a playback action (the "P1" of "(P1 PB4)")
    int level = -1;        // 0..255 for Flash / Level, else -1
    double duration = 0;   // seconds the Timeline Editor draws the item for (Flash, Release, Level: field +0xc, 0.03 s units)
    int stack = 0;         // cue stack number for cue stack actions (0x102), else 0
    uint32_t a, b, c;      // raw fields +6 (u16), +8, +0xc
};
struct TcTrack {
    int track;             // 1..10
    int macro;             // key macro id
    QString name;          // the macro's name, "CS1 Tr1"
    int offset;            // hundredths, already added to the step times
    bool muted;            // macro option 0x20: steps are not executed
    QList<TcTrackStep> steps;
};
PbResult stackTcTracks(int playback, QList<TcTrack> *out); // 1..202

// Move on-screen fader 1..10 like a physical (non-motorised) fader, e.g. from a MIDI controller.
// The level follows straight away: MagicQ's pick-up compares with the on-screen fader's position,
// which this call sets, so hardware controllers need their own pick-up.
// playbackLevel() is the other way: it sets the level and leaves the fader where it is.
PbResult faderMove(int fader, double percent);
int faderPosition(int fader); // 0..100 %, -1 if unavailable

// ---- recording (GUI thread; playbacks 1..10). Same function as Remote Protocol 200..203H. ----
enum class RecordMode { New, Replace, Merge, Remove };
struct RecordResult {
    PbResult result = PbResult::Unavailable; // Refused = MagicQ declined (see message)
    QString message;                          // MagicQ's status text, if any
};
// cueId 0 = next free cue (New) / let MagicQ pick.
RecordResult recordCue(int playback, RecordMode mode, double cueId);

// ---- editing recorded cues without the programmer (as the Cue window does) ----
struct CueValue {
    int head = 0;
    int attr = 0;
    int value = 0;  // 0..255 (coarse byte for 16-bit attributes)
    int fine = -1;  // fine byte of 16-bit attributes (-1: = value for intensity, 0 otherwise)
};
struct CueEditResult {
    PbResult result = PbResult::Unavailable; // BadCue: no such cue / head / attribute (see error)
    QString error;
    int written = 0; // channel values stored
};
// Values recorded in the cue with id cueId on playback pb (1..202, read-only), fine channels folded.
QList<ProgValue> cueValues(int playback, double cueId, PbResult *result);
QList<ProgValue> cueValuesQ(int q, PbResult *result); // same, by cue store number
// Adds or changes values in the cue with id cueId on playback pb (1..10); all values are checked first.
CueEditResult setCueValues(int playback, double cueId, const QList<CueValue> &values);
CueEditResult setCueValuesQ(int q, const QList<CueValue> &values); // same, by cue store number

// Creates an empty cue in the cue store (default times, optional name ≤15 chars); returns its Q, 0 on failure.
int createCue(const QString &name, PbResult *result);
// ---- Execute window (exec grids 1..100) ----
struct ExecItem {
    int index = 0;   // 0-based cell, row-major
    int flags = 0;   // item byte +1 (bit1: has a function)
    int type = 0;    // item type (2 = cue stack, ...)
    int target = 0;  // target id (0-based for cue stacks)
    QString name;    // item name
    QString text;    // text the Execute window shows
    int state = 0;   // from MagicQ's cell info: 1 = active
    int level = 0;   // cell info level
    int infoFlags = 0;
    int infoValue = 0;
    QByteArray info; // raw cell info (for decoding)
    QByteArray raw;  // raw item (for decoding)
    QString label;   // type letters MagicQ shows: CS, C, P, B, G, Q, F, M, I, SP, ST, PB, ...
    int height = 1;  // rows the item covers (faders can be taller)
    bool flash = false, solo = false, bitmap = false;
    bool active = false;
    int baseColour = 0; // RGB of the item when active
    int colour = 0;     // RGB as View Execute draws it now (51 % when inactive)
};
struct ExecGrid {
    int grid = 0;
    bool exists = false;
    int cols = 0, rows = 0;
    QString name;
    QList<ExecItem> items; // only cells that hold an item
};
bool execGrid(int grid, ExecGrid *out); // GUI thread
// Down / Up: a touch in the Execute window (toggles, solo; flash items act while held).
// Activate / Release: MagicQ's exec_activate / exec_release (what exec-grid playback buttons use).
// item is 0-based.
enum class ExecAction { Down, Up, Activate, Release };
PbResult execPress(int grid, int item, ExecAction action);

// Cue store number of the cue with id cueId on playback pb, 0 if none.
int cueQ(int playback, double cueId);
// Removes the step with cue id cueId from playback pb (1..10); the cue stays in the cue store (*removedQ).
PbResult removeStep(int playback, double cueId, int *removedQ);
// Deletes cue Q from the cue store; Refused if a cue stack step or FX still uses it.
PbResult deleteCue(int q);
// Adds store cue Q as a step on playback pb (1..10) with cue id cueId (0 = next); creates the stack if needed.
PbResult attachCue(int playback, int q, double cueId);

// Question shown by MagicQ's ConfirmDialog, empty if none is open.
QString confirmDialogText();

// DEBUG ONLY: only works when MagicQ runs with MAGICPLUG_DEBUG=1.
QByteArray debugRead(uint64_t base, bool deref, qint64 offset, int len, QString *err);

} // namespace magicplug::native
