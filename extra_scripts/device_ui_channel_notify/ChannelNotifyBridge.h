#pragma once

#include <stdint.h>
#include <string>
#include <vector>

// Bridge between the device-ui channel notification panel and the firmware's ChannelNotify engine. The panel runs on the
// LVGL thread; everything here is safe to call from it. Implemented in src/graphics/ChannelNotifyTFT.cpp.
namespace ChannelNotifyBridge
{
constexpr uint8_t FILE_NAME_LEN = 32;

// The fields the panel edits. A channel's vibration fields are kept untouched by set().
struct Settings {
    uint8_t soundKind;
    uint8_t tune;
    uint8_t volume;
    uint8_t repeat;
    uint8_t blinkPattern;
    char file[FILE_NAME_LEN];
};

// Index order of the dropdowns, used with optionCount()/optionName().
enum Option : uint8_t { OPT_SOUND_KIND, OPT_TUNE, OPT_VOLUME, OPT_REPEAT, OPT_BLINK, OPT_COUNT };

struct Capabilities {
    bool sdFiles; // .wav/.mp3 files from the SD card can be chosen as a sound
    bool blink;   // the keyboard backlight can blink
};

Capabilities capabilities();
uint8_t optionCount(Option option);
const char *optionName(Option option, uint8_t index);

// False while the External Notification module is switched off, in which case nothing sounds or blinks.
bool isEnabled();

void get(uint8_t channel, Settings &out);
// Stores the settings for the firmware thread to save.
void set(uint8_t channel, const Settings &settings);
void reset(uint8_t channel);
// Plays the channel's current settings once.
void preview(uint8_t channel);

// Sorted .wav/.mp3 names in the card's /Audio folder. False when the folder is unavailable.
bool listAudioFiles(std::vector<std::string> &names);
void applyPendingKeyboardBacklight();
} // namespace ChannelNotifyBridge
