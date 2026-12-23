#pragma once

#include "lvgl.h"
#include <stdint.h>

namespace ChannelNotifyPanel
{
struct View {
    void (*enter)(lv_group_t *, lv_obj_t *);
    void (*leave)();
};

void setView(View view);
void attachCog(lv_obj_t *button, uint8_t channel);
void detachCog(lv_obj_t *button);
void recolorCog(lv_obj_t *button);
} // namespace ChannelNotifyPanel
