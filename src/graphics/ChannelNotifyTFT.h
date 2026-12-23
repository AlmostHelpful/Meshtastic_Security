#pragma once

#include "configuration.h"

#if MESHTASTIC_CHANNEL_NOTIFY && HAS_TFT && defined(CHANNEL_NOTIFY_DEVICE_UI_PANEL)

// Starts the main-loop thread that plays previews and saves what the device-ui channel notification panel changes.
void channelNotifyTftInit();

#endif
