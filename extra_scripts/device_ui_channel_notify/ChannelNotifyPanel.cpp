#include "graphics/view/TFT/ChannelNotifyPanel.h"
#include "graphics/view/TFT/ChannelNotifyBridge.h"
#include "graphics/view/TFT/DropdownKeyNavigation.h"
#include "graphics/view/TFT/Themes.h"
#include "styles.h"
#include "ui.h"
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace
{
using namespace ChannelNotifyBridge;
constexpr uint8_t CHANNELS = 8;
constexpr uint8_t SOUND_TUNE = 2;
constexpr uint8_t SOUND_FILE = 3;
ChannelNotifyPanel::View view{};
lv_obj_t *buttons[CHANNELS]{};
lv_obj_t *cogs[CHANNELS]{};
lv_obj_t *panel, *title, *hint, *kind, *tune, *file, *volume, *repeat, *blink, *detailRow;
lv_group_t *group;
uint8_t current;
std::vector<std::string> files;
bool cardPresent;

std::string options(Option option)
{
    std::string result;
    for (uint8_t i = 0; i < optionCount(option); ++i) {
        if (i)
            result += '\n';
        result += optionName(option, i);
    }
    return result;
}

void close(bool restore)
{
    if (!panel || lv_obj_is_hidden(panel))
        return;
    lv_dropdown_close(kind);
    lv_dropdown_close(tune);
    lv_dropdown_close(file);
    lv_dropdown_close(volume);
    lv_dropdown_close(repeat);
    if (blink)
        lv_dropdown_close(blink);
    lv_obj_set_hidden(panel, true);
    if (restore && view.leave)
        view.leave();
}

void refresh()
{
    Settings settings{};
    get(current, settings);
    const uint8_t sound = settings.soundKind < optionCount(OPT_SOUND_KIND) ? settings.soundKind : 0;
    lv_dropdown_set_selected(kind, sound);
    lv_dropdown_set_selected(tune, settings.tune);
    lv_dropdown_set_selected(volume, settings.volume);
    lv_dropdown_set_selected(repeat, settings.repeat);
    if (blink)
        lv_dropdown_set_selected(blink, settings.blinkPattern);
    lv_obj_set_hidden(detailRow, sound != SOUND_TUNE && sound != SOUND_FILE);
    lv_obj_set_hidden(tune, sound != SOUND_TUNE);
    lv_obj_set_hidden(file, sound != SOUND_FILE);
    lv_obj_t *label = lv_obj_get_child(detailRow, 0);
    lv_label_set_text(label, sound == SOUND_FILE ? "File" : "Tune");
    if (sound == SOUND_FILE) {
        auto it = std::find(files.begin(), files.end(), settings.file);
        if (settings.file[0] && it == files.end()) {
            files.insert(files.begin(), settings.file);
            it = files.begin();
        }
        std::string joined;
        for (const auto &name : files) {
            if (!joined.empty())
                joined += '\n';
            joined += name;
        }
        lv_dropdown_set_options(file, joined.empty() ? "(no files)" : joined.c_str());
        lv_dropdown_set_selected(file, it == files.end() ? 0 : static_cast<uint32_t>(it - files.begin()));
    }
    lv_label_set_text(hint, !isEnabled()                           ? "External notifications are off"
                            : sound == SOUND_FILE && files.empty() ? "No audio files in /Audio"
                                                                   : "");
}

void changed(lv_event_t *event)
{
    lv_obj_t *obj = lv_event_get_target_obj(event);
    Settings settings{};
    get(current, settings);
    if (obj == kind) {
        settings.soundKind = lv_dropdown_get_selected(kind);
        if (settings.soundKind == SOUND_FILE) {
            cardPresent = listAudioFiles(files);
            if (files.empty()) {
                settings.soundKind = 0;
                set(current, settings);
                refresh();
                lv_label_set_text(hint, cardPresent ? "No audio files in /Audio" : "SD card unavailable");
                return;
            }
            if (std::find(files.begin(), files.end(), settings.file) == files.end()) {
                std::strncpy(settings.file, files.front().c_str(), sizeof(settings.file) - 1);
                settings.file[sizeof(settings.file) - 1] = '\0';
            }
        }
    } else if (obj == tune) {
        settings.tune = lv_dropdown_get_selected(tune);
    } else if (obj == file) {
        const auto selected = lv_dropdown_get_selected(file);
        if (selected >= files.size())
            return;
        std::strncpy(settings.file, files[selected].c_str(), sizeof(settings.file) - 1);
        settings.file[sizeof(settings.file) - 1] = '\0';
    } else if (obj == volume) {
        settings.volume = lv_dropdown_get_selected(volume);
    } else if (obj == repeat) {
        settings.repeat = lv_dropdown_get_selected(repeat);
    } else if (obj == blink) {
        settings.blinkPattern = lv_dropdown_get_selected(blink);
    }
    set(current, settings);
    refresh();
    preview(current);
}

lv_obj_t *row(const char *text, lv_obj_t **dropdown, Option option)
{
    lv_obj_t *container = lv_obj_create(panel);
    lv_obj_remove_style_all(container);
    lv_obj_set_size(container, lv_pct(100), 30);
    lv_obj_set_flex_flow(container, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(container, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_event_bubble(container, true);
    lv_obj_t *label = lv_label_create(container);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, &ui_font_montserrat_12, 0);
    *dropdown = lv_dropdown_create(container);
    lv_obj_set_size(*dropdown, 158, 30);
    const std::string names = options(option);
    lv_dropdown_set_options(*dropdown, names.c_str());
    lv_obj_set_event_bubble(*dropdown, true);
    lv_obj_add_event_cb(*dropdown, changed, LV_EVENT_VALUE_CHANGED, nullptr);
    return container;
}

void buttonEvent(lv_event_t *event)
{
    const auto action = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
    if (action == 0) {
        preview(current);
        if (!isEnabled())
            lv_label_set_text(hint, "External notifications are off");
    } else if (action == 1) {
        reset(current);
        refresh();
    } else {
        close(true);
    }
}

void panelKey(lv_event_t *event)
{
    const uint32_t key = lv_event_get_key(event);
    if (key == LV_KEY_ESC || key == LV_KEY_LEFT || key == LV_KEY_BACKSPACE) {
        close(true);
        lv_event_stop_processing(event);
    }
}

void createPanel()
{
    group = lv_group_create();
    lv_group_t *previous = lv_group_get_default();
    lv_group_set_default(group);
    panel = lv_obj_create(objects.main_screen);
    add_style_settings_panel_style(panel);
    lv_obj_set_size(panel, 300, 224);
    lv_obj_center(panel);
    lv_obj_set_style_radius(panel, 12, 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(0x216ad8), 0);
    lv_obj_set_style_pad_all(panel, 5, 0);
    lv_obj_set_style_pad_row(panel, 2, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_hidden(panel, true);
    lv_obj_add_event_cb(panel, panelKey, LV_EVENT_KEY, nullptr);
    title = lv_label_create(panel);
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_style_text_font(title, &ui_font_montserrat_14, 0);
    row("Sound", &kind, OPT_SOUND_KIND);
    detailRow = row("Tune", &tune, OPT_TUNE);
    file = lv_dropdown_create(detailRow);
    lv_obj_set_size(file, 158, 30);
    lv_obj_set_event_bubble(file, true);
    lv_obj_add_event_cb(file, changed, LV_EVENT_VALUE_CHANGED, nullptr);
    row("Volume", &volume, OPT_VOLUME);
    row("Repeat", &repeat, OPT_REPEAT);
    if (capabilities().blink)
        row("Blink", &blink, OPT_BLINK);
    hint = lv_label_create(panel);
    lv_obj_set_style_text_font(hint, &ui_font_montserrat_12, 0);
    lv_obj_t *actions = lv_obj_create(panel);
    lv_obj_remove_style_all(actions);
    lv_obj_set_size(actions, lv_pct(100), 30);
    lv_obj_set_flex_flow(actions, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(actions, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_event_bubble(actions, true);
    const char *names[] = {"Test", "Reset", "Close"};
    for (uintptr_t i = 0; i < 3; ++i) {
        lv_obj_t *button = lv_button_create(actions);
        add_style_settings_button_style(button);
        lv_obj_set_size(button, 76, 28);
        lv_obj_set_event_bubble(button, true);
        lv_obj_add_event_cb(button, buttonEvent, LV_EVENT_CLICKED, reinterpret_cast<void *>(i));
        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text(label, names[i]);
        lv_obj_center(label);
    }
    DropdownKeyNavigation::attach(panel);
    lv_group_set_default(previous);
    lv_obj_add_event_cb(objects.main_screen, [](lv_event_t *) { close(false); }, LV_EVENT_SCREEN_UNLOAD_START, nullptr);
}

void open(uint8_t channel)
{
    if (channel >= CHANNELS || !buttons[channel] || !cogs[channel])
        return;
    if (!panel)
        createPanel();
    current = channel;
    Settings settings{};
    get(current, settings);
    files.clear();
    if (settings.soundKind == SOUND_FILE)
        cardPresent = listAudioFiles(files);
    lv_label_set_text_fmt(title, "Notifications: %s", lv_label_get_text(lv_obj_get_child(buttons[channel], 0)));
    refresh();
    lv_obj_set_hidden(panel, false);
    lv_obj_move_foreground(panel);
    if (view.enter)
        view.enter(group, kind);
}

void cogEvent(lv_event_t *event)
{
    open(static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event))));
}

void channelKey(lv_event_t *event)
{
    if (lv_event_get_key(event) == LV_KEY_RIGHT) {
        open(static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event))));
        lv_event_stop_processing(event);
    }
}
} // namespace

namespace ChannelNotifyPanel
{
void setView(View callbacks)
{
    view = callbacks;
}

void attachCog(lv_obj_t *button, uint8_t channel)
{
    if (channel >= CHANNELS)
        return;
    if (!buttons[channel]) {
        buttons[channel] = button;
        lv_obj_add_event_cb(button, channelKey, LV_EVENT_KEY, reinterpret_cast<void *>(static_cast<uintptr_t>(channel)));
    }
    lv_obj_set_width(lv_obj_get_child(button, 0), lv_pct(55));
    if (!cogs[channel]) {
        cogs[channel] = lv_label_create(button);
        lv_label_set_text(cogs[channel], "\xE2\x9A\x99");
        lv_obj_set_style_text_font(cogs[channel], &ui_font_montserrat_14, 0);
        lv_obj_align(cogs[channel], LV_ALIGN_RIGHT_MID, -26, 0);
        lv_obj_set_clickable(cogs[channel], true);
        lv_obj_set_event_bubble(cogs[channel], false);
        lv_obj_set_click_focusable(cogs[channel], false);
        lv_obj_set_ext_click_area(cogs[channel], 4);
        lv_obj_add_event_cb(cogs[channel], cogEvent, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<uintptr_t>(channel)));
    }
    recolorCog(button);
}

void detachCog(lv_obj_t *button)
{
    for (uint8_t i = 0; i < CHANNELS; ++i) {
        if (buttons[i] == button && cogs[i]) {
            lv_obj_delete(cogs[i]);
            cogs[i] = nullptr;
            lv_obj_set_width(lv_obj_get_child(button, 0), LV_SIZE_CONTENT);
        }
    }
}

void recolorCog(lv_obj_t *button)
{
    for (uint8_t i = 0; i < CHANNELS; ++i) {
        if (buttons[i] == button && cogs[i]) {
            const auto color = Themes::get() == Themes::eDark ? 0xe0e0e0 : 0x606060;
            lv_obj_set_style_text_color(cogs[i], lv_color_hex(color), 0);
        }
    }
}
} // namespace ChannelNotifyPanel
