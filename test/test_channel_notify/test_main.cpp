/*
 * Per-channel notification profiles: ChannelNotify::resolve(), the Profile store (serialize, deserialize, load,
 * saveIfDirty, get, set), sanitize(), isValidAudioFileName(), audioPath(), volumeGain(), PatternPlayer and the
 * tune / name / pattern tables, all in src/modules/ChannelNotify.{h,cpp}.
 *
 * Why this behaviour is required
 *  - The feature is additive. A channel nobody configured has an all-zero Profile, and resolve() must then give
 *    exactly the decision the pre-feature ExternalNotificationModule::handleReceived() gave, for every
 *    combination of its twelve inputs. legacy() below is that old logic, copied from before the change.
 *  - An explicit choice only widens what the user asked for. A tune or file still needs canBuzz(), a muted
 *    channel stays quiet unless the packet carries a bell, and Silent never sounds.
 *  - One profile at a time drives the running alert: that of the newest message to start an output of its own
 *    (Decision::takesOver). A message that only restarts the buzzer an earlier alert latched, or whose sound is
 *    suppressed, disabled or Silent, must leave the running profile alone.
 *  - The store lives in flash. A damaged or foreign file must never half-apply, and settings that did not change
 *    must not cost a flash write.
 *  - The TFT UI runs on core 0 and the module on core 1. A save marks as saved only what it wrote, so an edit made
 *    while the file is being written is written by the next save instead of being lost. The Test button posts its
 *    profile to a one-slot box that the module's thread empties: delivered once, the last post wins, never saved.
 *  - File names come from the SD card and from the UI. None may leave /Audio, and only .wav / .mp3 are played.
 *  - ESP8266Audio keeps the gain as uint8_t(gain * 64), so a gain of 4.0 wraps to silence.
 *  - PatternPlayer runs from the module's thread against millis(), which wraps every 49.7 days, and must survive
 *    a stalled thread and a bad step count.
 *  - Both RTTTL players (ESP8266Audio on I2S, NonBlockingRtttl on PWM) must read every tune the same way.
 *
 * Regressions guarded (each group of assertions fails if the matching behaviour returns)
 *  - The default path drifting from the legacy decision; an explicit tune sounding with the buzzer disabled, a
 *    Silent channel making noise, or a muted channel alerting.
 *  - A muted channel's tune replaying because another alert was still sounding when its message arrived.
 *  - Reordering an enum or a Profile field, which silently renumbers every saved profile.
 *  - A "../x.wav" or a non-audio name reaching the SD card; a Max volume that is silent.
 *  - A pattern reading past its table; a repeat firing at once after a millis() wrap.
 *  - A tune that ends in a digit (ESP8266Audio over-reads it) or that plays differently in the two players.
 *  - An edit made during a save being marked saved and never written; a Test preview that plays twice, plays with
 *    out-of-range values, is lost to an earlier one, appears from an empty box, or is written to flash.
 */
#include "MeshTypes.h"
#include "TestUtil.h"
#include "configuration.h"
#include <unity.h>

#if defined(ARCH_PORTDUINO)
#define CN_TEST_ENTRY extern "C"
#else
#define CN_TEST_ENTRY
#endif

#if MESHTASTIC_CHANNEL_NOTIFY

#include "FSCommon.h"
#include "modules/ChannelNotify.h"
#include <ctype.h>
#include <initializer_list>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace CN = ChannelNotify;

namespace
{

constexpr size_t STORE_BYTES = CN::SERIALIZED_SIZE;
constexpr size_t SLOT_AT = 8;
constexpr size_t CRC_AT = STORE_BYTES - 4;
constexpr uint32_t MASK_COUNT = 1u << 12; // one bit per AlertInputs field

static_assert(STORE_BYTES == 324, "the on-flash size is part of the format");
static_assert(sizeof(CN::Profile) == 39, "the on-flash slot size is part of the format");
static_assert(sizeof(CN::Store) == 1 + CN::SLOT_COUNT * sizeof(CN::Profile), "Store must not pad");

__attribute__((format(printf, 1, 2))) void failf(const char *fmt, ...)
{
    char msg[220];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    TEST_FAIL_MESSAGE(msg);
}

// Bit n of the mask is the n-th AlertInputs field, in declaration order.
CN::AlertInputs inputsFromMask(uint16_t m)
{
    CN::AlertInputs in = {};
    in.containsBell = (m >> 0) & 1u;
    in.isDmToUs = (m >> 1) & 1u;
    in.isMuted = (m >> 2) & 1u;
    in.buzzerDirectOnly = (m >> 3) & 1u;
    in.canBuzz = (m >> 4) & 1u;
    in.buzzerAlreadyAlerting = (m >> 5) & 1u;
    in.alertBell = (m >> 6) & 1u;
    in.alertMessage = (m >> 7) & 1u;
    in.alertBellVibra = (m >> 8) & 1u;
    in.alertMessageVibra = (m >> 9) & 1u;
    in.alertBellBuzzer = (m >> 10) & 1u;
    in.alertMessageBuzzer = (m >> 11) & 1u;
    return in;
}

struct Legacy {
    bool generic;
    bool vibra;
    bool buzzerShouldAlert;
    bool buzzerFires;
    bool arm;
};

// The decision ExternalNotificationModule::handleReceived() made before per-channel profiles existed.
Legacy legacy(const CN::AlertInputs &in)
{
    Legacy l;
    l.generic = (in.alertBell && in.containsBell) || (in.alertMessage && !in.isMuted);
    l.vibra = (in.alertBellVibra && in.containsBell) || (in.alertMessageVibra && !in.isMuted);
    l.buzzerShouldAlert = in.buzzerAlreadyAlerting ||
                          (in.canBuzz && ((in.alertBellBuzzer && in.containsBell) || (in.alertMessageBuzzer && !in.isMuted)));
    l.arm = l.generic || l.vibra || l.buzzerShouldAlert;
    l.buzzerFires = l.buzzerShouldAlert && !(in.buzzerDirectOnly && !in.isDmToUs && !in.containsBell);
    return l;
}

// Returns why a decision is wrong for this profile and input, or NULL when every invariant holds.
const char *invariantBroken(const CN::AlertInputs &in, const CN::Profile &p, const CN::Decision &d, const Legacy &l)
{
    const bool alerts = in.containsBell || !in.isMuted;
    const bool explicitSound = p.soundKind == CN::SOUND_TUNE || p.soundKind == CN::SOUND_FILE;
    const bool vibPreset = p.vibPattern != CN::VIB_DEFAULT && p.vibPattern != CN::VIB_OFF;

    if (d.generic != l.generic)
        return "the generic output follows the global flags only";
    if (in.buzzerAlreadyAlerting && !d.buzzerShouldAlert)
        return "a latched buzzer must stay latched";
    if (d.buzzerFires && !d.buzzerShouldAlert)
        return "buzzerFires without buzzerShouldAlert";
    if (!in.canBuzz && !in.buzzerAlreadyAlerting && d.buzzerShouldAlert)
        return "sound while the buzzer is disabled";
    if (d.vibraCustom && !d.vibra)
        return "custom vibration without vibration";
    if (p.vibPattern == CN::VIB_OFF && d.vibra)
        return "vibration Off still vibrates";
    if (p.vibPattern == CN::VIB_DEFAULT && (d.vibra != l.vibra || d.vibraCustom))
        return "default vibration differs from the global one";
    if (vibPreset && (d.vibra != alerts || d.vibraCustom != d.vibra))
        return "a vibration preset must follow the alert condition";
    if (p.soundKind == CN::SOUND_DEFAULT && (d.buzzerShouldAlert != l.buzzerShouldAlert || d.buzzerFires != l.buzzerFires))
        return "default sound differs from the global one";
    if (p.soundKind == CN::SOUND_SILENT && d.buzzerFires)
        return "Silent made a sound";
    if (explicitSound) {
        if (d.buzzerShouldAlert != (in.buzzerAlreadyAlerting || (in.canBuzz && alerts)))
            return "an explicit sound needs canBuzz and an alert, nothing else";
        if (d.buzzerFires != d.buzzerShouldAlert)
            return "an explicit sound must bypass direct-only mode";
    }
    if (p.blinkPattern == CN::BLINK_OFF && d.blink)
        return "blink Off still blinks";
    if (p.blinkPattern != CN::BLINK_OFF && d.blink != alerts)
        return "blink must follow the alert condition";
    if (d.arm != (d.generic || d.vibra || d.blink || (d.buzzerShouldAlert && p.soundKind != CN::SOUND_SILENT)))
        return "arm must be the OR of every output that will run";

    bool ownsSound = false;
    if (explicitSound)
        ownsSound = in.canBuzz && alerts;
    else if (p.soundKind == CN::SOUND_DEFAULT)
        ownsSound = in.canBuzz && ((in.alertBellBuzzer && in.containsBell) || (in.alertMessageBuzzer && !in.isMuted)) &&
                    !(in.buzzerDirectOnly && !in.isDmToUs && !in.containsBell);
    if (d.takesOver != (d.generic || d.vibra || d.blink || ownsSound))
        return "a message takes over exactly when it starts an output of its own";
    return NULL;
}

CN::AlertInputs plainMessage()
{
    CN::AlertInputs in = {};
    in.canBuzz = true;
    return in;
}

CN::Profile profileOf(uint8_t sound, uint8_t vib, uint8_t blink)
{
    CN::Profile p = {};
    p.soundKind = sound;
    p.vibPattern = vib;
    p.blinkPattern = blink;
    return p;
}

void expectTakesOver(const char *what, bool expected, const CN::AlertInputs &in, const CN::Profile &p)
{
    if (CN::resolve(in, p).takesOver != expected)
        failf("%s: takesOver should be %s", what, expected ? "true" : "false");
}

// Every field differs between slots, so a swapped or shifted slot cannot round-trip by accident.
CN::Profile distinctProfile(unsigned i)
{
    CN::Profile p = {};
    p.soundKind = i % 4;
    p.tune = (i * 5 + 3) % CN::TUNE_COUNT;
    p.volume = i % CN::VOLUME_COUNT;
    p.repeat = (i + 1) % CN::REPEAT_COUNT;
    p.vibPattern = (i + 2) % CN::VIB_PATTERN_COUNT;
    p.vibStrength = (i + 1) % CN::STRENGTH_COUNT;
    p.blinkPattern = (i + 3) % CN::BLINK_PATTERN_COUNT;
    snprintf(p.file, sizeof(p.file), "ch%u.wav", i);
    CN::sanitize(p);
    return p;
}

CN::Store makeStore()
{
    CN::Store s = {};
    s.audioBackend = CN::AUDIO_BACKEND_OFF;
    for (uint8_t i = 0; i < CN::SLOT_COUNT; i++)
        s.slots[i] = distinctProfile(i);
    return s;
}

// Independent bitwise CRC-32 (reflected 0xEDB88320), so the test does not trust the library under test.
uint32_t crc32Ref(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// Recompute the trailing CRC after a deliberate edit, so only that edit can be the reason for a rejection.
void reseal(uint8_t *buf)
{
    const uint32_t crc = crc32Ref(buf + 4, CRC_AT - 4);
    for (int i = 0; i < 4; i++)
        buf[CRC_AT + i] = (uint8_t)(crc >> (8 * i));
}

// A rejected buffer must also leave the caller's Store alone.
void expectRejected(const uint8_t *buf, size_t len, const char *what)
{
    CN::Store out;
    memset(&out, 0xEE, sizeof(out));
    if (CN::deserialize(buf, len, out))
        failf("accepted: %s", what);
    const uint8_t *raw = reinterpret_cast<const uint8_t *>(&out);
    for (size_t i = 0; i < sizeof(out); i++) {
        if (raw[i] != 0xEE)
            failf("%s: a rejected buffer changed output byte %u", what, (unsigned)i);
    }
}

bool allBytesEqual(const uint8_t *p, size_t n, uint8_t v)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] != v)
            return false;
    }
    return true;
}

bool profilesEqual(const CN::Profile &a, const CN::Profile &b)
{
    return memcmp(&a, &b, sizeof(CN::Profile)) == 0;
}

bool samePattern(const CN::Pattern &a, const CN::Pattern &b)
{
    return a.count == b.count && memcmp(a.stepMs, b.stepMs, a.count * sizeof(a.stepMs[0])) == 0;
}

bool readFile(const char *path, std::vector<uint8_t> &out)
{
    auto f = FSCom.open(path, FILE_O_READ);
    if (!f)
        return false;
    out.resize(f.size());
    if (!out.empty())
        f.read(out.data(), out.size());
    f.close();
    return true;
}

void writeFile(const char *path, const uint8_t *data, size_t len)
{
    FSCom.mkdir("/prefs");
    FSCom.remove(path);
    auto f = FSCom.open(path, FILE_O_WRITE);
    TEST_ASSERT_TRUE_MESSAGE((bool)f, "cannot create the test file");
    f.write(data, len);
    f.close();
}

bool isRtttlDuration(unsigned d)
{
    return d == 1 || d == 2 || d == 4 || d == 8 || d == 16 || d == 32;
}

// Accepts only the form both RTTTL players read identically: [dur]note[#][octave][.], octaves 4..7.
// Returns what is wrong with the string, or NULL; totalMs is the playing time at the tune's tempo.
const char *rtttlProblem(const char *s, uint32_t &totalMs)
{
    totalMs = 0;
    const size_t len = strlen(s);
    if (len == 0 || len > CN::MAX_RTTTL_LEN)
        return "empty or longer than the ringtone buffer";
    if (isdigit((unsigned char)s[len - 1]))
        return "ends in a digit, which ESP8266Audio reads past the end of the string";

    const char *p = s;
    size_t titleLen = 0;
    for (; *p && *p != ':'; p++, titleLen++) {
        if (!isalnum((unsigned char)*p))
            return "title is not alphanumeric";
    }
    if (*p != ':' || titleLen == 0 || titleLen > 10)
        return "title missing or longer than 10 characters";
    p++;

    unsigned defDur = 0, defOct = 0, bpm = 0;
    unsigned *headerValue[3] = {&defDur, &defOct, &bpm};
    const char headerKey[3] = {'d', 'o', 'b'};
    for (int k = 0; k < 3; k++) {
        if (p[0] != headerKey[k] || p[1] != '=')
            return "header must read d=,o=,b= in that order";
        p += 2;
        if (!isdigit((unsigned char)*p))
            return "header value is not a number";
        unsigned v = 0;
        while (isdigit((unsigned char)*p))
            v = v * 10 + (unsigned)(*p++ - '0');
        *headerValue[k] = v;
        if (*p++ != (k == 2 ? ':' : ','))
            return "bad header separator";
    }
    if (!isRtttlDuration(defDur))
        return "default duration is not 1, 2, 4, 8, 16 or 32";
    if (defOct < 4 || defOct > 7)
        return "default octave outside 4..7";
    if (bpm < 25 || bpm > 900)
        return "tempo outside 25..900";
    const uint32_t wholeMs = 240000u / bpm;

    bool anyNote = false;
    while (*p) {
        unsigned dur = defDur;
        if (isdigit((unsigned char)*p)) {
            dur = 0;
            while (isdigit((unsigned char)*p))
                dur = dur * 10 + (unsigned)(*p++ - '0');
            if (!isRtttlDuration(dur))
                return "note duration is not 1, 2, 4, 8, 16 or 32";
        }

        const char letter = *p++;
        int note = 0;
        switch (letter) {
        case 'c':
            note = 1;
            break;
        case 'd':
            note = 3;
            break;
        case 'e':
            note = 5;
            break;
        case 'f':
            note = 6;
            break;
        case 'g':
            note = 8;
            break;
        case 'a':
            note = 10;
            break;
        case 'b':
            note = 12;
            break;
        case 'p':
            break;
        default:
            return "unknown note letter";
        }
        const bool pause = letter == 'p';

        if (*p == '#') {
            if (pause)
                return "a pause cannot be sharp";
            note++;
            p++;
        }
        unsigned octave = defOct;
        if (isdigit((unsigned char)*p)) {
            if (pause)
                return "an octave after a pause";
            octave = (unsigned)(*p++ - '0');
            if (isdigit((unsigned char)*p))
                return "octave must be a single digit";
        }
        if (!pause && (octave < 4 || octave > 7))
            return "octave outside 4..7";
        if (!pause && (octave - 4) * 12 + (unsigned)note > 48)
            return "note beyond the 49-entry ESP8266Audio frequency table";

        uint32_t ms = wholeMs / dur;
        if (*p == '.') {
            ms += ms / 2;
            p++;
        }
        totalMs += ms;
        anyNote = true;

        if (*p == ',') {
            p++;
            if (*p == '\0')
                return "trailing comma";
        } else if (*p != '\0') {
            return "unexpected character after a note";
        }
    }
    return anyNote ? NULL : "no notes";
}

} // namespace

void setUp(void)
{
    CN::resetForTest();
    FSCom.remove(CN::PREFS_PATH);
}

void tearDown(void) {}

// ---- resolve() ----

// The shaped profile changes only fields that must not matter while sound, vibration and blink stay on Default.
void test_resolve_defaultProfileMatchesLegacyForEveryInput()
{
    CN::Profile shaped = {};
    shaped.volume = CN::VOLUME_MAX;
    shaped.repeat = CN::REPEAT_30S;
    shaped.vibStrength = CN::STRENGTH_LOW;
    shaped.tune = 9;
    strcpy(shaped.file, "x.wav");
    const CN::Profile zero = {};
    const CN::Profile *profiles[] = {&zero, &shaped};

    for (const CN::Profile *p : profiles) {
        for (uint32_t m = 0; m < MASK_COUNT; m++) {
            const CN::AlertInputs in = inputsFromMask(m);
            const Legacy l = legacy(in);
            const CN::Decision d = CN::resolve(in, *p);
            if (d.generic != l.generic || d.vibra != l.vibra || d.buzzerShouldAlert != l.buzzerShouldAlert ||
                d.buzzerFires != l.buzzerFires || d.arm != l.arm || d.vibraCustom || d.blink)
                failf("default profile differs from the legacy decision for input mask 0x%03x", (unsigned)m);
        }
    }
}

void test_resolve_invariantsHoldForEveryProfileShapeAndInput()
{
    for (uint8_t sound = 0; sound < CN::SOUND_KIND_COUNT; sound++) {
        for (uint8_t vib = 0; vib < CN::VIB_PATTERN_COUNT; vib++) {
            for (uint8_t blink = 0; blink < CN::BLINK_PATTERN_COUNT; blink++) {
                const CN::Profile p = profileOf(sound, vib, blink);
                for (uint32_t m = 0; m < MASK_COUNT; m++) {
                    const CN::AlertInputs in = inputsFromMask(m);
                    const char *why = invariantBroken(in, p, CN::resolve(in, p), legacy(in));
                    if (why)
                        failf("%s (sound %u, vib %u, blink %u, input mask 0x%03x)", why, (unsigned)sound, (unsigned)vib,
                              (unsigned)blink, (unsigned)m);
                }
            }
        }
    }
}

void test_resolve_explicitSoundPlaysWithoutGlobalBuzzerFlags()
{
    const CN::Profile none = {};
    TEST_ASSERT_FALSE_MESSAGE(CN::resolve(plainMessage(), none).buzzerShouldAlert, "control: no global flag, no sound");

    // Every global buzzer flag is off, so only the channel's own choice can make this sound.
    for (uint8_t kind : {CN::SOUND_TUNE, CN::SOUND_FILE}) {
        const CN::Decision d = CN::resolve(plainMessage(), profileOf(kind, CN::VIB_DEFAULT, CN::BLINK_OFF));
        TEST_ASSERT_TRUE_MESSAGE(d.buzzerShouldAlert, "an explicit sound should arm the buzzer");
        TEST_ASSERT_TRUE_MESSAGE(d.buzzerFires, "an explicit sound should fire");
        TEST_ASSERT_TRUE_MESSAGE(d.arm, "an explicit sound should arm the alert");
        TEST_ASSERT_FALSE_MESSAGE(d.generic, "the generic output stays on the global flags");
        TEST_ASSERT_FALSE_MESSAGE(d.vibra, "no vibration was asked for");
    }
}

void test_resolve_explicitSoundStillRequiresCanBuzz()
{
    CN::AlertInputs in = plainMessage();
    in.canBuzz = false;
    in.alertMessageBuzzer = true; // the global flag does not change the answer either
    for (uint8_t kind : {CN::SOUND_TUNE, CN::SOUND_FILE}) {
        const CN::Decision d = CN::resolve(in, profileOf(kind, CN::VIB_DEFAULT, CN::BLINK_OFF));
        TEST_ASSERT_FALSE_MESSAGE(d.buzzerShouldAlert, "a disabled buzzer must stay silent");
        TEST_ASSERT_FALSE_MESSAGE(d.buzzerFires, "a disabled buzzer must not fire");
        TEST_ASSERT_FALSE_MESSAGE(d.arm, "nothing is left to arm");
    }
}

void test_resolve_explicitSoundBypassesDirectOnlyMode()
{
    CN::AlertInputs in = plainMessage(); // a broadcast: not for us, no bell
    in.buzzerDirectOnly = true;
    in.alertMessageBuzzer = true;

    const CN::Decision global = CN::resolve(in, CN::Profile{});
    TEST_ASSERT_TRUE_MESSAGE(global.buzzerShouldAlert, "control: the global buzzer wants to sound");
    TEST_ASSERT_FALSE_MESSAGE(global.buzzerFires, "control: DIRECT_MSG_ONLY suppresses the global buzzer");

    const CN::Decision chosen = CN::resolve(in, profileOf(CN::SOUND_TUNE, CN::VIB_DEFAULT, CN::BLINK_OFF));
    TEST_ASSERT_TRUE_MESSAGE(chosen.buzzerFires, "a channel that picked a tune is meant to be heard");
}

void test_resolve_mutedChannelStaysQuietUnlessItIsABell()
{
    const CN::Profile p = profileOf(CN::SOUND_TUNE, CN::VIB_DOUBLE, CN::BLINK_SINGLE);
    CN::AlertInputs in = plainMessage();
    in.isMuted = true;

    CN::Decision d = CN::resolve(in, p);
    TEST_ASSERT_FALSE_MESSAGE(d.buzzerShouldAlert, "muted: no sound");
    TEST_ASSERT_FALSE_MESSAGE(d.vibra, "muted: no vibration");
    TEST_ASSERT_FALSE_MESSAGE(d.vibraCustom, "muted: no vibration pattern");
    TEST_ASSERT_FALSE_MESSAGE(d.blink, "muted: no blink");
    TEST_ASSERT_FALSE_MESSAGE(d.arm, "muted: nothing armed");

    in.containsBell = true;
    d = CN::resolve(in, p);
    TEST_ASSERT_TRUE_MESSAGE(d.vibra, "a bell breaks through the mute: vibration");
    TEST_ASSERT_TRUE_MESSAGE(d.vibraCustom, "a bell breaks through the mute: vibration pattern");
    TEST_ASSERT_TRUE_MESSAGE(d.buzzerFires, "a bell breaks through the mute: sound");
    TEST_ASSERT_TRUE_MESSAGE(d.blink, "a bell breaks through the mute: blink");
    TEST_ASSERT_TRUE_MESSAGE(d.arm, "a bell breaks through the mute: armed");
}

void test_resolve_silentNeverFiresButKeepsTheLatch()
{
    const CN::Profile silent = profileOf(CN::SOUND_SILENT, CN::VIB_DEFAULT, CN::BLINK_OFF);
    CN::AlertInputs in = plainMessage();
    in.alertMessageBuzzer = true;

    CN::Decision d = CN::resolve(in, silent);
    TEST_ASSERT_FALSE_MESSAGE(d.buzzerShouldAlert, "Silent: no sound even though the global flag is on");
    TEST_ASSERT_FALSE_MESSAGE(d.buzzerFires, "Silent: never fires");
    TEST_ASSERT_FALSE_MESSAGE(d.arm, "Silent: nothing to arm");

    in.buzzerAlreadyAlerting = true; // an earlier alert is still sounding and must be allowed to finish
    d = CN::resolve(in, silent);
    TEST_ASSERT_TRUE_MESSAGE(d.buzzerShouldAlert, "the latch of an earlier alert is kept");
    TEST_ASSERT_FALSE_MESSAGE(d.buzzerFires, "Silent: a latched buzzer is not restarted");
    TEST_ASSERT_FALSE_MESSAGE(d.arm, "Silent: a latched buzzer alone arms nothing");

    in = plainMessage();
    in.alertMessage = true;
    in.alertMessageVibra = true;
    d = CN::resolve(in, silent);
    TEST_ASSERT_TRUE_MESSAGE(d.generic, "Silent leaves the generic output alone");
    TEST_ASSERT_TRUE_MESSAGE(d.vibra, "Silent leaves the global vibration alone");
    TEST_ASSERT_TRUE_MESSAGE(d.arm, "the other outputs still arm the alert");
    TEST_ASSERT_FALSE_MESSAGE(d.buzzerFires, "Silent: still no sound");
}

void test_resolve_vibrationOffBeatsGlobalVibration()
{
    CN::AlertInputs in = plainMessage();
    in.containsBell = true;
    in.alertBell = true;
    in.alertBellVibra = true;
    in.alertMessage = true;
    in.alertMessageVibra = true;

    CN::Decision d = CN::resolve(in, profileOf(CN::SOUND_DEFAULT, CN::VIB_DEFAULT, CN::BLINK_OFF));
    TEST_ASSERT_TRUE_MESSAGE(d.vibra, "control: the global flags vibrate");
    TEST_ASSERT_FALSE_MESSAGE(d.vibraCustom, "control: the stock vibration is not a custom pattern");

    d = CN::resolve(in, profileOf(CN::SOUND_DEFAULT, CN::VIB_OFF, CN::BLINK_OFF));
    TEST_ASSERT_FALSE_MESSAGE(d.vibra, "Off beats the global vibration flags");
    TEST_ASSERT_FALSE_MESSAGE(d.vibraCustom, "Off is not a pattern");
    TEST_ASSERT_TRUE_MESSAGE(d.generic, "Off must not touch the generic output");
    TEST_ASSERT_TRUE_MESSAGE(d.arm, "the generic output still arms the alert");
}

void test_resolve_vibrationPresetWorksWithoutGlobalFlags()
{
    const CN::Decision d = CN::resolve(plainMessage(), profileOf(CN::SOUND_DEFAULT, CN::VIB_HEARTBEAT, CN::BLINK_OFF));
    TEST_ASSERT_TRUE_MESSAGE(d.vibra, "a chosen pattern vibrates without a global flag");
    TEST_ASSERT_TRUE_MESSAGE(d.vibraCustom, "and is played as the custom pattern");
    TEST_ASSERT_TRUE_MESSAGE(d.arm, "and arms the alert");
    TEST_ASSERT_FALSE_MESSAGE(d.buzzerFires, "it adds no sound");
    TEST_ASSERT_FALSE_MESSAGE(d.generic, "and does not touch the generic output");
}

void test_resolve_blinkAloneArmsTheAlert()
{
    const CN::Decision d = CN::resolve(plainMessage(), profileOf(CN::SOUND_DEFAULT, CN::VIB_DEFAULT, CN::BLINK_TRIPLE));
    TEST_ASSERT_TRUE_MESSAGE(d.blink, "a chosen blink pattern blinks");
    TEST_ASSERT_TRUE_MESSAGE(d.arm, "and arms the alert on its own");
    TEST_ASSERT_FALSE_MESSAGE(d.vibra, "it adds no vibration");
    TEST_ASSERT_FALSE_MESSAGE(d.buzzerFires, "it adds no sound");
    TEST_ASSERT_FALSE_MESSAGE(d.generic, "and does not touch the generic output");
}

void test_resolve_latchedBuzzerAloneDoesNotTakeOver()
{
    CN::AlertInputs in = plainMessage();
    in.buzzerAlreadyAlerting = true;

    // Unmuted, but nothing is enabled globally, so the default profile starts nothing of its own.
    CN::Decision d = CN::resolve(in, CN::Profile{});
    TEST_ASSERT_TRUE_MESSAGE(d.buzzerFires, "control: a latched buzzer restarts, as it always did");
    TEST_ASSERT_FALSE_MESSAGE(d.takesOver, "restarting the running sound is not a new alert");

    // A muted channel starts nothing even when it has its own tune, vibration and blink.
    in.isMuted = true;
    for (uint8_t sound : {CN::SOUND_DEFAULT, CN::SOUND_TUNE, CN::SOUND_FILE}) {
        d = CN::resolve(in, profileOf(sound, CN::VIB_DOUBLE, CN::BLINK_SINGLE));
        TEST_ASSERT_TRUE_MESSAGE(d.buzzerFires, "control: the latched buzzer restarts");
        TEST_ASSERT_FALSE_MESSAGE(d.takesOver, "a muted channel must not replace the sound that is playing");
    }
}

void test_resolve_eachOutputAloneTakesOver()
{
    const CN::Profile none = {};
    expectTakesOver("control, nothing enabled", false, plainMessage(), none);

    CN::AlertInputs in = plainMessage();
    in.alertMessage = true;
    expectTakesOver("generic output", true, in, none);

    in = plainMessage();
    in.alertMessageVibra = true;
    expectTakesOver("global vibration", true, in, none);

    expectTakesOver("vibration preset", true, plainMessage(), profileOf(CN::SOUND_DEFAULT, CN::VIB_SHORT, CN::BLINK_OFF));
    expectTakesOver("blink pattern", true, plainMessage(), profileOf(CN::SOUND_DEFAULT, CN::VIB_DEFAULT, CN::BLINK_SINGLE));

    // A sound counts whether or not an earlier alert already latched the buzzer.
    for (bool latched : {false, true}) {
        in = plainMessage();
        in.buzzerAlreadyAlerting = latched;
        expectTakesOver(latched ? "explicit tune, latched" : "explicit tune", true, in,
                        profileOf(CN::SOUND_TUNE, CN::VIB_DEFAULT, CN::BLINK_OFF));
        in.alertMessageBuzzer = true;
        expectTakesOver(latched ? "default sound, latched" : "default sound", true, in, none);
    }
}

void test_resolve_directOnlySuppressedSoundDoesNotTakeOver()
{
    CN::AlertInputs in = plainMessage(); // a broadcast: not for us, no bell
    in.buzzerDirectOnly = true;
    in.alertMessageBuzzer = true;

    const CN::Decision d = CN::resolve(in, CN::Profile{});
    TEST_ASSERT_TRUE_MESSAGE(d.buzzerShouldAlert, "control: the global buzzer wants to sound");
    TEST_ASSERT_FALSE_MESSAGE(d.buzzerFires, "control: DIRECT_MSG_ONLY suppresses it");
    TEST_ASSERT_FALSE_MESSAGE(d.takesOver, "a suppressed sound is not an alert of its own");

    in.isDmToUs = true;
    expectTakesOver("direct message", true, in, CN::Profile{});
}

void test_resolve_soundThatCannotPlayDoesNotTakeOver()
{
    CN::AlertInputs in = plainMessage();
    in.canBuzz = false;
    in.alertMessageBuzzer = true;
    expectTakesOver("explicit tune without canBuzz", false, in, profileOf(CN::SOUND_TUNE, CN::VIB_DEFAULT, CN::BLINK_OFF));
    expectTakesOver("default sound without canBuzz", false, in, CN::Profile{});

    in.canBuzz = true;
    expectTakesOver("Silent with the global buzzer on", false, in, profileOf(CN::SOUND_SILENT, CN::VIB_DEFAULT, CN::BLINK_OFF));
}

// ---- on-flash format ----

#define EXPECT_ENCODING(value, enumerator)                                                                                       \
    TEST_ASSERT_EQUAL_UINT8_MESSAGE((value), (enumerator), #enumerator " moved: saved profiles would be renumbered")

void test_store_enumeratorValuesAreTheOnFlashEncoding()
{
    EXPECT_ENCODING(8, CN::SLOT_COUNT);
    EXPECT_ENCODING(0, CN::SOUND_DEFAULT);
    EXPECT_ENCODING(1, CN::SOUND_SILENT);
    EXPECT_ENCODING(2, CN::SOUND_TUNE);
    EXPECT_ENCODING(3, CN::SOUND_FILE);
    EXPECT_ENCODING(4, CN::SOUND_KIND_COUNT);
    EXPECT_ENCODING(0, CN::VOLUME_DEFAULT);
    EXPECT_ENCODING(1, CN::VOLUME_QUIET);
    EXPECT_ENCODING(2, CN::VOLUME_LOW);
    EXPECT_ENCODING(3, CN::VOLUME_LOUD);
    EXPECT_ENCODING(4, CN::VOLUME_MAX);
    EXPECT_ENCODING(5, CN::VOLUME_COUNT);
    EXPECT_ENCODING(0, CN::REPEAT_DEFAULT);
    EXPECT_ENCODING(1, CN::REPEAT_ONCE);
    EXPECT_ENCODING(2, CN::REPEAT_5S);
    EXPECT_ENCODING(3, CN::REPEAT_10S);
    EXPECT_ENCODING(4, CN::REPEAT_30S);
    EXPECT_ENCODING(5, CN::REPEAT_60S);
    EXPECT_ENCODING(6, CN::REPEAT_COUNT);
    EXPECT_ENCODING(0, CN::VIB_DEFAULT);
    EXPECT_ENCODING(1, CN::VIB_OFF);
    EXPECT_ENCODING(2, CN::VIB_SHORT);
    EXPECT_ENCODING(3, CN::VIB_LONG);
    EXPECT_ENCODING(4, CN::VIB_DOUBLE);
    EXPECT_ENCODING(5, CN::VIB_TRIPLE);
    EXPECT_ENCODING(6, CN::VIB_HEARTBEAT);
    EXPECT_ENCODING(7, CN::VIB_LONG_SHORT);
    EXPECT_ENCODING(8, CN::VIB_RAPID);
    EXPECT_ENCODING(9, CN::VIB_PATTERN_COUNT);
    EXPECT_ENCODING(0, CN::STRENGTH_DEFAULT);
    EXPECT_ENCODING(1, CN::STRENGTH_LOW);
    EXPECT_ENCODING(2, CN::STRENGTH_MEDIUM);
    EXPECT_ENCODING(3, CN::STRENGTH_HIGH);
    EXPECT_ENCODING(4, CN::STRENGTH_COUNT);
    EXPECT_ENCODING(0, CN::BLINK_OFF);
    EXPECT_ENCODING(1, CN::BLINK_SINGLE);
    EXPECT_ENCODING(2, CN::BLINK_DOUBLE);
    EXPECT_ENCODING(3, CN::BLINK_TRIPLE);
    EXPECT_ENCODING(4, CN::BLINK_LONG);
    EXPECT_ENCODING(5, CN::BLINK_SLOW_PULSE);
    EXPECT_ENCODING(6, CN::BLINK_FAST_FLASH);
    EXPECT_ENCODING(7, CN::BLINK_PATTERN_COUNT);
    EXPECT_ENCODING(0, CN::AUDIO_BACKEND_I2S);
    EXPECT_ENCODING(1, CN::AUDIO_BACKEND_OFF);
    EXPECT_ENCODING(2, CN::AUDIO_BACKEND_COUNT);
}

// Golden bytes: magic "CNP1" little endian, version 1, 8 slots, backend, reserved 0, 8 x 39-byte slots, CRC-32
// over bytes 4..319 stored little endian. The CRCs were computed with Python's zlib.crc32, not with this code.
void test_store_layoutIsFrozen()
{
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(324, (uint32_t)CN::SERIALIZED_SIZE, "file size");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(39, (uint32_t)sizeof(CN::Profile), "slot size");

    uint8_t buf[STORE_BYTES + 16];
    memset(buf, 0xAB, sizeof(buf));
    CN::Store defaults;
    CN::setDefaults(defaults);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)STORE_BYTES, (uint32_t)CN::serialize(defaults, buf, sizeof(buf)));
    static const uint8_t defaultHead[8] = {0x43, 0x4E, 0x50, 0x31, 0x01, 0x08, 0x00, 0x00};
    static const uint8_t defaultCrc[4] = {0x31, 0x69, 0x60, 0x91};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(defaultHead, buf, 8);
    TEST_ASSERT_TRUE_MESSAGE(allBytesEqual(buf + SLOT_AT, CRC_AT - SLOT_AT, 0), "default slots are all zero");
    TEST_ASSERT_EQUAL_UINT8_ARRAY(defaultCrc, buf + CRC_AT, 4);
    TEST_ASSERT_EQUAL_HEX32(0x91606931u, crc32Ref(buf + 4, CRC_AT - 4));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0xAB, buf[STORE_BYTES], "serialize wrote past the end of the format");

    CN::Store custom;
    CN::setDefaults(custom);
    custom.audioBackend = CN::AUDIO_BACKEND_OFF;
    CN::Profile &slot3 = custom.slots[3];
    slot3.soundKind = 3;
    slot3.tune = 7;
    slot3.volume = 4;
    slot3.repeat = 5;
    slot3.vibPattern = 8;
    slot3.vibStrength = 3;
    slot3.blinkPattern = 6;
    strcpy(slot3.file, "a1.mp3");
    memset(buf, 0xAB, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)STORE_BYTES, (uint32_t)CN::serialize(custom, buf, sizeof(buf)));
    static const uint8_t customHead[8] = {0x43, 0x4E, 0x50, 0x31, 0x01, 0x08, 0x01, 0x00};
    static const uint8_t customSlot[14] = {0x03, 0x07, 0x04, 0x05, 0x08, 0x03, 0x06, 0x61, 0x31, 0x2E, 0x6D, 0x70, 0x33, 0x00};
    static const uint8_t customCrc[4] = {0x1B, 0x30, 0x42, 0x5E};
    const size_t slot3At = SLOT_AT + 3 * sizeof(CN::Profile);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(customHead, buf, 8);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(customSlot, buf + slot3At, sizeof(customSlot));
    TEST_ASSERT_TRUE_MESSAGE(allBytesEqual(buf + SLOT_AT, slot3At - SLOT_AT, 0), "slots 0..2 are untouched");
    TEST_ASSERT_TRUE_MESSAGE(allBytesEqual(buf + slot3At + sizeof(customSlot), CRC_AT - slot3At - sizeof(customSlot), 0),
                             "the rest of slot 3 and slots 4..7 are zero");
    TEST_ASSERT_EQUAL_UINT8_ARRAY(customCrc, buf + CRC_AT, 4);
    TEST_ASSERT_EQUAL_HEX32(0x5E42301Bu, crc32Ref(buf + 4, CRC_AT - 4));
}

void test_store_roundTripsEverySlotAndTheBackend()
{
    const CN::Store src = makeStore();
    TEST_ASSERT_FALSE_MESSAGE(profilesEqual(src.slots[0], src.slots[1]), "control: the slots must differ");

    uint8_t buf[STORE_BYTES];
    TEST_ASSERT_EQUAL_UINT32((uint32_t)STORE_BYTES, (uint32_t)CN::serialize(src, buf, sizeof(buf)));
    CN::Store dst;
    memset(&dst, 0xEE, sizeof(dst));
    TEST_ASSERT_TRUE(CN::deserialize(buf, sizeof(buf), dst));
    TEST_ASSERT_EQUAL_UINT8(CN::AUDIO_BACKEND_OFF, dst.audioBackend);
    for (uint8_t i = 0; i < CN::SLOT_COUNT; i++) {
        if (!profilesEqual(src.slots[i], dst.slots[i]))
            failf("slot %u did not round-trip", (unsigned)i);
    }
}

void test_store_rejectsWrongHeaderOrLength()
{
    uint8_t good[STORE_BYTES + 80] = {};
    CN::serialize(makeStore(), good, STORE_BYTES);
    CN::Store ok;
    TEST_ASSERT_TRUE_MESSAGE(CN::deserialize(good, STORE_BYTES, ok), "control: the untouched file loads");

    uint8_t bad[sizeof(good)];
    memcpy(bad, good, sizeof(bad));
    bad[0] ^= 0xFF;
    reseal(bad);
    expectRejected(bad, STORE_BYTES, "wrong magic");

    memcpy(bad, good, sizeof(bad));
    bad[4] = 2;
    reseal(bad);
    expectRejected(bad, STORE_BYTES, "version 2");

    memcpy(bad, good, sizeof(bad));
    bad[5] = 7;
    reseal(bad);
    expectRejected(bad, STORE_BYTES, "7 slots");

    memcpy(bad, good, sizeof(bad));
    bad[5] = 9;
    reseal(bad);
    expectRejected(bad, STORE_BYTES, "9 slots");

    expectRejected(good, STORE_BYTES - 1, "one byte short");
    expectRejected(good, STORE_BYTES + 1, "one byte long");
    expectRejected(good, 0, "empty");
    expectRejected(NULL, STORE_BYTES, "NULL buffer");
}

void test_store_rejectsEverySingleByteCorruption()
{
    uint8_t good[STORE_BYTES];
    CN::serialize(makeStore(), good, sizeof(good));
    for (size_t i = 0; i < STORE_BYTES; i++) {
        for (uint8_t flip : {0xFF, 0x01}) {
            uint8_t bad[STORE_BYTES];
            memcpy(bad, good, sizeof(bad));
            bad[i] ^= flip;
            char what[48];
            snprintf(what, sizeof(what), "byte %u xor 0x%02x", (unsigned)i, (unsigned)flip);
            expectRejected(bad, STORE_BYTES, what);
        }
    }
}

void test_store_sanitizesOutOfRangeValuesOnLoad()
{
    const CN::Store src = makeStore();
    uint8_t buf[STORE_BYTES];
    CN::serialize(src, buf, sizeof(buf));
    uint8_t *slot2 = buf + SLOT_AT + 2 * sizeof(CN::Profile);
    memset(slot2, 0xFF, 7);                    // all seven enum fields out of range
    memset(slot2 + 7, 'a', CN::FILE_NAME_LEN); // a file name with no NUL
    buf[6] = 7;                                // unknown audio backend
    reseal(buf);

    CN::Store out;
    TEST_ASSERT_TRUE_MESSAGE(CN::deserialize(buf, sizeof(buf), out), "a well-formed file with odd values still loads");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(CN::AUDIO_BACKEND_I2S, out.audioBackend, "an unknown backend falls back to I2S");
    const CN::Profile zero = {};
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(out.slots[2], zero), "slot 2 is cleaned back to the default profile");
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(out.slots[1], src.slots[1]), "slot 1 is untouched");
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(out.slots[3], src.slots[3]), "slot 3 is untouched");
}

void test_serialize_refusesShortBuffersAndWritesNothing()
{
    const CN::Store src = makeStore();
    uint8_t buf[STORE_BYTES];
    for (size_t cap : {(size_t)0, (size_t)1, (size_t)8, STORE_BYTES - 1}) {
        memset(buf, 0xCD, sizeof(buf));
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, (uint32_t)CN::serialize(src, buf, cap), "a short buffer is refused");
        TEST_ASSERT_TRUE_MESSAGE(allBytesEqual(buf, sizeof(buf), 0xCD), "a refused serialize must not write");
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, (uint32_t)CN::serialize(src, NULL, STORE_BYTES), "a NULL buffer is refused");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)STORE_BYTES, (uint32_t)CN::serialize(src, buf, STORE_BYTES),
                                     "exactly enough room is enough");
}

// ---- volume ----

void test_volumeGain_neverExceedsTheEncodableMaximum()
{
    const float bases[] = {0.2f, 1.0f, 3.9f, 10.0f, 1e9f};
    for (unsigned step = 0; step < 256; step++) {
        for (float base : bases) {
            const float g = CN::volumeGain((uint8_t)step, base);
            if (!(g >= 0.0f) || g > CN::MAX_GAIN || (uint32_t)(g * 64.0f) > 255u)
                failf("step %u at base gain %g gives %g, which ESP8266Audio cannot store", step, (double)base, (double)g);
        }
    }
}

void test_volumeGain_defaultIsTheGlobalGainUnchanged()
{
    for (float base : {0.2f, 1.0f, 3.9f})
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(base, CN::volumeGain(CN::VOLUME_DEFAULT, base), "Default must not touch the global gain");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1.0f, CN::volumeGain(CN::VOLUME_COUNT, 1.0f), "an unknown step behaves like Default");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1.0f, CN::volumeGain(255, 1.0f), "an unknown step behaves like Default");
}

void test_volumeGain_stepsGetLouderInTheMenuOrder()
{
    const float base = 0.2f; // the global gain of every board but the T-Deck Pro
    const float quiet = CN::volumeGain(CN::VOLUME_QUIET, base);
    const float low = CN::volumeGain(CN::VOLUME_LOW, base);
    const float normal = CN::volumeGain(CN::VOLUME_DEFAULT, base);
    const float loud = CN::volumeGain(CN::VOLUME_LOUD, base);
    const float max = CN::volumeGain(CN::VOLUME_MAX, base);
    TEST_ASSERT_TRUE_MESSAGE(quiet > 0.0f, "Quiet is quiet, not silent");
    TEST_ASSERT_TRUE_MESSAGE(quiet < low && low < normal && normal < loud && loud < max, "Quiet < Low < Default < Loud < Max");
}

void test_volumeGain_saturatesAtTheProDefaultGain()
{
    // The T-Deck Pro already runs at 3.9, so its two loud steps both land on the cap instead of wrapping to 0.
    const float base = 3.9f;
    TEST_ASSERT_TRUE_MESSAGE(CN::volumeGain(CN::VOLUME_LOUD, base) == CN::MAX_GAIN, "Loud is capped");
    TEST_ASSERT_TRUE_MESSAGE(CN::volumeGain(CN::VOLUME_MAX, base) == CN::MAX_GAIN, "Max is capped, not silent");
    TEST_ASSERT_TRUE_MESSAGE(CN::volumeGain(CN::VOLUME_LOW, base) < CN::volumeGain(CN::VOLUME_DEFAULT, base), "Low is quieter");
    TEST_ASSERT_TRUE_MESSAGE(CN::volumeGain(CN::VOLUME_QUIET, base) < CN::volumeGain(CN::VOLUME_LOW, base), "Quiet is quieter");
}

void test_volumeGain_degenerateBasesAreSilentOrCapped()
{
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, CN::volumeGain(CN::VOLUME_MAX, 0.0f), "zero base");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, CN::volumeGain(CN::VOLUME_MAX, -1.0f), "negative base");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, CN::volumeGain(CN::VOLUME_MAX, -INFINITY), "negative infinite base");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, CN::volumeGain(CN::VOLUME_MAX, NAN), "NaN base");
    TEST_ASSERT_TRUE_MESSAGE(CN::volumeGain(CN::VOLUME_MAX, INFINITY) == CN::MAX_GAIN, "infinite base is capped");
}

// ---- vibration and blink patterns, lookups ----

static void checkPatternShape(const char *kind, unsigned id, const CN::Pattern &pat, bool shouldBeEmpty)
{
    if ((pat.count == 0) != shouldBeEmpty)
        failf("%s %u should %s", kind, id, shouldBeEmpty ? "have no steps" : "have steps");
    if (pat.count > CN::MAX_STEPS)
        failf("%s %u has %u steps, more than the table holds", kind, id, (unsigned)pat.count);
    if (pat.count && pat.count % 2 == 0)
        failf("%s %u ends on an off step, so the output could stay off at the end", kind, id);
    unsigned total = 0;
    for (uint8_t i = 0; i < pat.count; i++) {
        if (pat.stepMs[i] == 0)
            failf("%s %u step %u has no length", kind, id, (unsigned)i);
        total += pat.stepMs[i];
    }
    if (total > CN::MAX_PATTERN_MS)
        failf("%s %u lasts %u ms, over the %u ms limit", kind, id, total, (unsigned)CN::MAX_PATTERN_MS);
}

void test_patterns_areWellFormed()
{
    for (unsigned id = 0; id < CN::VIB_PATTERN_COUNT; id++)
        checkPatternShape("vibration pattern", id, CN::vibPatternSteps((uint8_t)id), id <= CN::VIB_OFF);
    for (unsigned id = 0; id < CN::BLINK_PATTERN_COUNT; id++)
        checkPatternShape("blink pattern", id, CN::blinkPatternSteps((uint8_t)id), id == CN::BLINK_OFF);
}

void test_patterns_presetsAreDistinct()
{
    for (unsigned a = CN::VIB_SHORT; a < CN::VIB_PATTERN_COUNT; a++) {
        for (unsigned b = a + 1; b < CN::VIB_PATTERN_COUNT; b++) {
            if (samePattern(CN::vibPatternSteps((uint8_t)a), CN::vibPatternSteps((uint8_t)b)))
                failf("vibration patterns %u and %u are the same, so the menu offers a choice that is not one", a, b);
        }
    }
    for (unsigned a = CN::BLINK_SINGLE; a < CN::BLINK_PATTERN_COUNT; a++) {
        for (unsigned b = a + 1; b < CN::BLINK_PATTERN_COUNT; b++) {
            if (samePattern(CN::blinkPatternSteps((uint8_t)a), CN::blinkPatternSteps((uint8_t)b)))
                failf("blink patterns %u and %u are the same", a, b);
        }
    }
}

void test_patterns_unknownIdsAreEmpty()
{
    for (unsigned id : {(unsigned)CN::VIB_PATTERN_COUNT, 200u, 255u})
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, CN::vibPatternSteps((uint8_t)id).count,
                                        "an unknown vibration id must not read past the table");
    for (unsigned id : {(unsigned)CN::BLINK_PATTERN_COUNT, 200u, 255u})
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, CN::blinkPatternSteps((uint8_t)id).count,
                                        "an unknown blink id must not read past the table");
}

void test_tables_repeatAndStrengthLookupsAreOrderedAndBounded()
{
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, CN::repeatWindowMs(CN::REPEAT_DEFAULT), "Default keeps the global nag window");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, CN::repeatWindowMs(CN::REPEAT_ONCE), "Once is a window that closes at once");
    TEST_ASSERT_EQUAL_UINT32(5000, CN::repeatWindowMs(CN::REPEAT_5S));
    TEST_ASSERT_EQUAL_UINT32(10000, CN::repeatWindowMs(CN::REPEAT_10S));
    TEST_ASSERT_EQUAL_UINT32(30000, CN::repeatWindowMs(CN::REPEAT_30S));
    TEST_ASSERT_EQUAL_UINT32(60000, CN::repeatWindowMs(CN::REPEAT_60S));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, CN::repeatWindowMs(CN::REPEAT_COUNT), "an unknown step keeps the global window");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, CN::repeatWindowMs(255), "an unknown step keeps the global window");

    const unsigned low = CN::vibStrengthPercent(CN::STRENGTH_LOW);
    const unsigned medium = CN::vibStrengthPercent(CN::STRENGTH_MEDIUM);
    const unsigned high = CN::vibStrengthPercent(CN::STRENGTH_HIGH);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, CN::vibStrengthPercent(CN::STRENGTH_DEFAULT), "Default is the stock full-strength output");
    TEST_ASSERT_TRUE_MESSAGE(low > 0 && low < medium && medium < high && high <= 100,
                             "Low < Medium < High, within 1..100 percent");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, CN::vibStrengthPercent(CN::STRENGTH_COUNT), "an unknown step is the stock output");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, CN::vibStrengthPercent(255), "an unknown step is the stock output");
}

// ---- tunes and names ----

void test_tunes_everyRtttlStringIsPlayableAndBounded()
{
    for (uint8_t i = 0; i < CN::TUNE_COUNT; i++) {
        const CN::Tune &t = CN::tune(i);
        TEST_ASSERT_NOT_NULL(t.name);
        TEST_ASSERT_NOT_NULL(t.rtttl);
        uint32_t ms = 0;
        const char *why = rtttlProblem(t.rtttl, ms);
        if (why)
            failf("tune %u (%s): %s", (unsigned)i, t.name, why);
        if (ms < 100 || ms > 10000)
            failf("tune %u (%s) plays for %u ms, outside 100..10000", (unsigned)i, t.name, (unsigned)ms);
    }
}

void test_tunes_areDistinctAndUnknownIndexFallsBackToTheFirst()
{
    for (uint8_t i = 0; i < CN::TUNE_COUNT; i++) {
        for (uint8_t j = 0; j < i; j++) {
            if (strcmp(CN::tune(i).rtttl, CN::tune(j).rtttl) == 0)
                failf("tunes %u and %u play the same melody", (unsigned)j, (unsigned)i);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(&CN::tune(CN::TUNE_COUNT) == &CN::tune(0),
                             "an index one past the table falls back to the first tune");
    TEST_ASSERT_TRUE_MESSAGE(&CN::tune(255) == &CN::tune(0), "a wild index falls back to the first tune");
}

void test_names_areShortUniqueAndUnknownValuesGetAPlaceholder()
{
    struct Domain {
        const char *what;
        const char *(*name)(uint8_t);
        uint8_t count;
        bool fallsBackToFirst; // tunes reuse tune 0, everything else shows "?"
    };
    static const Domain domains[] = {
        {"sound kind", CN::soundKindName, CN::SOUND_KIND_COUNT, false},
        {"volume", CN::volumeName, CN::VOLUME_COUNT, false},
        {"repeat", CN::repeatName, CN::REPEAT_COUNT, false},
        {"vibration pattern", CN::vibPatternName, CN::VIB_PATTERN_COUNT, false},
        {"vibration strength", CN::vibStrengthName, CN::STRENGTH_COUNT, false},
        {"blink pattern", CN::blinkPatternName, CN::BLINK_PATTERN_COUNT, false},
        {"audio backend", CN::audioBackendName, CN::AUDIO_BACKEND_COUNT, false},
        {"tune", CN::tuneName, CN::TUNE_COUNT, true},
    };
    for (const Domain &d : domains) {
        for (uint8_t i = 0; i < d.count; i++) {
            const char *n = d.name(i);
            if (!n || !*n || strcmp(n, "?") == 0)
                failf("%s %u has no real name", d.what, (unsigned)i);
            if (strlen(n) > 15)
                failf("%s %u: '%s' is too long for a menu row", d.what, (unsigned)i, n);
            for (uint8_t j = 0; j < i; j++) {
                if (strcmp(n, d.name(j)) == 0)
                    failf("%s %u and %u are both called '%s'", d.what, (unsigned)j, (unsigned)i, n);
            }
        }
        const char *expected = d.fallsBackToFirst ? d.name(0) : "?";
        TEST_ASSERT_EQUAL_STRING_MESSAGE(expected, d.name(d.count), d.what);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(expected, d.name(255), d.what);
    }
}

// ---- file names and sanitize ----

void test_fileName_acceptsPlainWavAndMp3()
{
    char longest[CN::FILE_NAME_LEN];
    memset(longest, 'a', 27);
    strcpy(longest + 27, ".wav"); // 31 characters: the longest that fits with its NUL

    const char *names[] = {"a.wav", "a.mp3", "ding.WAV", "Ding.Mp3", "my sound.wav", "sensor-alert_1.wav", "a.b.wav", longest};
    for (const char *name : names) {
        if (!CN::isValidAudioFileName(name))
            failf("'%s' should be accepted", name);
    }
}

void test_fileName_rejectsTraversalSeparatorsWildcardsAndControlCharacters()
{
    const char *names[] = {"../a.wav", "..a.wav",   "a..wav",    "a/b.wav",   "/a.wav",     "a\\b.wav", "C:a.wav",
                           "a*.wav",   "a?.wav",    "a\"b.wav",  "a<b.wav",   "a>b.wav",    "a|b.wav",  "a\tb.wav",
                           "a\nb.wav", "a\x01.wav", "a\x1F.wav", "a\x7F.wav", ".hidden.wav"};
    for (const char *name : names) {
        if (CN::isValidAudioFileName(name))
            failf("'%s' must be rejected: it could leave /Audio or confuse the file system", name);
    }
}

void test_fileName_rejectsOtherExtensionsAndBadLengths()
{
    const char *names[] = {"",      "a",    "wav",   ".wav",  "a.wa",   "a.wavx", "a.wav.txt", "a.txt",
                           "a.mp4", "a.mp", "a.m3u", "a.ogg", "a.flac", "a.WAV ", "a.wav/"};
    for (const char *name : names) {
        if (CN::isValidAudioFileName(name))
            failf("'%s' is not a .wav or .mp3 file name", name);
    }
    TEST_ASSERT_FALSE_MESSAGE(CN::isValidAudioFileName(NULL), "NULL");

    char tooLong[CN::FILE_NAME_LEN + 1];
    memset(tooLong, 'a', 28);
    strcpy(tooLong + 28, ".wav"); // 32 characters, one more than fits
    TEST_ASSERT_FALSE_MESSAGE(CN::isValidAudioFileName(tooLong), "32 characters do not fit with the NUL");

    char unterminated[CN::FILE_NAME_LEN];
    memset(unterminated, 'a', sizeof(unterminated));
    TEST_ASSERT_FALSE_MESSAGE(CN::isValidAudioFileName(unterminated), "a name with no NUL must be refused without reading on");
}

void test_audioPath_staysUnderTheAudioDirectory()
{
    char out[64];
    memset(out, '#', sizeof(out));
    TEST_ASSERT_TRUE(CN::audioPath("a.wav", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/Audio/a.wav", out);

    // "/Audio/a.wav" is 12 characters, so it needs 13 bytes with the NUL.
    char tight[13];
    TEST_ASSERT_TRUE_MESSAGE(CN::audioPath("a.wav", tight, sizeof(tight)), "exactly enough room");
    TEST_ASSERT_EQUAL_STRING("/Audio/a.wav", tight);
    char tooSmall[12];
    memset(tooSmall, '#', sizeof(tooSmall));
    TEST_ASSERT_FALSE_MESSAGE(CN::audioPath("a.wav", tooSmall, sizeof(tooSmall)), "a truncated path must be refused");

    memset(out, '#', sizeof(out));
    TEST_ASSERT_FALSE_MESSAGE(CN::audioPath("../a.wav", out, sizeof(out)), "traversal must not produce a path");
    TEST_ASSERT_EQUAL_CHAR_MESSAGE('#', out[0], "a refused name must leave the buffer alone");
    TEST_ASSERT_FALSE(CN::audioPath("a.wav", NULL, sizeof(out)));
    TEST_ASSERT_FALSE(CN::audioPath("a.wav", out, 0));
}

void test_sanitize_clampsEveryFieldAtItsExactBoundary()
{
    struct Field {
        const char *name;
        uint8_t CN::Profile::*member;
        uint8_t lastValid;
        uint8_t firstInvalid;
        uint8_t clampedTo;
    };
    static const Field fields[] = {
        {"soundKind", &CN::Profile::soundKind, CN::SOUND_FILE, CN::SOUND_KIND_COUNT, CN::SOUND_DEFAULT},
        {"tune", &CN::Profile::tune, CN::TUNE_COUNT - 1, CN::TUNE_COUNT, 0},
        {"volume", &CN::Profile::volume, CN::VOLUME_MAX, CN::VOLUME_COUNT, CN::VOLUME_DEFAULT},
        {"repeat", &CN::Profile::repeat, CN::REPEAT_60S, CN::REPEAT_COUNT, CN::REPEAT_DEFAULT},
        {"vibPattern", &CN::Profile::vibPattern, CN::VIB_RAPID, CN::VIB_PATTERN_COUNT, CN::VIB_DEFAULT},
        {"vibStrength", &CN::Profile::vibStrength, CN::STRENGTH_HIGH, CN::STRENGTH_COUNT, CN::STRENGTH_DEFAULT},
        {"blinkPattern", &CN::Profile::blinkPattern, CN::BLINK_FAST_FLASH, CN::BLINK_PATTERN_COUNT, CN::BLINK_OFF},
    };
    for (const Field &f : fields) {
        CN::Profile p = {};
        strcpy(p.file, "a.wav"); // lets SOUND_FILE survive as a valid choice
        p.*(f.member) = f.lastValid;
        CN::sanitize(p);
        if (p.*(f.member) != f.lastValid)
            failf("%s: the last valid value %u was changed", f.name, (unsigned)f.lastValid);
        p.*(f.member) = f.firstInvalid;
        CN::sanitize(p);
        if (p.*(f.member) != f.clampedTo)
            failf("%s: the first invalid value %u became %u, not %u", f.name, (unsigned)f.firstInvalid, (unsigned)(p.*(f.member)),
                  (unsigned)f.clampedTo);
    }

    CN::Profile wild;
    memset(&wild, 0xFF, sizeof(wild));
    CN::sanitize(wild);
    const CN::Profile zero = {};
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(wild, zero), "a profile of 0xFF bytes is cleaned back to the default");
}

void test_sanitize_cleansTheFileName()
{
    CN::Profile p = {};
    strcpy(p.file, "a.wav");
    memset(p.file + 6, 'x', CN::FILE_NAME_LEN - 6); // leftovers after the NUL
    CN::sanitize(p);
    TEST_ASSERT_EQUAL_STRING("a.wav", p.file);
    TEST_ASSERT_TRUE_MESSAGE(allBytesEqual((const uint8_t *)p.file + 6, CN::FILE_NAME_LEN - 6, 0),
                             "bytes after the NUL are zeroed");

    p = {};
    p.soundKind = CN::SOUND_FILE;
    strcpy(p.file, "../a.wav");
    CN::sanitize(p);
    TEST_ASSERT_TRUE_MESSAGE(allBytesEqual((const uint8_t *)p.file, CN::FILE_NAME_LEN, 0), "an invalid name is cleared entirely");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(CN::SOUND_DEFAULT, p.soundKind, "a file sound without a usable file falls back to Default");

    p = {};
    p.soundKind = CN::SOUND_TUNE;
    strcpy(p.file, "notaudio.txt");
    CN::sanitize(p);
    TEST_ASSERT_TRUE_MESSAGE(allBytesEqual((const uint8_t *)p.file, CN::FILE_NAME_LEN, 0),
                             "an invalid name is cleared for any sound kind");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(CN::SOUND_TUNE, p.soundKind, "and only a file sound is reset by it");

    p = {};
    p.soundKind = CN::SOUND_FILE;
    CN::sanitize(p);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(CN::SOUND_DEFAULT, p.soundKind, "a file sound with no name falls back to Default");

    p = {};
    p.soundKind = CN::SOUND_FILE;
    strcpy(p.file, "a.mp3");
    CN::sanitize(p);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(CN::SOUND_FILE, p.soundKind, "a valid file sound is kept");

    memset(p.file, 'a', CN::FILE_NAME_LEN); // no NUL anywhere
    CN::sanitize(p);
    TEST_ASSERT_TRUE_MESSAGE(allBytesEqual((const uint8_t *)p.file, CN::FILE_NAME_LEN, 0), "an unterminated name is cleared");

    p = {};
    memset(p.file, 'a', 27);
    strcpy(p.file + 27, ".wav");
    p.file[CN::FILE_NAME_LEN - 1] = 'Z'; // the 32nd byte is not part of the name
    CN::sanitize(p);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, (uint8_t)p.file[CN::FILE_NAME_LEN - 1], "the last byte is forced to NUL");
    TEST_ASSERT_TRUE_MESSAGE(CN::isValidAudioFileName(p.file), "and the 31-character name survives");
}

void test_isDefault_isTrueOnlyForAnAllZeroProfile()
{
    const CN::Profile zero = {};
    TEST_ASSERT_TRUE(CN::isDefault(zero));
    uint8_t CN::Profile::*const members[] = {&CN::Profile::soundKind,   &CN::Profile::tune,       &CN::Profile::volume,
                                             &CN::Profile::repeat,      &CN::Profile::vibPattern, &CN::Profile::vibStrength,
                                             &CN::Profile::blinkPattern};
    unsigned n = 0;
    for (auto member : members) {
        CN::Profile p = {};
        p.*member = 1;
        if (CN::isDefault(p))
            failf("a profile with field %u set must not count as default", n);
        n++;
    }

    CN::Profile remembered = {};
    strcpy(remembered.file, "a.wav");
    TEST_ASSERT_TRUE_MESSAGE(CN::isDefault(remembered), "a remembered file name alone does not change how the channel sounds");
}

void test_slotForChannel_mapsIndexZeroToThePrimaryChannel()
{
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, CN::slotForChannel(0, 0), "primary is channel 0");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(3, CN::slotForChannel(0, 3), "index 0 on a received packet means the primary channel");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(2, CN::slotForChannel(2, 3), "a non-zero index is its own slot");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(7, CN::slotForChannel(7, 0), "the last slot");
}

// ---- PatternPlayer ----

static const CN::Pattern ON_OFF_ON = {3, {100, 50, 100}};

void test_patternPlayer_walksTheStepsThenWaitsAndRepeats()
{
    CN::PatternPlayer p;
    p.start(ON_OFF_ON, 1000);
    TEST_ASSERT_TRUE_MESSAGE(p.active() && p.outputOn(), "a pattern starts with its on step at once");
    TEST_ASSERT_EQUAL_UINT32(100, p.msUntilNextStep(1000));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, p.msUntilNextStep(1100), "a due step reports zero");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, p.msUntilNextStep(1150), "an overdue step reports zero, not a wrapped-around huge wait");

    TEST_ASSERT_FALSE_MESSAGE(p.update(1099, true), "one millisecond before the first boundary");
    TEST_ASSERT_TRUE_MESSAGE(p.update(1100, true), "the first step ends exactly at 1100");
    TEST_ASSERT_FALSE(p.outputOn());
    TEST_ASSERT_FALSE(p.update(1149, true));
    TEST_ASSERT_TRUE(p.update(1150, true));
    TEST_ASSERT_TRUE(p.outputOn());
    TEST_ASSERT_FALSE(p.update(1249, true));
    TEST_ASSERT_TRUE_MESSAGE(p.update(1250, true), "the last step ends and the output goes off");
    TEST_ASSERT_FALSE(p.outputOn());
    TEST_ASSERT_TRUE_MESSAGE(p.active(), "it now waits out the gap before repeating");
    TEST_ASSERT_EQUAL_UINT32(1000, p.msUntilNextStep(1250));
    TEST_ASSERT_EQUAL_UINT32(999, p.msUntilNextStep(1251));

    TEST_ASSERT_FALSE(p.update(2249, true));
    TEST_ASSERT_TRUE_MESSAGE(p.update(2250, true), "the repeat starts 1000 ms after the last step");
    TEST_ASSERT_TRUE(p.outputOn());
    TEST_ASSERT_EQUAL_UINT32(100, p.msUntilNextStep(2250));
}

void test_patternPlayer_aClosedWindowStillFinishesTheRunInProgress()
{
    CN::PatternPlayer p;
    p.start(ON_OFF_ON, 1000);
    TEST_ASSERT_TRUE(p.update(1100, false));
    TEST_ASSERT_TRUE_MESSAGE(p.active(), "closing the repeat window must not cut a run short");
    TEST_ASSERT_TRUE(p.update(1150, false));
    TEST_ASSERT_TRUE(p.outputOn());
    TEST_ASSERT_TRUE_MESSAGE(p.update(1250, false), "the last step still ends normally");
    TEST_ASSERT_FALSE(p.outputOn());
    TEST_ASSERT_FALSE_MESSAGE(p.active(), "and nothing is left waiting to repeat");
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, p.msUntilNextStep(1250));
    TEST_ASSERT_FALSE(p.update(5000, true));
    TEST_ASSERT_FALSE_MESSAGE(p.active(), "a finished pattern does not come back by itself");

    // One call that spans every boundary behaves the same.
    p.start(ON_OFF_ON, 1000);
    TEST_ASSERT_TRUE(p.update(1250, false));
    TEST_ASSERT_FALSE(p.active());
}

void test_patternPlayer_closingTheWindowDuringTheGapEndsIt()
{
    CN::PatternPlayer p;
    p.start(ON_OFF_ON, 1000);
    TEST_ASSERT_TRUE(p.update(1250, true));
    TEST_ASSERT_TRUE(p.active());
    TEST_ASSERT_FALSE_MESSAGE(p.update(1300, false), "the output was already off");
    TEST_ASSERT_FALSE_MESSAGE(p.active(), "the pending repeat is cancelled");
    TEST_ASSERT_FALSE(p.update(2300, true));
    TEST_ASSERT_FALSE_MESSAGE(p.active(), "and it must not restart afterwards");
}

void test_patternPlayer_catchesUpAfterALongStall()
{
    const CN::Pattern pat = {3, {100, 100, 100}};
    CN::PatternPlayer p;
    p.start(pat, 0);
    p.update(10000, true); // cycles begin every 1300 ms; the last one before 10000 began at 9100
    TEST_ASSERT_TRUE(p.active());
    TEST_ASSERT_FALSE_MESSAGE(p.outputOn(), "it lands in the gap that follows the cycle begun at 9100");
    TEST_ASSERT_EQUAL_UINT32(400, p.msUntilNextStep(10000));
}

void test_patternPlayer_survivesTheMillisWrap()
{
    const CN::Pattern pat = {1, {100}};
    const uint32_t start = 0xFFFFFFC0u; // 100 ms later the clock reads 0x24
    CN::PatternPlayer p;
    p.start(pat, start);
    TEST_ASSERT_EQUAL_UINT32(100, p.msUntilNextStep(start));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(52, p.msUntilNextStep(0xFFFFFFF0u), "the wait is counted across the wrap");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, p.msUntilNextStep(0x30), "a step overdue across the wrap reports zero");
    TEST_ASSERT_FALSE_MESSAGE(p.update(0xFFFFFFF0u, true), "before the wrap the step is still running");
    TEST_ASSERT_TRUE(p.outputOn());
    TEST_ASSERT_FALSE_MESSAGE(p.update(0x23, true), "one millisecond before the end, after the wrap");
    TEST_ASSERT_TRUE(p.outputOn());
    TEST_ASSERT_TRUE_MESSAGE(p.update(0x24, true), "the step ends at 0x24");
    TEST_ASSERT_FALSE(p.outputOn());
    TEST_ASSERT_EQUAL_UINT32(1000, p.msUntilNextStep(0x24));
    TEST_ASSERT_FALSE(p.update(0x24 + 999, true));
    TEST_ASSERT_TRUE_MESSAGE(p.update(0x24 + 1000, true), "the repeat gap is measured across the wrap too");
    TEST_ASSERT_TRUE(p.outputOn());
}

void test_patternPlayer_stopSilencesAtAnyPoint()
{
    CN::PatternPlayer p;
    p.start(ON_OFF_ON, 0);
    p.stop();
    TEST_ASSERT_FALSE(p.active() || p.outputOn());
    TEST_ASSERT_FALSE(p.update(500, true));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, p.msUntilNextStep(500));

    p.start(ON_OFF_ON, 0);
    p.update(250, true); // now waiting out the gap
    TEST_ASSERT_TRUE(p.active());
    p.stop();
    TEST_ASSERT_FALSE_MESSAGE(p.active(), "stop() also cancels a pending repeat");
    TEST_ASSERT_FALSE(p.update(5000, true));
    TEST_ASSERT_FALSE(p.outputOn());
}

void test_patternPlayer_startRestartsFromTheFirstStep()
{
    CN::PatternPlayer p;
    p.start(ON_OFF_ON, 0);
    p.update(100, true); // inside the off step
    TEST_ASSERT_FALSE(p.outputOn());
    p.start(ON_OFF_ON, 500);
    TEST_ASSERT_TRUE_MESSAGE(p.outputOn(), "a new start begins with an on step");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(100, p.msUntilNextStep(500), "and with the length of the first step");
}

void test_patternPlayer_emptyPatternNeverActivates()
{
    const CN::Pattern none = {};
    CN::PatternPlayer p;
    p.start(none, 0);
    TEST_ASSERT_FALSE(p.active());
    TEST_ASSERT_FALSE(p.outputOn());
    TEST_ASSERT_FALSE(p.update(5000, true));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, p.msUntilNextStep(0));

    CN::PatternPlayer fresh; // never started
    TEST_ASSERT_FALSE(fresh.active() || fresh.outputOn());
}

void test_patternPlayer_clampsZeroLengthStepsAndOversizedCounts()
{
    const CN::Pattern zeros = {2, {0, 0}};
    CN::PatternPlayer p;
    p.start(zeros, 0);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, p.msUntilNextStep(0), "a zero-length step is stretched to 1 ms");
    TEST_ASSERT_FALSE_MESSAGE(p.update(0, true), "so it cannot be skipped in the same instant");
    TEST_ASSERT_TRUE(p.outputOn());
    TEST_ASSERT_TRUE(p.update(1, true));
    TEST_ASSERT_FALSE(p.outputOn());

    CN::Pattern big = {};
    big.count = 200;
    for (uint8_t i = 0; i < CN::MAX_STEPS; i++)
        big.stepMs[i] = 10;
    p.start(big, 0);
    p.update(79, true); // seven boundaries have passed, so the eighth and last step is running
    TEST_ASSERT_TRUE(p.active());
    TEST_ASSERT_FALSE(p.outputOn());
    TEST_ASSERT_EQUAL_UINT32(1, p.msUntilNextStep(79));
    p.update(80, true);
    TEST_ASSERT_FALSE(p.outputOn());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1000, p.msUntilNextStep(80),
                                     "a count above the table size is cut to MAX_STEPS, not read past");
}

// ---- runtime store and its file ----

void test_store_unknownSlotsReadAsDefaultAndIgnoreWrites()
{
    const CN::Profile zero = {};
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(CN::SLOT_COUNT), zero), "slot 8 does not exist");
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(255), zero), "slot 255 does not exist");

    CN::set(CN::SLOT_COUNT, distinctProfile(5));
    CN::set(255, distinctProfile(5));
    for (uint8_t i = 0; i < CN::SLOT_COUNT; i++) {
        if (!profilesEqual(CN::get(i), zero))
            failf("a write to an unknown slot landed in slot %u", (unsigned)i);
    }
    TEST_ASSERT_TRUE_MESSAGE(CN::saveIfDirty(), "nothing changed, so there is nothing to save");
    TEST_ASSERT_FALSE_MESSAGE(FSCom.exists(CN::PREFS_PATH), "and no file is created for it");

    // Slots 0 and 7 are where a wrapped or masked index (8 -> 0, 255 -> 7) would show up, so they must not be empty.
    CN::set(0, distinctProfile(1));
    CN::set(CN::SLOT_COUNT - 1, distinctProfile(2));
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(CN::SLOT_COUNT), zero), "slot 8 must not read slot 0");
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(255), zero), "slot 255 must not read slot 7");
    CN::set(CN::SLOT_COUNT, distinctProfile(3));
    CN::set(255, distinctProfile(3));
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(0), distinctProfile(1)), "a write to slot 8 must not change slot 0");
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(CN::SLOT_COUNT - 1), distinctProfile(2)),
                             "a write to slot 255 must not change slot 7");
}

void test_store_setSanitizesWhatItKeeps()
{
    CN::Profile wild;
    memset(&wild, 0xFF, sizeof(wild));
    CN::set(2, wild);
    const CN::Profile zero = {};
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(2), zero), "an out-of-range profile is kept cleaned, not as given");

    CN::setAudioBackend(99);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(CN::AUDIO_BACKEND_I2S, CN::audioBackend(), "an unknown backend means the stock I2S path");
    CN::setAudioBackend(CN::AUDIO_BACKEND_OFF);
    TEST_ASSERT_EQUAL_UINT8(CN::AUDIO_BACKEND_OFF, CN::audioBackend());
}

void test_store_missingFileLoadsDefaults()
{
    TEST_ASSERT_FALSE_MESSAGE(FSCom.exists(CN::PREFS_PATH), "setUp() removes the file");
    CN::set(3, distinctProfile(3)); // something to be replaced by the load
    TEST_ASSERT_FALSE_MESSAGE(CN::load(), "no file means nothing was loaded");
    const CN::Profile zero = {};
    for (uint8_t i = 0; i < CN::SLOT_COUNT; i++) {
        if (!profilesEqual(CN::get(i), zero))
            failf("slot %u is not the default after loading with no file", (unsigned)i);
    }
    TEST_ASSERT_EQUAL_UINT8(CN::AUDIO_BACKEND_I2S, CN::audioBackend());
}

void test_store_unchangedSettingsNeverTouchFlash()
{
    TEST_ASSERT_TRUE(CN::saveIfDirty());
    TEST_ASSERT_FALSE_MESSAGE(FSCom.exists(CN::PREFS_PATH), "a clean store never writes");

    CN::set(1, distinctProfile(1));
    if (!CN::saveIfDirty() || !FSCom.exists(CN::PREFS_PATH))
        TEST_IGNORE_MESSAGE("Filesystem not available in this test environment");

    FSCom.remove(CN::PREFS_PATH);
    CN::set(1, distinctProfile(1));             // the same value again
    CN::setAudioBackend(CN::AUDIO_BACKEND_I2S); // the value already held
    TEST_ASSERT_TRUE(CN::saveIfDirty());
    TEST_ASSERT_FALSE_MESSAGE(FSCom.exists(CN::PREFS_PATH), "re-saving values already held must not wear the flash");

    CN::set(1, distinctProfile(2));
    TEST_ASSERT_TRUE(CN::saveIfDirty());
    TEST_ASSERT_TRUE_MESSAGE(FSCom.exists(CN::PREFS_PATH), "a real change is written");
}

void test_store_damagedFilesLoadAsDefaults()
{
    const CN::Store good = makeStore();
    uint8_t bytes[CN::SERIALIZED_SIZE];
    TEST_ASSERT_EQUAL_UINT32(STORE_BYTES, (uint32_t)CN::serialize(good, bytes, sizeof(bytes)));

    std::vector<uint8_t> flipped(bytes, bytes + STORE_BYTES);
    flipped[SLOT_AT + sizeof(CN::Profile) * 2 + 3] ^= 0x01; // one bit inside slot 2
    std::vector<uint8_t> truncated(bytes, bytes + STORE_BYTES - 1);
    std::vector<uint8_t> oversized(bytes, bytes + STORE_BYTES);
    oversized.push_back(0);

    struct Case {
        const char *what;
        const std::vector<uint8_t> *data;
    };
    const Case cases[] = {{"a flipped bit", &flipped}, {"a truncated file", &truncated}, {"an oversized file", &oversized}};
    const CN::Profile zero = {};
    for (const Case &c : cases) {
        writeFile(CN::PREFS_PATH, c.data->data(), c.data->size());
        CN::resetForTest();
        if (CN::load())
            failf("%s was accepted", c.what);
        for (uint8_t i = 0; i < CN::SLOT_COUNT; i++) {
            if (!profilesEqual(CN::get(i), zero))
                failf("%s left slot %u set", c.what, (unsigned)i);
        }
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(CN::AUDIO_BACKEND_I2S, CN::audioBackend(), c.what);
    }
}

void test_preview_takeWhenEmptyReturnsFalseAndLeavesTheOutputAlone()
{
    CN::Profile out = distinctProfile(4);
    TEST_ASSERT_FALSE_MESSAGE(CN::takePreview(out), "nothing was posted");
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(out, distinctProfile(4)), "an empty take must not write to the caller");
}

void test_preview_postThenTakeDeliversOnceAndNeverTouchesTheStore()
{
    const CN::Profile zero = {};
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(3), zero), "loads the store first, as the module does at boot");
    CN::postPreview(distinctProfile(3));
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(3), zero), "a preview is not the saved profile");
    TEST_ASSERT_TRUE_MESSAGE(CN::saveIfDirty(), "nothing to save");
    TEST_ASSERT_FALSE_MESSAGE(FSCom.exists(CN::PREFS_PATH), "a preview is never written to flash");

    CN::Profile out = {};
    TEST_ASSERT_TRUE_MESSAGE(CN::takePreview(out), "a posted preview is delivered");
    TEST_ASSERT_TRUE(profilesEqual(out, distinctProfile(3)));

    CN::Profile again = distinctProfile(5);
    TEST_ASSERT_FALSE_MESSAGE(CN::takePreview(again), "and delivered only once");
    TEST_ASSERT_TRUE(profilesEqual(again, distinctProfile(5)));
}

void test_preview_lastPostWins()
{
    CN::postPreview(distinctProfile(1));
    CN::postPreview(distinctProfile(2));
    CN::Profile out = {};
    TEST_ASSERT_TRUE(CN::takePreview(out));
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(out, distinctProfile(2)), "two taps on Test play the latest settings");
    TEST_ASSERT_FALSE_MESSAGE(CN::takePreview(out), "and only one preview is waiting");
}

void test_preview_postSanitizesWhatItKeeps()
{
    CN::Profile wild;
    memset(&wild, 0xFF, sizeof(wild));
    CN::postPreview(wild);

    CN::Profile out;
    memset(&out, 0x55, sizeof(out));
    TEST_ASSERT_TRUE(CN::takePreview(out));
    const CN::Profile zero = {};
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(out, zero), "an out-of-range preview is cleaned like a stored profile");
}

static void editSlotTwoMidSave()
{
    CN::set(2, distinctProfile(2));
}

void test_store_anEditDuringASaveStaysDirty()
{
    CN::set(1, distinctProfile(1));
    CN::midSaveHookForTest = editSlotTwoMidSave;
    if (!CN::saveIfDirty() || !FSCom.exists(CN::PREFS_PATH))
        TEST_IGNORE_MESSAGE("Filesystem not available in this test environment");
    CN::midSaveHookForTest = nullptr;

    const CN::Profile zero = {};
    std::vector<uint8_t> bytes;
    CN::Store onFlash;
    TEST_ASSERT_TRUE(readFile(CN::PREFS_PATH, bytes));
    TEST_ASSERT_TRUE(CN::deserialize(bytes.data(), bytes.size(), onFlash));
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(onFlash.slots[1], distinctProfile(1)), "the edit that was saved");
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(onFlash.slots[2], zero), "the edit made while writing is not in this file");

    FSCom.remove(CN::PREFS_PATH);
    TEST_ASSERT_TRUE(CN::saveIfDirty());
    TEST_ASSERT_TRUE_MESSAGE(FSCom.exists(CN::PREFS_PATH), "the edit made while writing still has to be saved");
    TEST_ASSERT_TRUE(readFile(CN::PREFS_PATH, bytes));
    TEST_ASSERT_TRUE(CN::deserialize(bytes.data(), bytes.size(), onFlash));
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(onFlash.slots[2], distinctProfile(2)), "and it lands in the next file");

    FSCom.remove(CN::PREFS_PATH);
    TEST_ASSERT_TRUE(CN::saveIfDirty());
    TEST_ASSERT_FALSE_MESSAGE(FSCom.exists(CN::PREFS_PATH), "after that the store is clean again");
}

void test_store_replacesAnExistingProfile()
{
    CN::set(2, distinctProfile(1));
    if (!CN::saveIfDirty() || !FSCom.exists(CN::PREFS_PATH))
        TEST_IGNORE_MESSAGE("Filesystem not available in this test environment");

    CN::set(2, distinctProfile(2));
    TEST_ASSERT_TRUE_MESSAGE(CN::saveIfDirty(), "an existing file can be replaced");
    CN::resetForTest();
    TEST_ASSERT_TRUE(CN::load());
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(2), distinctProfile(2)), "the replacement survives reload");
}

// Last on purpose: it leaves channel_notify.dat behind, which is the write the manifest declares.
void test_store_persistsAcrossReload()
{
    CN::set(2, distinctProfile(2));
    CN::setAudioBackend(CN::AUDIO_BACKEND_OFF);
    if (!CN::saveIfDirty() || !FSCom.exists(CN::PREFS_PATH))
        TEST_IGNORE_MESSAGE("Filesystem not available in this test environment");

    CN::resetForTest(); // forget everything held in RAM, as a reboot does
    TEST_ASSERT_TRUE_MESSAGE(CN::load(), "the saved file loads");
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(2), distinctProfile(2)), "slot 2 survives");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(CN::AUDIO_BACKEND_OFF, CN::audioBackend(), "the backend survives");
    const CN::Profile zero = {};
    TEST_ASSERT_TRUE_MESSAGE(profilesEqual(CN::get(1), zero), "an untouched slot is still the default");
}

CN_TEST_ENTRY void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();

    RUN_TEST(test_resolve_defaultProfileMatchesLegacyForEveryInput);
    RUN_TEST(test_resolve_invariantsHoldForEveryProfileShapeAndInput);
    RUN_TEST(test_resolve_explicitSoundPlaysWithoutGlobalBuzzerFlags);
    RUN_TEST(test_resolve_explicitSoundStillRequiresCanBuzz);
    RUN_TEST(test_resolve_explicitSoundBypassesDirectOnlyMode);
    RUN_TEST(test_resolve_mutedChannelStaysQuietUnlessItIsABell);
    RUN_TEST(test_resolve_silentNeverFiresButKeepsTheLatch);
    RUN_TEST(test_resolve_vibrationOffBeatsGlobalVibration);
    RUN_TEST(test_resolve_vibrationPresetWorksWithoutGlobalFlags);
    RUN_TEST(test_resolve_blinkAloneArmsTheAlert);
    RUN_TEST(test_resolve_latchedBuzzerAloneDoesNotTakeOver);
    RUN_TEST(test_resolve_eachOutputAloneTakesOver);
    RUN_TEST(test_resolve_directOnlySuppressedSoundDoesNotTakeOver);
    RUN_TEST(test_resolve_soundThatCannotPlayDoesNotTakeOver);

    RUN_TEST(test_store_enumeratorValuesAreTheOnFlashEncoding);
    RUN_TEST(test_store_layoutIsFrozen);
    RUN_TEST(test_store_roundTripsEverySlotAndTheBackend);
    RUN_TEST(test_store_rejectsWrongHeaderOrLength);
    RUN_TEST(test_store_rejectsEverySingleByteCorruption);
    RUN_TEST(test_store_sanitizesOutOfRangeValuesOnLoad);
    RUN_TEST(test_serialize_refusesShortBuffersAndWritesNothing);

    RUN_TEST(test_volumeGain_neverExceedsTheEncodableMaximum);
    RUN_TEST(test_volumeGain_defaultIsTheGlobalGainUnchanged);
    RUN_TEST(test_volumeGain_stepsGetLouderInTheMenuOrder);
    RUN_TEST(test_volumeGain_saturatesAtTheProDefaultGain);
    RUN_TEST(test_volumeGain_degenerateBasesAreSilentOrCapped);

    RUN_TEST(test_patterns_areWellFormed);
    RUN_TEST(test_patterns_presetsAreDistinct);
    RUN_TEST(test_patterns_unknownIdsAreEmpty);
    RUN_TEST(test_tables_repeatAndStrengthLookupsAreOrderedAndBounded);

    RUN_TEST(test_tunes_everyRtttlStringIsPlayableAndBounded);
    RUN_TEST(test_tunes_areDistinctAndUnknownIndexFallsBackToTheFirst);
    RUN_TEST(test_names_areShortUniqueAndUnknownValuesGetAPlaceholder);

    RUN_TEST(test_fileName_acceptsPlainWavAndMp3);
    RUN_TEST(test_fileName_rejectsTraversalSeparatorsWildcardsAndControlCharacters);
    RUN_TEST(test_fileName_rejectsOtherExtensionsAndBadLengths);
    RUN_TEST(test_audioPath_staysUnderTheAudioDirectory);
    RUN_TEST(test_sanitize_clampsEveryFieldAtItsExactBoundary);
    RUN_TEST(test_sanitize_cleansTheFileName);
    RUN_TEST(test_isDefault_isTrueOnlyForAnAllZeroProfile);
    RUN_TEST(test_slotForChannel_mapsIndexZeroToThePrimaryChannel);

    RUN_TEST(test_patternPlayer_walksTheStepsThenWaitsAndRepeats);
    RUN_TEST(test_patternPlayer_aClosedWindowStillFinishesTheRunInProgress);
    RUN_TEST(test_patternPlayer_closingTheWindowDuringTheGapEndsIt);
    RUN_TEST(test_patternPlayer_catchesUpAfterALongStall);
    RUN_TEST(test_patternPlayer_survivesTheMillisWrap);
    RUN_TEST(test_patternPlayer_stopSilencesAtAnyPoint);
    RUN_TEST(test_patternPlayer_startRestartsFromTheFirstStep);
    RUN_TEST(test_patternPlayer_emptyPatternNeverActivates);
    RUN_TEST(test_patternPlayer_clampsZeroLengthStepsAndOversizedCounts);

    RUN_TEST(test_store_unknownSlotsReadAsDefaultAndIgnoreWrites);
    RUN_TEST(test_store_setSanitizesWhatItKeeps);
    RUN_TEST(test_store_missingFileLoadsDefaults);
    RUN_TEST(test_store_unchangedSettingsNeverTouchFlash);
    RUN_TEST(test_store_damagedFilesLoadAsDefaults);
    RUN_TEST(test_preview_takeWhenEmptyReturnsFalseAndLeavesTheOutputAlone);
    RUN_TEST(test_preview_postThenTakeDeliversOnceAndNeverTouchesTheStore);
    RUN_TEST(test_preview_lastPostWins);
    RUN_TEST(test_preview_postSanitizesWhatItKeeps);
    RUN_TEST(test_store_anEditDuringASaveStaysDirty);
    RUN_TEST(test_store_replacesAnExistingProfile);
    RUN_TEST(test_store_persistsAcrossReload);

    exit(UNITY_END());
}

CN_TEST_ENTRY void loop() {}

#else

void setUp(void) {}
void tearDown(void) {}

CN_TEST_ENTRY void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    exit(UNITY_END());
}

CN_TEST_ENTRY void loop() {}

#endif
