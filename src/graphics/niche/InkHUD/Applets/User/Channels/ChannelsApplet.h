#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

/*

Every enabled channel, with a bell that shows (and toggles) whether its alerts are muted
and a cog that opens the notification settings of that channel.
Tapping a channel opens its thread in Chats. Long-pressing a channel mutes or unmutes it.

*/

#pragma once

#include "configuration.h"

#include "graphics/niche/InkHUD/Applets/Bases/NavScreen/NavScreenApplet.h"

namespace NicheGraphics::InkHUD
{

class ChannelsApplet : public NavScreenApplet
{
  public:
    void onRender(bool full) override;
    void onActivate() override;
    void onDeactivate() override;
    void onNavUp() override;
    void onNavDown() override;

  protected:
    bool onLocalTouch(int16_t x, int16_t y, bool longPress) override;

  private:
    static constexpr int16_t ROW_H = 32;
    static constexpr int16_t ICON_ZONE_W = 40; // Width of each of the bell and cog columns

    size_t visibleRows();
    void scrollBy(int rows);
    static bool isMuted(uint8_t channel);
    void toggleMute(uint8_t channel);

    size_t scroll = 0; // Channels above the first row shown
};

} // namespace NicheGraphics::InkHUD

#endif
