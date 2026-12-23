#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

#include "./ChannelsApplet.h"

#include "mesh/Channels.h"
#include "mesh/NodeDB.h"

#include "graphics/niche/InkHUD/Applets/System/Menu/MenuApplet.h"
#include "graphics/niche/InkHUD/Applets/System/NavBar/NavBarApplet.h"
#include "graphics/niche/InkHUD/Applets/System/NavBar/NavIcons.h"
#include "graphics/niche/InkHUD/Applets/User/Chats/ChatsApplet.h"

#include <algorithm>

using namespace NicheGraphics;

void InkHUD::ChannelsApplet::onActivate()
{
    setInputsSubscribed(NAV_UP | NAV_DOWN, true);
}

void InkHUD::ChannelsApplet::onDeactivate()
{
    setInputsSubscribed(NAV_UP | NAV_DOWN, false);
}

void InkHUD::ChannelsApplet::onNavUp()
{
    scrollBy(-1);
}

void InkHUD::ChannelsApplet::onNavDown()
{
    scrollBy(1);
}

size_t InkHUD::ChannelsApplet::visibleRows()
{
    const int16_t room = height() - getHeaderHeight();
    return room > ROW_H ? room / ROW_H : 1;
}

void InkHUD::ChannelsApplet::scrollBy(int rows)
{
    const size_t count = enabledChannels().size();
    const size_t shown = visibleRows();
    const size_t limit = count > shown ? count - shown : 0;
    const size_t next = (size_t)std::clamp<int>((int)scroll + rows, 0, (int)limit);
    if (next == scroll)
        return;

    scroll = next;
    requestUpdate(Drivers::EInk::UpdateTypes::FAST);
}

bool InkHUD::ChannelsApplet::isMuted(uint8_t channel)
{
    const meshtastic_ChannelSettings &settings = channels.getByIndex(channel).settings;
    return settings.has_module_settings && settings.module_settings.is_muted;
}

void InkHUD::ChannelsApplet::toggleMute(uint8_t channel)
{
    meshtastic_ChannelSettings &settings = channels.getByIndex(channel).settings;
    settings.has_module_settings = true;
    settings.module_settings.is_muted = !settings.module_settings.is_muted;
    nodeDB->saveToDisk(SEGMENT_CHANNELS);
    requestUpdate(Drivers::EInk::UpdateTypes::FAST);
}

void InkHUD::ChannelsApplet::onRender(bool full)
{
    constexpr int16_t PAD = 4;

    drawHeader("Channels");

    const std::vector<uint8_t> list = enabledChannels();
    const size_t rows = visibleRows();
    if (scroll + rows > list.size())
        scroll = list.size() > rows ? list.size() - rows : 0;

    setFont(fontMedium);
    int16_t y = getHeaderHeight();
    for (size_t i = scroll; i < list.size() && i < scroll + rows; i++, y += ROW_H) {
        const uint8_t ch = list[i];

        const uint16_t nameW = width() - 2 * ICON_ZONE_W - 2 * PAD;
        printAt(PAD, y + (ROW_H - fontMedium.lineHeight()) / 2, fitText(parse(channelTitle(ch)), nameW));

        const int16_t cy = y + ROW_H / 2;
        if (isMuted(ch))
            NavIcons::drawBellMuted(*this, width() - ICON_ZONE_W * 3 / 2, cy, BLACK, WHITE);
        else
            NavIcons::drawBell(*this, width() - ICON_ZONE_W * 3 / 2, cy, BLACK);

#if MESHTASTIC_CHANNEL_NOTIFY
        NavIcons::drawCog(*this, width() - ICON_ZONE_W / 2, cy, 10, BLACK, WHITE);
#endif

        drawDivider(y + ROW_H - 1);
    }

    drawScrollHints(scroll > 0, scroll + rows < list.size());
}

bool InkHUD::ChannelsApplet::onLocalTouch(int16_t x, int16_t y, bool longPress)
{
    if (y < getHeaderHeight())
        return false;

    const size_t row = (y - getHeaderHeight()) / ROW_H;
    const std::vector<uint8_t> list = enabledChannels();
    if (row >= visibleRows() || scroll + row >= list.size())
        return false;

    const uint8_t ch = list[scroll + row];

    if (longPress) {
        toggleMute(ch);
        return true;
    }

#if MESHTASTIC_CHANNEL_NOTIFY
    if (x >= width() - ICON_ZONE_W) {
        static_cast<MenuApplet *>(inkhud->getSystemApplet("Menu"))->openChannelNotify(ch);
        return true;
    }
#endif

    if (x >= width() - 2 * ICON_ZONE_W) {
        toggleMute(ch);
        return true;
    }

    ChatsApplet::openChannelThread(ch);
    NavBarApplet::showUserApplet("Chats");
    return true;
}

#endif
