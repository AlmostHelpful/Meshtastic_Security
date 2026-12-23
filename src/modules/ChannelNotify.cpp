#include "ChannelNotify.h"

#if MESHTASTIC_CHANNEL_NOTIFY

#include "DebugConfiguration.h"
#include "FSCommon.h"
#include "SPILock.h"
#include "SafeFile.h"
#include "concurrency/Lock.h"
#include "concurrency/LockGuard.h"
#include "mesh/mesh-pb-constants.h"
#include "power/PowerHAL.h"
#include <ErriezCRC32.h>
#include <optional>
#include <stdio.h>
#include <string.h>

namespace ChannelNotify
{

static_assert(SLOT_COUNT >= MAX_NUM_CHANNELS, "one profile slot per channel");

static const Tune TUNES[] = {
    {"Note", "Note:d=16,o=5,b=120:g6,32p,g"},
    {"Beat", "Beat:d=16,o=4,b=120:c,g,c,g"},
    {"Bulp", "Bulp:d=16,o=5,b=225:c4,e4,g4,c"},
    {"TockTock", "Tock:d=16,o=4,b=140:c,p,c,p"},
    {"HighPulse", "HighPulse:d=16,o=4,b=225:e,d,g"},
    {"LowPulse", "LowPulse:d=16,o=4,b=225:e,g,c"},
    {"Peal", "Peal:d=16,o=5,b=200:g,c,e,g,c,e,g"},
    {"Text Alert", "TextAlert:d=16,o=7,b=225:e6,p,g6,p,e,p,c,p,d,p,2g"},
    {"Pager 1", "Pager1:d=16,o=6,b=200:d,8p,d,8p,f,32p,d"},
    {"Pager 2", "Pager2:d=16,o=6,b=160:8d,p,2d,p,8d,p,2d,p,8d,p,2d"},
    {"Desk Phone", "DeskPhone:d=8,o=5,b=500:c#,f,c#,f,c#,f,c#,f,c#,f,4p.,c#,f,c#,f,c#,f,c#,f,c#,f,1p.,c#,f,c#,f,c#,f,c#,f,c#,f,"
                   "4p.,c#,f,c#,f,c#,f,c#,f,c#,f"},
    {"Double Ring", "DoubleRing:d=16,o=6,b=200:c,f,c7,c,f,c7,c,f,c7,8p,c5,f5,c,c5,f5,c,c5,f5,c"},
    {"Triple Ring", "TripleRing:d=8,o=7,b=635:c5,e5,g5,c5,e5,g5,c5,e5,g5,c6,e6,g6,c6,e6,g6,c6,e6,g6,c,e,g,c,e,g,c,e,g"},
    {"Ring Ring",
     "RingRing:d=4,o=6,b=100:32b5,32d,32g,32g,32g,8p,32b5,32d,32g,32g,32g,2p,32b5,32d,32g,32g,32g,8p,32b5,32d,32g,32g,"
     "32g,2p,32b5,32d,32g,32g,32g,8p,32b5,32d,32g,32g,32g"},
    {"Urgent", "Urgent:d=8,o=7,b=500:c6,e6,d,c6,e6,a#6,c6,e6,a6,c6,e6,g6,c6,e6,a6,c6,e6,a#6,c6,e6,d"},
    {"Telephone 1", "Telephone1:d=4,o=5,b=100:8e#6,8p,8a#6,8p,8g#6,8a#6,8g#6,8p,8a#6,8p,8a#6,8p,8g#6,p"},
    {"Telephone 2", "Telephone2:d=4,o=5,b=100:8e#7,8p,8d#7,8p,8e#7,p,8p,8a#6,8p,8a#6,8p,8g#6,p"},
    {"Mosaic",
     "Mosaic:d=8,o=5,b=400:c6,e6,g6,e6,c6,g6,e6,g6,c6,g6,c6,e6,c6,g6,e6,g6,e6,c6,p,c,e,g,e,c,g,e,g,c,g,c,e,c,g,e,g,e,c"},
    {"Blinky", "Blinky:d=4,o=5,b=200:32b,32p,32b,8p,32g,32p,32g,8p,32d6,32p,32d6,8p,32d,32p,32d,2p,32b,32p,32b,8p,32g,32p,32g,8p,"
               "32d6,32p,32d6,8p,32d,32p,32d,2p,32b,32p,32b,8p,32g,32p,32g,8p,32d6,32p,32d6,8p,32d,32p,32d"},
    {"SoftKnock", "SoftKnock:d=32,o=5,b=100:e,4p,e,p,e,8p,e,4p,e,8p,e,4p"},
    {"Satellite", "Satellit:d=8,o=6,b=112:g,e,16f,16e,d,c,g,c7,c"},
    {"Scale", "Scale:d=4,o=5,b=125:32c,32d,32e,32f,32g,32a,32b,32c6,32b,32a,32g,32f,32e,32d,32c,32c,32d,32e,32f,32g,32a,32b,32c6,"
              "32b,32a,32g,32f,32e,32d,32c,32c,32d,32e,32f,32g,32a,32b,32c6,32b,32a,32g,32f,32e,32d,32c"},
    {"Police", "Police:d=2,o=6,b=160:g5,c,g5,c,g5,c,g5,c,g5,c"},
    {"Ping", "Ping:d=8,o=7,b=200:e"},
    {"Chirp", "Chirp:d=32,o=7,b=240:c6,e6,g6,c"},
    {"Rise", "Rise:d=16,o=6,b=200:c5,e5,g5,c"},
    {"Fall", "Fall:d=16,o=5,b=200:c6,g,e,c"},
    {"Two Tone", "TwoTone:d=8,o=6,b=180:e,c"},
    {"Triple Beep", "Beeps:d=16,o=6,b=180:a,p,a,p,a"},
    {"Alarm", "Alarm:d=16,o=6,b=200:a,p,a,p,a,p,a,p,a,p,a"},
    {"Low Beep", "LowBeep:d=8,o=4,b=140:c,p,c"},
    {"Warble", "Warble:d=16,o=6,b=200:a,b,a,b,a,b,a,b"},
};
static_assert(sizeof(TUNES) / sizeof(TUNES[0]) == TUNE_COUNT, "TUNE_COUNT must match the table");

static const Pattern EMPTY_PATTERN = {0, {}};

static const Pattern VIB_PATTERNS[VIB_PATTERN_COUNT] = {
    /* VIB_DEFAULT */ {0, {}},
    /* VIB_OFF */ {0, {}},
    /* VIB_SHORT */ {1, {150}},
    /* VIB_LONG */ {1, {600}},
    /* VIB_DOUBLE */ {3, {120, 120, 120}},
    /* VIB_TRIPLE */ {5, {100, 100, 100, 100, 100}},
    /* VIB_HEARTBEAT */ {3, {100, 100, 250}},
    /* VIB_LONG_SHORT */ {3, {500, 150, 120}},
    /* VIB_RAPID */ {7, {60, 60, 60, 60, 60, 60, 60}},
};

static const Pattern BLINK_PATTERNS[BLINK_PATTERN_COUNT] = {
    /* BLINK_OFF */ {0, {}},
    /* BLINK_SINGLE */ {1, {200}},
    /* BLINK_DOUBLE */ {3, {120, 120, 120}},
    /* BLINK_TRIPLE */ {5, {100, 100, 100, 100, 100}},
    /* BLINK_LONG */ {1, {700}},
    /* BLINK_SLOW_PULSE */ {3, {400, 400, 400}},
    /* BLINK_FAST_FLASH */ {7, {60, 60, 60, 60, 60, 60, 60}},
};

static const char *const SOUND_KIND_NAMES[] = {"Default", "Silent", "Tune", "SD file"};
static const char *const VOLUME_NAMES[] = {"Default", "Quiet", "Low", "Loud", "Max"};
static const char *const REPEAT_NAMES[] = {"Default", "Once", "5 s", "10 s", "30 s", "60 s"};
static const char *const VIB_PATTERN_NAMES[] = {"Default", "Off",       "Short",      "Long", "Double",
                                                "Triple",  "Heartbeat", "Long-short", "Rapid"};
static const char *const VIB_STRENGTH_NAMES[] = {"Default", "Low", "Medium", "High"};
static const char *const BLINK_PATTERN_NAMES[] = {"Off", "Single", "Double", "Triple", "Long", "Slow pulse", "Fast flash"};
static const char *const AUDIO_BACKEND_NAMES[] = {"Speaker (I2S)", "Off"};

static_assert(sizeof(SOUND_KIND_NAMES) / sizeof(SOUND_KIND_NAMES[0]) == SOUND_KIND_COUNT, "names match enum");
static_assert(sizeof(VOLUME_NAMES) / sizeof(VOLUME_NAMES[0]) == VOLUME_COUNT, "names match enum");
static_assert(sizeof(REPEAT_NAMES) / sizeof(REPEAT_NAMES[0]) == REPEAT_COUNT, "names match enum");
static_assert(sizeof(VIB_PATTERN_NAMES) / sizeof(VIB_PATTERN_NAMES[0]) == VIB_PATTERN_COUNT, "names match enum");
static_assert(sizeof(VIB_STRENGTH_NAMES) / sizeof(VIB_STRENGTH_NAMES[0]) == STRENGTH_COUNT, "names match enum");
static_assert(sizeof(BLINK_PATTERN_NAMES) / sizeof(BLINK_PATTERN_NAMES[0]) == BLINK_PATTERN_COUNT, "names match enum");
static_assert(sizeof(AUDIO_BACKEND_NAMES) / sizeof(AUDIO_BACKEND_NAMES[0]) == AUDIO_BACKEND_COUNT, "names match enum");

static const float VOLUME_MULTIPLIER[VOLUME_COUNT] = {1.0f, 0.25f, 0.5f, 1.5f, 2.0f};
static const uint32_t REPEAT_WINDOW_MS[REPEAT_COUNT] = {0, 1, 5000, 10000, 30000, 60000};
static const uint8_t VIB_STRENGTH_PERCENT[STRENGTH_COUNT] = {0, 50, 75, 100};

template <size_t N> static const char *nameAt(const char *const (&names)[N], uint8_t i)
{
    return i < N ? names[i] : "?";
}

const Tune &tune(uint8_t index)
{
    return TUNES[index < TUNE_COUNT ? index : 0];
}

const char *tuneName(uint8_t index)
{
    return tune(index).name;
}

const char *soundKindName(uint8_t kind)
{
    return nameAt(SOUND_KIND_NAMES, kind);
}

const char *volumeName(uint8_t step)
{
    return nameAt(VOLUME_NAMES, step);
}

const char *repeatName(uint8_t step)
{
    return nameAt(REPEAT_NAMES, step);
}

const char *vibPatternName(uint8_t id)
{
    return nameAt(VIB_PATTERN_NAMES, id);
}

const char *vibStrengthName(uint8_t step)
{
    return nameAt(VIB_STRENGTH_NAMES, step);
}

const char *blinkPatternName(uint8_t id)
{
    return nameAt(BLINK_PATTERN_NAMES, id);
}

const char *audioBackendName(uint8_t backend)
{
    return nameAt(AUDIO_BACKEND_NAMES, backend);
}

const Pattern &vibPatternSteps(uint8_t id)
{
    return id < VIB_PATTERN_COUNT ? VIB_PATTERNS[id] : EMPTY_PATTERN;
}

const Pattern &blinkPatternSteps(uint8_t id)
{
    return id < BLINK_PATTERN_COUNT ? BLINK_PATTERNS[id] : EMPTY_PATTERN;
}

float volumeGain(uint8_t step, float baseGain)
{
    const float gain = baseGain * (step < VOLUME_COUNT ? VOLUME_MULTIPLIER[step] : 1.0f);
    if (!(gain > 0.0f))
        return 0.0f;
    return gain > MAX_GAIN ? MAX_GAIN : gain;
}

uint32_t repeatWindowMs(uint8_t step)
{
    return step < REPEAT_COUNT ? REPEAT_WINDOW_MS[step] : 0;
}

uint8_t vibStrengthPercent(uint8_t step)
{
    return step < STRENGTH_COUNT ? VIB_STRENGTH_PERCENT[step] : 0;
}

bool isDefault(const Profile &p)
{
    return !(p.soundKind | p.tune | p.volume | p.repeat | p.vibPattern | p.vibStrength | p.blinkPattern);
}

static bool hasExtension(const char *name, size_t len, const char *ext)
{
    const size_t extLen = strlen(ext);
    if (len <= extLen)
        return false;
    for (size_t i = 0; i < extLen; i++) {
        char c = name[len - extLen + i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != ext[i])
            return false;
    }
    return true;
}

bool isValidAudioFileName(const char *name)
{
    if (!name)
        return false;
    size_t len = 0;
    while (len < FILE_NAME_LEN && name[len])
        len++;
    if (len == 0 || len >= FILE_NAME_LEN || name[0] == '.')
        return false;
    for (size_t i = 0; i < len; i++) {
        const unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7F || strchr("/\\:*?\"<>|", c))
            return false;
        if (c == '.' && name[i + 1] == '.')
            return false;
    }
    return hasExtension(name, len, ".wav") || hasExtension(name, len, ".mp3");
}

bool audioPath(const char *name, char *out, size_t outLen)
{
    if (!out || !outLen || !isValidAudioFileName(name))
        return false;
    const int n = snprintf(out, outLen, "%s/%s", AUDIO_DIR, name);
    return n > 0 && (size_t)n < outLen;
}

void sanitize(Profile &p)
{
    if (p.soundKind >= SOUND_KIND_COUNT)
        p.soundKind = SOUND_DEFAULT;
    if (p.tune >= TUNE_COUNT)
        p.tune = 0;
    if (p.volume >= VOLUME_COUNT)
        p.volume = VOLUME_DEFAULT;
    if (p.repeat >= REPEAT_COUNT)
        p.repeat = REPEAT_DEFAULT;
    if (p.vibPattern >= VIB_PATTERN_COUNT)
        p.vibPattern = VIB_DEFAULT;
    if (p.vibStrength >= STRENGTH_COUNT)
        p.vibStrength = STRENGTH_DEFAULT;
    if (p.blinkPattern >= BLINK_PATTERN_COUNT)
        p.blinkPattern = BLINK_OFF;

    p.file[FILE_NAME_LEN - 1] = '\0';
    size_t len = 0;
    while (p.file[len])
        len++;
    memset(p.file + len, 0, FILE_NAME_LEN - len);
    if (len && !isValidAudioFileName(p.file))
        memset(p.file, 0, FILE_NAME_LEN);
    if (p.soundKind == SOUND_FILE && !p.file[0])
        p.soundKind = SOUND_DEFAULT;
}

uint8_t slotForChannel(uint8_t channel, uint8_t primaryIndex)
{
    return channel ? channel : primaryIndex;
}

Decision resolve(const AlertInputs &in, const Profile &p)
{
    Decision d = {};
    // A bell, or any message on an unmuted channel, is what an explicit per-channel choice reacts to.
    const bool alertsThisPacket = in.containsBell || !in.isMuted;

    d.generic = (in.alertBell && in.containsBell) || (in.alertMessage && !in.isMuted);

    if (p.vibPattern == VIB_OFF) {
        d.vibra = false;
    } else if (p.vibPattern != VIB_DEFAULT) {
        d.vibra = alertsThisPacket;
        d.vibraCustom = d.vibra;
    } else {
        d.vibra = (in.alertBellVibra && in.containsBell) || (in.alertMessageVibra && !in.isMuted);
    }

    const bool explicitSound = p.soundKind == SOUND_TUNE || p.soundKind == SOUND_FILE;
    bool armBuzzer = false;
    bool buzzerOwn = false;
    if (p.soundKind == SOUND_SILENT) {
        d.buzzerShouldAlert = in.buzzerAlreadyAlerting;
    } else {
        const bool wantsSound = explicitSound
                                    ? alertsThisPacket
                                    : ((in.alertBellBuzzer && in.containsBell) || (in.alertMessageBuzzer && !in.isMuted));
        d.buzzerShouldAlert = in.buzzerAlreadyAlerting || (in.canBuzz && wantsSound);
        const bool directOnlySuppressed = in.buzzerDirectOnly && !in.isDmToUs && !in.containsBell && !explicitSound;
        d.buzzerFires = d.buzzerShouldAlert && !directOnlySuppressed;
        armBuzzer = d.buzzerShouldAlert;
        buzzerOwn = in.canBuzz && wantsSound && !directOnlySuppressed;
    }

    d.blink = p.blinkPattern != BLINK_OFF && alertsThisPacket;
    d.arm = d.generic || d.vibra || armBuzzer || d.blink;
    d.takesOver = d.generic || d.vibra || d.blink || buzzerOwn;
    return d;
}

static constexpr uint32_t MAGIC = 0x31504E43; // "CNP1", little endian
static constexpr uint8_t VERSION = 1;
static constexpr size_t BODY_BYTES = SLOT_COUNT * sizeof(Profile);
static constexpr size_t CRC_OFFSET = 8 + BODY_BYTES;

static void writeLE32(uint8_t *out, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        out[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t readLE32(const uint8_t *in)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
        v |= (uint32_t)in[i] << (8 * i);
    return v;
}

void setDefaults(Store &s)
{
    memset(&s, 0, sizeof(s));
    s.audioBackend = AUDIO_BACKEND_I2S;
}

size_t serialize(const Store &s, uint8_t *out, size_t cap)
{
    if (!out || cap < SERIALIZED_SIZE)
        return 0;
    writeLE32(out, MAGIC);
    out[4] = VERSION;
    out[5] = SLOT_COUNT;
    out[6] = s.audioBackend;
    out[7] = 0;
    memcpy(out + 8, s.slots, BODY_BYTES);
    writeLE32(out + CRC_OFFSET, crc32Buffer(out + 4, CRC_OFFSET - 4));
    return SERIALIZED_SIZE;
}

bool deserialize(const uint8_t *in, size_t len, Store &out)
{
    if (!in || len != SERIALIZED_SIZE || readLE32(in) != MAGIC || in[4] != VERSION || in[5] != SLOT_COUNT)
        return false;
    if (readLE32(in + CRC_OFFSET) != crc32Buffer(in + 4, CRC_OFFSET - 4))
        return false;

    Store parsed;
    setDefaults(parsed);
    parsed.audioBackend = in[6] < AUDIO_BACKEND_COUNT ? in[6] : (uint8_t)AUDIO_BACKEND_I2S;
    memcpy(parsed.slots, in + 8, BODY_BYTES);
    for (Profile &p : parsed.slots)
        sanitize(p);
    out = parsed;
    return true;
}

// The TFT UI runs on core 0 and the module on core 1, so the store sits behind stateLock. The lock is never held across file
// I/O or while taking spiLock.
static concurrency::Lock stateLock;
static Store store;
static bool loaded = false;
static uint32_t revision = 0;      // advances on every real edit
static uint32_t savedRevision = 0; // the revision the file on flash holds
static Profile pendingPreview = {};
static bool previewPending = false;

#ifdef PIO_UNIT_TESTING
void (*midSaveHookForTest)() = nullptr;
#endif

// Leaves out untouched and returns false when there is no usable file.
static bool loadFromDisk(Store &out)
{
#ifdef FSCom
    uint8_t buf[SERIALIZED_SIZE];
    size_t fileSize = 0, got = 0;
    {
        concurrency::LockGuard g(spiLock);
        auto f = FSCom.open(PREFS_PATH, FILE_O_READ);
        if (!f)
            return false;
        fileSize = f.size();
        if (fileSize == SERIALIZED_SIZE)
            got = f.read(buf, sizeof(buf));
        f.close();
    }
    Store parsed;
    if (got != SERIALIZED_SIZE || !deserialize(buf, got, parsed)) {
        LOG_WARN("channel_notify.dat is unreadable (%u bytes), using defaults", (unsigned)fileSize);
        return false;
    }
    out = parsed;
    return true;
#else
    (void)out;
    return false;
#endif
}

static void ensureLoaded()
{
    {
        concurrency::LockGuard g(&stateLock);
        if (loaded)
            return;
    }
    Store fresh;
    setDefaults(fresh);
    loadFromDisk(fresh);

    concurrency::LockGuard g(&stateLock);
    if (loaded)
        return; // another thread installed first, and may already have edited what it installed
    store = fresh;
    loaded = true;
    savedRevision = revision;
}

bool load()
{
    Store fresh;
    setDefaults(fresh);
    const bool ok = loadFromDisk(fresh);

    concurrency::LockGuard g(&stateLock);
    store = fresh;
    loaded = true;
    savedRevision = revision;
    return ok;
}

// False when nothing is waiting to be saved; otherwise a consistent copy of the store and the revision it holds.
static bool snapshotIfDirty(uint8_t *buf, size_t &len, uint32_t &snapshot)
{
    concurrency::LockGuard g(&stateLock);
    if (revision == savedRevision)
        return false;
    snapshot = revision;
    len = serialize(store, buf, SERIALIZED_SIZE);
    return true;
}

bool saveIfDirty()
{
    uint8_t buf[SERIALIZED_SIZE];
    size_t len = 0;
    uint32_t snapshot = 0;
    if (!snapshotIfDirty(buf, len, snapshot))
        return true;
#ifdef FSCom
    if (!powerHAL_isPowerLevelSafe() || !len)
        return false;

    // SafeFile takes spiLock itself in its constructor and close(); never nest it.
    {
        concurrency::LockGuard g(spiLock);
        FSCom.mkdir("/prefs");
    }
    std::optional<SafeFile> f;
    f.emplace(PREFS_PATH, true);
    size_t written;
    {
        concurrency::LockGuard g(spiLock);
        written = f->write(buf, len);
    }
    if (written != len) {
        LOG_WARN("Could not write %s (%u of %u bytes)", PREFS_PATH, (unsigned)written, (unsigned)len);
        concurrency::LockGuard g(spiLock);
        f.reset();
        return false;
    }
    if (!f->close()) {
        LOG_WARN("Could not save %s", PREFS_PATH);
        return false;
    }
#ifdef PIO_UNIT_TESTING
    if (midSaveHookForTest)
        midSaveHookForTest();
#endif
    // Only what was written is marked saved, so an edit made while the file was being written stays dirty.
    concurrency::LockGuard g(&stateLock);
    savedRevision = snapshot;
    return true;
#else
    return false;
#endif
}

Profile get(uint8_t slot)
{
    Profile p = {};
    if (slot >= SLOT_COUNT)
        return p;
    ensureLoaded();
    {
        concurrency::LockGuard g(&stateLock);
        p = store.slots[slot];
    }
    sanitize(p);
    return p;
}

void set(uint8_t slot, const Profile &p)
{
    if (slot >= SLOT_COUNT)
        return;
    ensureLoaded();
    Profile clean = p;
    sanitize(clean);

    concurrency::LockGuard g(&stateLock);
    if (memcmp(&store.slots[slot], &clean, sizeof(Profile)) != 0) {
        store.slots[slot] = clean;
        revision++;
    }
}

uint8_t audioBackend()
{
    ensureLoaded();
    concurrency::LockGuard g(&stateLock);
    return store.audioBackend < AUDIO_BACKEND_COUNT ? store.audioBackend : (uint8_t)AUDIO_BACKEND_I2S;
}

void setAudioBackend(uint8_t backend)
{
    ensureLoaded();
    if (backend >= AUDIO_BACKEND_COUNT)
        backend = AUDIO_BACKEND_I2S;

    concurrency::LockGuard g(&stateLock);
    if (store.audioBackend != backend) {
        store.audioBackend = backend;
        revision++;
    }
}

void postPreview(const Profile &p)
{
    Profile clean = p;
    sanitize(clean);

    concurrency::LockGuard g(&stateLock);
    pendingPreview = clean;
    previewPending = true;
}

bool takePreview(Profile &out)
{
    concurrency::LockGuard g(&stateLock);
    if (!previewPending)
        return false;
    out = pendingPreview;
    previewPending = false;
    return true;
}

#ifdef PIO_UNIT_TESTING
void resetForTest()
{
    concurrency::LockGuard g(&stateLock);
    setDefaults(store);
    loaded = false;
    revision = 0;
    savedRevision = 0;
    pendingPreview = {};
    previewPending = false;
    midSaveHookForTest = nullptr;
}
#endif

void PatternPlayer::start(const Pattern &p, uint32_t nowMs)
{
    pattern = p;
    if (pattern.count > MAX_STEPS)
        pattern.count = MAX_STEPS;
    for (uint8_t i = 0; i < pattern.count; i++) {
        if (pattern.stepMs[i] == 0)
            pattern.stepMs[i] = 1; // a zero-length step would be skipped without ever driving the output
    }
    index = 0;
    running = pattern.count > 0;
    waiting = false;
    on = running;
    stepStartMs = nowMs;
}

void PatternPlayer::stop()
{
    running = false;
    waiting = false;
    on = false;
}

bool PatternPlayer::update(uint32_t nowMs, bool mayRepeat)
{
    const bool before = outputOn();
    for (;;) {
        if (running) {
            const uint32_t stepEnd = stepStartMs + pattern.stepMs[index];
            if (!Throttle::deadlinePassedAt(nowMs, stepEnd))
                break;
            stepStartMs = stepEnd;
            if (++index < pattern.count) {
                on = !on;
            } else {
                running = false;
                on = false;
                waiting = true;
            }
        } else if (waiting) {
            if (!mayRepeat) {
                waiting = false;
                break;
            }
            const uint32_t restartAt = stepStartMs + PATTERN_GAP_MS;
            if (!Throttle::deadlinePassedAt(nowMs, restartAt))
                break;
            stepStartMs = restartAt;
            index = 0;
            on = true;
            running = true;
        } else {
            break;
        }
    }
    return outputOn() != before;
}

uint32_t PatternPlayer::msUntilNextStep(uint32_t nowMs) const
{
    if (!active())
        return UINT32_MAX;
    const uint32_t deadline = stepStartMs + (running ? pattern.stepMs[index] : PATTERN_GAP_MS);
    return Throttle::deadlinePassedAt(nowMs, deadline) ? 0 : deadline - nowMs;
}

} // namespace ChannelNotify

#endif // MESHTASTIC_CHANNEL_NOTIFY
