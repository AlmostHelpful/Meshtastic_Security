#pragma once

#include "configuration.h"

#if MESHTASTIC_CHANNEL_NOTIFY

#include "mesh/Throttle.h"
#include <stddef.h>
#include <stdint.h>

// A variant's variant.h opts in to what its hardware can do beyond the stock outputs; the menus offer only these:
//   CHANNEL_NOTIFY_HAS_VIBRATION 1 for a motor the channel patterns drive through setExternalState(1, on). Optionally
//     CHANNEL_NOTIFY_HAS_VIB_STRENGTH() plus CHANNEL_NOTIFY_VIBRA_BEGIN(percent)/CHANNEL_NOTIFY_VIBRA_END() around a pattern
//     (percent 1..100 of full power, 0 = stock) for a motor that can run below full power.
//   CHANNEL_NOTIFY_HAS_BLINK 1 + CHANNEL_NOTIFY_BLINK(on) for a keyboard backlight or other attention light, and
//     CHANNEL_NOTIFY_BLINK_END() to put it back the way the user had it.
#ifndef CHANNEL_NOTIFY_HAS_VIBRATION
#define CHANNEL_NOTIFY_HAS_VIBRATION 0
#endif
#ifndef CHANNEL_NOTIFY_HAS_VIB_STRENGTH
#define CHANNEL_NOTIFY_HAS_VIB_STRENGTH() false
#endif
#ifndef CHANNEL_NOTIFY_VIBRA_BEGIN
#define CHANNEL_NOTIFY_VIBRA_BEGIN(percent) ((void)(percent))
#endif
#ifndef CHANNEL_NOTIFY_VIBRA_END
#define CHANNEL_NOTIFY_VIBRA_END() ((void)0)
#endif
#ifndef CHANNEL_NOTIFY_HAS_BLINK
#define CHANNEL_NOTIFY_HAS_BLINK 0
#endif
#ifndef CHANNEL_NOTIFY_BLINK
#define CHANNEL_NOTIFY_BLINK(on) ((void)(on))
#endif
#ifndef CHANNEL_NOTIFY_BLINK_END
#define CHANNEL_NOTIFY_BLINK_END() ((void)0)
#endif

// Audio files on the SD card need the I2S speaker and the Arduino SD library mounted by the firmware
#if defined(HAS_I2S) && defined(HAS_SDCARD) && !defined(SDCARD_USE_SOFT_SPI) && !defined(HAS_SD_MMC)
#define CHANNEL_NOTIFY_SD_FILES 1
#else
#define CHANNEL_NOTIFY_SD_FILES 0
#endif

// Per-channel notification profiles for ExternalNotificationModule. An all-zero Profile means "use the
// global settings", so a channel nobody configured behaves exactly as it did before this existed.
namespace ChannelNotify
{

constexpr uint8_t SLOT_COUNT = 8;
constexpr size_t FILE_NAME_LEN = 32; // includes the terminating NUL
constexpr uint8_t MAX_STEPS = 8;
constexpr uint16_t MAX_PATTERN_MS = 2000;
constexpr uint32_t PATTERN_GAP_MS = 1000; // pause between repeats of a vibration/blink pattern
constexpr float MAX_GAIN = 3.98f;         // ESP8266Audio stores the gain as uint8_t(g * 64), so 4.0 wraps to silence

constexpr const char *PREFS_PATH = "/prefs/channel_notify.dat";
constexpr const char *AUDIO_DIR = "/Audio";

#if CHANNEL_NOTIFY_SD_FILES
bool ensureAudioDirectoryLocked();
#endif

enum SoundKind : uint8_t { SOUND_DEFAULT, SOUND_SILENT, SOUND_TUNE, SOUND_FILE, SOUND_KIND_COUNT };
enum VolumeStep : uint8_t { VOLUME_DEFAULT, VOLUME_QUIET, VOLUME_LOW, VOLUME_LOUD, VOLUME_MAX, VOLUME_COUNT };
enum RepeatStep : uint8_t { REPEAT_DEFAULT, REPEAT_ONCE, REPEAT_5S, REPEAT_10S, REPEAT_30S, REPEAT_60S, REPEAT_COUNT };
enum VibPatternId : uint8_t {
    VIB_DEFAULT,
    VIB_OFF,
    VIB_SHORT,
    VIB_LONG,
    VIB_DOUBLE,
    VIB_TRIPLE,
    VIB_HEARTBEAT,
    VIB_LONG_SHORT,
    VIB_RAPID,
    VIB_PATTERN_COUNT
};
enum VibStrengthStep : uint8_t { STRENGTH_DEFAULT, STRENGTH_LOW, STRENGTH_MEDIUM, STRENGTH_HIGH, STRENGTH_COUNT };
enum BlinkPatternId : uint8_t {
    BLINK_OFF,
    BLINK_SINGLE,
    BLINK_DOUBLE,
    BLINK_TRIPLE,
    BLINK_LONG,
    BLINK_SLOW_PULSE,
    BLINK_FAST_FLASH,
    BLINK_PATTERN_COUNT
};
enum AudioBackend : uint8_t { AUDIO_BACKEND_I2S, AUDIO_BACKEND_OFF, AUDIO_BACKEND_COUNT };

struct Profile {
    uint8_t soundKind;
    uint8_t tune;
    uint8_t volume;
    uint8_t repeat;
    uint8_t vibPattern;
    uint8_t vibStrength;
    uint8_t blinkPattern;
    char file[FILE_NAME_LEN];
};
static_assert(sizeof(Profile) == 7 + FILE_NAME_LEN, "Profile is stored byte for byte");

struct Store {
    uint8_t audioBackend;
    Profile slots[SLOT_COUNT];
};

struct Tune {
    const char *name;
    const char *rtttl;
};
constexpr uint8_t TUNE_COUNT = 32;
constexpr size_t MAX_RTTTL_LEN = 230; // rtttlConfig.ringtone is char[231]

// Alternating on/off durations in ms, starting with "on".
struct Pattern {
    uint8_t count;
    uint16_t stepMs[MAX_STEPS];
};

struct AlertInputs {
    bool containsBell;
    bool isDmToUs;
    bool isMuted;
    bool buzzerDirectOnly;
    bool canBuzz;
    bool buzzerAlreadyAlerting;
    bool alertBell;
    bool alertMessage;
    bool alertBellVibra;
    bool alertMessageVibra;
    bool alertBellBuzzer;
    bool alertMessageBuzzer;
};

struct Decision {
    bool generic;
    bool vibra;
    bool vibraCustom; // play the channel's vibration pattern instead of the stock vibra toggle
    bool buzzerShouldAlert;
    bool buzzerFires;
    bool blink;
    bool arm;
    bool takesOver; // this message itself starts an output, so its profile becomes the active one
};

const Tune &tune(uint8_t index);
const char *tuneName(uint8_t index);
const char *soundKindName(uint8_t kind);
const char *volumeName(uint8_t step);
const char *repeatName(uint8_t step);
const char *vibPatternName(uint8_t id);
const char *vibStrengthName(uint8_t step);
const char *blinkPatternName(uint8_t id);
const char *audioBackendName(uint8_t backend);

const Pattern &vibPatternSteps(uint8_t id);
const Pattern &blinkPatternSteps(uint8_t id);

float volumeGain(uint8_t step, float baseGain);
uint32_t repeatWindowMs(uint8_t step);    // 0 = keep the global nag window
uint8_t vibStrengthPercent(uint8_t step); // 0 = plain digital on, as before

bool isDefault(const Profile &p);
void sanitize(Profile &p);
bool isValidAudioFileName(const char *name);
bool audioPath(const char *name, char *out, size_t outLen);

// Same channel mapping as isMutedForPacket(): index 0 on a received packet means the primary channel.
uint8_t slotForChannel(uint8_t channel, uint8_t primaryIndex);

Decision resolve(const AlertInputs &in, const Profile &p);

constexpr size_t SERIALIZED_SIZE = 8 + SLOT_COUNT * sizeof(Profile) + 4;
void setDefaults(Store &s);
size_t serialize(const Store &s, uint8_t *out, size_t cap);
bool deserialize(const uint8_t *in, size_t len, Store &out);

Profile get(uint8_t slot);
void set(uint8_t slot, const Profile &p);
uint8_t audioBackend();
void setAudioBackend(uint8_t backend);
bool load();
bool saveIfDirty();

// A UI thread posts a preview and the module's thread takes it: the last post wins and a take empties the box.
void postPreview(const Profile &p);
bool takePreview(Profile &out);
#ifdef PIO_UNIT_TESTING
void resetForTest();
extern void (*midSaveHookForTest)(); // runs once a save is written, before it is marked as saved
#endif

// Steps a Pattern against a caller-supplied clock. After the last step it waits PATTERN_GAP_MS and starts over
// for as long as the caller says repeating is allowed (the nag window is open).
class PatternPlayer
{
  public:
    void start(const Pattern &pattern, uint32_t nowMs);
    void stop();
    bool active() const { return running || waiting; }
    bool outputOn() const { return running && on; }
    // Advance to nowMs; true when the output level changed.
    bool update(uint32_t nowMs, bool mayRepeat);
    // UINT32_MAX while idle, 0 when a step boundary is already due.
    uint32_t msUntilNextStep(uint32_t nowMs) const;

  private:
    Pattern pattern = {};
    uint8_t index = 0;
    bool running = false;
    bool waiting = false;
    bool on = false;
    uint32_t stepStartMs = 0; // start of the current step, or of the gap while waiting
};

} // namespace ChannelNotify

#endif // MESHTASTIC_CHANNEL_NOTIFY
