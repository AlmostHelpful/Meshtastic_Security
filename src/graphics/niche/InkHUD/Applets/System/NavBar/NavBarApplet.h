#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

/*

Navigation bar along the bottom of the display: Home / Nodes / Channels / Chats / Settings

Tap an icon to jump to that screen. Nodes is the Heard list and Settings is the menu.
The bar sits below the user tiles, which Tile::setRegion shortens by BAR_HEIGHT.

*/

#pragma once

#include "configuration.h"

#include "graphics/niche/InkHUD/SystemApplet.h"

namespace NicheGraphics::InkHUD
{

class NavBarApplet : public SystemApplet
{
  public:
    static constexpr uint16_t BAR_HEIGHT = 44;

    enum Tab : uint8_t { TAB_HOME, TAB_NODES, TAB_CHANNELS, TAB_CHATS, TAB_SETTINGS, TAB_COUNT };

    NavBarApplet();

    void onRender(bool full) override;
    bool onTouchPoint(uint16_t x, uint16_t y, bool longPress) override;

    static bool isTabApplet(const char *name);    // User applets the bar needs, so they must always be activated
    static bool showUserApplet(const char *name); // Show it on the focused tile, switching it on first if the user had not

  private:
    static const char *appletName(Tab tab);
    Tab currentTab();
    void closeOverlays();
    void select(Tab tab);
};

} // namespace NicheGraphics::InkHUD

#endif
