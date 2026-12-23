#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

/*

Base class for the screens reached from the navigation bar: Home, Channels and Chats.
Holds the small text helpers they share.

*/

#pragma once

#include "configuration.h"

#include "graphics/niche/InkHUD/Applet.h"

#include <vector>

namespace NicheGraphics::InkHUD
{

class NavScreenApplet : public Applet
{
  public:
    bool onTouchPoint(uint16_t x, uint16_t y, bool longPress) override;

  protected:
    // Position is relative to the applet. Returns true if the touch was used
    virtual bool onLocalTouch(int16_t x, int16_t y, bool longPress) { return false; }

    std::string senderName(NodeNum node);                            // "Me", the short name, or !hex when unknown
    std::string peerTitle(NodeNum node);                             // The long name, else the short name, else !hex
    std::string fitText(const std::string &text, uint16_t maxWidth); // Shortened with ".." to fit, in the current font
    void drawDivider(int16_t y);                                     // Dotted line across the applet
    static std::string channelTitle(uint8_t channel);                // "Public" for the default channel, else its name
    static std::vector<uint8_t> enabledChannels();                   // Indices of the channels that are switched on
};

} // namespace NicheGraphics::InkHUD

#endif
