#include "ChannelNotifyTFT.h"

#if MESHTASTIC_CHANNEL_NOTIFY && HAS_TFT && defined(CHANNEL_NOTIFY_DEVICE_UI_PANEL)

#include "NodeDB.h"
#include "concurrency/OSThread.h"
#include "graphics/view/TFT/ChannelNotifyBridge.h"
#include "mesh/Channels.h"
#include "modules/ChannelNotify.h"
#include "modules/ExternalNotificationModule.h"
#include <Wire.h>
#include <algorithm>
#include <atomic>
#include <string.h>

#if CHANNEL_NOTIFY_SD_FILES
#include "SPILock.h"
#include "concurrency/LockGuard.h"
#include <SD.h>
#endif

static_assert(sizeof(ChannelNotifyBridge::Settings::file) == ChannelNotify::FILE_NAME_LEN, "file name buffers must match");
static_assert(ChannelNotify::SOUND_FILE == ChannelNotify::SOUND_KIND_COUNT - 1, "optionCount() drops the last sound kind");

namespace
{
constexpr int32_t POLL_MS = 100;
std::atomic<int> keyboardBacklight{-1};
std::atomic<bool> notificationsEnabled{false};
std::atomic<uint8_t> primaryChannel{0};

// The UI runs on another core than the notification outputs and the flash writes, so it only posts to the ChannelNotify
// store and this main-loop thread picks the work up.
class ChannelNotifyWorker : private concurrency::OSThread
{
  public:
    ChannelNotifyWorker() : OSThread("ChannelNotifyUI", POLL_MS) {}

  private:
    int32_t runOnce() override
    {
        primaryChannel.store(channels.getPrimaryIndex());
        notificationsEnabled.store(externalNotificationModule && moduleConfig.external_notification.enabled);
        ChannelNotify::Profile preview;
        if (externalNotificationModule && ChannelNotify::takePreview(preview))
            externalNotificationModule->previewProfile(preview);

        ChannelNotify::saveIfDirty();
        return POLL_MS;
    }
};

ChannelNotifyWorker *worker;

uint8_t slotFor(uint8_t channel)
{
    return ChannelNotify::slotForChannel(channel, primaryChannel.load());
}
} // namespace

void channelNotifyTftInit()
{
    if (!worker) {
        primaryChannel.store(channels.getPrimaryIndex());
        worker = new ChannelNotifyWorker();
    }
}

void channelNotifyTdeckBlink(bool on)
{
    keyboardBacklight.store(on ? 127 : 0);
}

namespace ChannelNotifyBridge
{
void applyPendingKeyboardBacklight()
{
    const int brightness = keyboardBacklight.exchange(-1);
    if (brightness < 0)
        return;
    Wire.beginTransmission(KB_SLAVE_ADDRESS);
    Wire.write(0x01);
    Wire.write(static_cast<uint8_t>(brightness));
    const auto error = Wire.endTransmission();
    if (error)
        LOG_WARN("Keyboard backlight I2C error: %d", error);
}

Capabilities capabilities()
{
    return {CHANNEL_NOTIFY_SD_FILES != 0, CHANNEL_NOTIFY_HAS_BLINK != 0};
}

uint8_t optionCount(Option option)
{
    switch (option) {
    case OPT_SOUND_KIND:
        return CHANNEL_NOTIFY_SD_FILES ? ChannelNotify::SOUND_KIND_COUNT : ChannelNotify::SOUND_FILE;
    case OPT_TUNE:
        return ChannelNotify::TUNE_COUNT;
    case OPT_VOLUME:
        return ChannelNotify::VOLUME_COUNT;
    case OPT_REPEAT:
        return ChannelNotify::REPEAT_COUNT;
    case OPT_BLINK:
        return ChannelNotify::BLINK_PATTERN_COUNT;
    default:
        return 0;
    }
}

const char *optionName(Option option, uint8_t index)
{
    switch (option) {
    case OPT_SOUND_KIND:
        return ChannelNotify::soundKindName(index);
    case OPT_TUNE:
        return ChannelNotify::tuneName(index);
    case OPT_VOLUME:
        return ChannelNotify::volumeName(index);
    case OPT_REPEAT:
        return ChannelNotify::repeatName(index);
    case OPT_BLINK:
        return ChannelNotify::blinkPatternName(index);
    default:
        return "";
    }
}

bool isEnabled()
{
    return notificationsEnabled.load();
}

void get(uint8_t channel, Settings &out)
{
    const ChannelNotify::Profile p = ChannelNotify::get(slotFor(channel));

    out.soundKind = p.soundKind;
    out.tune = p.tune;
    out.volume = p.volume;
    out.repeat = p.repeat;
    out.blinkPattern = p.blinkPattern;
    memcpy(out.file, p.file, sizeof(out.file));
    out.file[sizeof(out.file) - 1] = '\0';
}

void set(uint8_t channel, const Settings &settings)
{
    const uint8_t slot = slotFor(channel);
    ChannelNotify::Profile p = ChannelNotify::get(slot);

    p.soundKind = settings.soundKind;
    p.tune = settings.tune;
    p.volume = settings.volume;
    p.repeat = settings.repeat;
    p.blinkPattern = settings.blinkPattern;
    memset(p.file, 0, sizeof(p.file));
    memcpy(p.file, settings.file, strnlen(settings.file, sizeof(p.file) - 1));

    ChannelNotify::sanitize(p);
    ChannelNotify::set(slot, p);
}

void reset(uint8_t channel)
{
    ChannelNotify::Profile p;
    memset(&p, 0, sizeof(p));
    ChannelNotify::set(slotFor(channel), p);
}

void preview(uint8_t channel)
{
    ChannelNotify::postPreview(ChannelNotify::get(slotFor(channel)));
}

bool listAudioFiles(std::vector<std::string> &names)
{
    names.clear();

#if CHANNEL_NOTIFY_SD_FILES
    constexpr size_t MAX_FILES = 48;    // Same bounds as the InkHUD menu
    constexpr size_t MAX_ENTRIES = 256; // Limits the time spent walking a very large folder

    concurrency::LockGuard guard(spiLock);
    if (SD.cardType() == CARD_NONE)
        return false;
    if (!ChannelNotify::ensureAudioDirectoryLocked())
        return false;

    File dir = SD.open(ChannelNotify::AUDIO_DIR);
    if (!dir || !dir.isDirectory()) {
        LOG_WARN("Cannot open SD audio directory %s", ChannelNotify::AUDIO_DIR);
        return false;
    }
    size_t seen = 0;
    File entry = dir.openNextFile();
    while (entry && seen++ < MAX_ENTRIES && names.size() < MAX_FILES) {
        if (!entry.isDirectory() && ChannelNotify::isValidAudioFileName(entry.name()))
            names.emplace_back(entry.name());
        entry.close();
        entry = dir.openNextFile();
    }
    entry.close();
    dir.close();

    std::sort(names.begin(), names.end());
    return true;
#else
    return false;
#endif
}
} // namespace ChannelNotifyBridge

#endif
