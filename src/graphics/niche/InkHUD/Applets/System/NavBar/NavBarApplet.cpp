#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

#include "./NavBarApplet.h"

#include "./NavIcons.h"
#include "graphics/niche/InkHUD/Applets/User/Chats/ChatsApplet.h"

#include <cstring>

using namespace NicheGraphics;

namespace
{

// Cells are not equal: "Channels" needs the widest one. The weights add up to the 240 px of the T-Deck Pro display.
constexpr uint16_t CELL_START[] = {0, 42, 87, 147, 188, 240};
constexpr uint16_t CELL_TOTAL = 240;
constexpr int16_t ICON_CY = 15;

const char *const LABELS[] = {"Home", "Nodes", "Channels", "Chats", "Settings"};

} // namespace

InkHUD::NavBarApplet::NavBarApplet()
{
    alwaysRender = true;
    bringToForeground();
}

const char *InkHUD::NavBarApplet::appletName(Tab tab)
{
    switch (tab) {
    case TAB_HOME:
        return "Home";
    case TAB_NODES:
        return "Heard";
    case TAB_CHANNELS:
        return "Channels";
    case TAB_CHATS:
        return "Chats";
    default:
        return nullptr;
    }
}

bool InkHUD::NavBarApplet::isTabApplet(const char *name)
{
    if (!name)
        return false;
    for (uint8_t t = 0; t < TAB_SETTINGS; t++) {
        if (!strcmp(name, appletName((Tab)t)))
            return true;
    }
    return false;
}

bool InkHUD::NavBarApplet::showUserApplet(const char *name)
{
    InkHUD *hud = InkHUD::getInstance();

    for (uint8_t i = 0; i < hud->userApplets.size(); i++) {
        Applet *a = hud->userApplets[i];
        if (!a || !a->name || strcmp(a->name, name))
            continue;

        // Not through the menu's applet list, which only works while the menu is open
        if (!a->isActive()) {
            hud->persistence->settings.userApplets.active[i] = true;
            a->activate();
        }
        return hud->showApplet(i);
    }

    return false;
}

// The tab whose screen is showing, or TAB_COUNT when it is none of them
InkHUD::NavBarApplet::Tab InkHUD::NavBarApplet::currentTab()
{
    Applet *shown = inkhud->getActiveApplet();
    if (!shown || !shown->name)
        return TAB_COUNT;
    if (!strcmp(shown->name, "Menu"))
        return TAB_SETTINGS;
    for (uint8_t t = 0; t < TAB_SETTINGS; t++) {
        if (!strcmp(shown->name, appletName((Tab)t)))
            return (Tab)t;
    }
    return TAB_COUNT;
}

void InkHUD::NavBarApplet::onRender(bool full)
{
    (void)full;

    const uint16_t w = width();
    const uint16_t h = height();

    fillRect(0, 0, w, h, WHITE);
    drawLine(0, 0, w - 1, 0, BLACK);

    const Tab current = currentTab();
    setFont(fontSmall);

    for (uint8_t t = 0; t < TAB_COUNT; t++) {
        const int16_t left = ((uint32_t)w * CELL_START[t]) / CELL_TOTAL;
        const int16_t right = ((uint32_t)w * CELL_START[t + 1]) / CELL_TOTAL;
        const int16_t cx = (left + right) / 2;
        const bool selected = (t == current);
        const uint16_t fg = selected ? WHITE : BLACK;
        const uint16_t bg = selected ? BLACK : WHITE;

        if (selected)
            fillRect(left, 1, right - left, h - 1, BLACK);

        switch ((Tab)t) {
        case TAB_HOME:
            NavIcons::drawHome(*this, cx, ICON_CY, fg, bg);
            break;
        case TAB_NODES:
            NavIcons::drawNodes(*this, cx, ICON_CY, fg);
            break;
        case TAB_CHANNELS:
            NavIcons::drawChannels(*this, cx, ICON_CY, fg);
            break;
        case TAB_CHATS:
            NavIcons::drawChats(*this, cx, ICON_CY, fg, bg);
            break;
        default:
            NavIcons::drawCog(*this, cx, ICON_CY, 11, fg, bg);
            break;
        }

        setTextColor(fg);
        printAt(cx, h - 3, LABELS[t], CENTER, BOTTOM);
    }

    setTextColor(BLACK);
}

// Menu and app switcher borrow the user tile. Hand it back before switching screens.
void InkHUD::NavBarApplet::closeOverlays()
{
    for (SystemApplet *sa : inkhud->systemApplets) {
        if (sa->isForeground() && sa->name && (!strcmp(sa->name, "Menu") || !strcmp(sa->name, "AppSwitcher")))
            sa->sendToBackground();
    }
}

void InkHUD::NavBarApplet::select(Tab tab)
{
    closeOverlays();

    if (tab == TAB_SETTINGS) {
        inkhud->openMenu();
        return;
    }

    // Chats always opens on its list. A new message or a channel tapped in Channels opens a thread instead.
    if (tab == TAB_CHATS)
        ChatsApplet::showList();

    showUserApplet(appletName(tab));
}

bool InkHUD::NavBarApplet::onTouchPoint(uint16_t x, uint16_t y, bool longPress)
{
    Tile *t = getTile();
    if (!t)
        return false;

    if (x < t->getLeft() || y < t->getTop() || x >= t->getLeft() + t->getWidth() || y >= t->getTop() + t->getHeight())
        return false;

    // The logo, pairing and tips screens cover the bar
    for (SystemApplet *sa : inkhud->systemApplets) {
        if (sa != this && sa->isForeground() && sa->lockRendering)
            return false;
    }

    // A long press on the bar does nothing, rather than opening the menu underneath
    if (longPress)
        return true;

    const uint32_t pos = ((uint32_t)(x - t->getLeft()) * CELL_TOTAL) / t->getWidth();
    uint8_t tab = 0;
    while (tab + 1 < TAB_COUNT && pos >= CELL_START[tab + 1])
        tab++;

    select((Tab)tab);
    return true;
}

#endif
