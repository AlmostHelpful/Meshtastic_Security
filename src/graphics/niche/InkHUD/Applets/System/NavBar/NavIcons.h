#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

/*

Small icons for the navigation bar and the channel list, drawn with GFX primitives.
Each icon is centred on (cx, cy) and fits in a box of about 22 px.
fg is the ink colour, bg the paper colour: swap them to draw on an inverted background.

*/

#pragma once

#include "configuration.h"

#include "graphics/niche/InkHUD/Applet.h"

namespace NicheGraphics::InkHUD::NavIcons
{

inline void drawHome(Applet &a, int16_t cx, int16_t cy, uint16_t fg, uint16_t bg)
{
    a.fillTriangle(cx, cy - 10, cx - 10, cy - 1, cx + 10, cy - 1, fg);
    a.fillRect(cx - 7, cy - 1, 15, 10, fg);
    a.fillRect(cx - 2, cy + 3, 5, 7, bg);
}

inline void drawNodes(Applet &a, int16_t cx, int16_t cy, uint16_t fg)
{
    for (int16_t d = 0; d < 2; d++) {
        a.drawLine(cx + d, cy - 7, cx - 8 + d, cy + 6, fg);
        a.drawLine(cx + d, cy - 7, cx + 8 + d, cy + 6, fg);
        a.drawLine(cx - 8, cy + 6 + d, cx + 8, cy + 6 + d, fg);
    }
    a.fillCircle(cx, cy - 7, 3, fg);
    a.fillCircle(cx - 8, cy + 6, 3, fg);
    a.fillCircle(cx + 8, cy + 6, 3, fg);
}

inline void drawChannels(Applet &a, int16_t cx, int16_t cy, uint16_t fg)
{
    a.fillRect(cx - 4, cy - 9, 2, 19, fg);
    a.fillRect(cx + 2, cy - 9, 2, 19, fg);
    a.fillRect(cx - 9, cy - 4, 19, 2, fg);
    a.fillRect(cx - 9, cy + 2, 19, 2, fg);
}

inline void drawChats(Applet &a, int16_t cx, int16_t cy, uint16_t fg, uint16_t bg)
{
    a.fillRoundRect(cx - 10, cy - 9, 21, 15, 3, fg);
    a.fillTriangle(cx - 7, cy + 5, cx - 1, cy + 5, cx - 7, cy + 10, fg);
    a.fillRect(cx - 6, cy - 5, 13, 2, bg);
    a.fillRect(cx - 6, cy - 1, 9, 2, bg);
}

// A cog of outer radius r. Teeth are 3 px squares from r >= 9, single pixels below that.
inline void drawCog(Applet &a, int16_t cx, int16_t cy, int16_t r, uint16_t fg, uint16_t bg)
{
    static constexpr int16_t DX[8] = {1000, 707, 0, -707, -1000, -707, 0, 707};
    static constexpr int16_t DY[8] = {0, 707, 1000, 707, 0, -707, -1000, -707};

    const int16_t tooth = r >= 9 ? 1 : 0;
    const int16_t body = r - 2 * tooth - 1;
    const int16_t hole = r * 3 / 11;
    const int32_t reach = body + tooth + 1;

    a.fillCircle(cx, cy, body, fg);
    for (uint8_t i = 0; i < 8; i++) {
        const int16_t px = cx + (int16_t)((reach * DX[i]) / 1000);
        const int16_t py = cy + (int16_t)((reach * DY[i]) / 1000);
        a.fillRect(px - tooth, py - tooth, 2 * tooth + 1, 2 * tooth + 1, fg);
    }
    a.fillCircle(cx, cy, hole, bg);
}

inline void drawBell(Applet &a, int16_t cx, int16_t cy, uint16_t fg)
{
    a.fillCircle(cx, cy - 2, 5, fg);
    a.fillRect(cx - 5, cy - 2, 11, 6, fg);
    a.fillTriangle(cx - 5, cy + 1, cx + 5, cy + 1, cx - 7, cy + 4, fg);
    a.fillTriangle(cx + 5, cy + 1, cx + 7, cy + 4, cx - 7, cy + 4, fg);
    a.fillRect(cx - 7, cy + 4, 15, 2, fg);
    a.fillCircle(cx, cy + 7, 1, fg);
    a.fillRect(cx - 1, cy - 9, 3, 2, fg);
}

// The bell crossed by a diagonal line with a paper-coloured margin on both sides
inline void drawBellMuted(Applet &a, int16_t cx, int16_t cy, uint16_t fg, uint16_t bg)
{
    drawBell(a, cx, cy, fg);
    for (int16_t d = -1; d <= 1; d++)
        a.drawLine(cx - 8 + d, cy - 9, cx + 8 + d, cy + 9, bg);
    a.drawLine(cx - 8, cy - 9, cx + 8, cy + 9, fg);
}

} // namespace NicheGraphics::InkHUD::NavIcons

#endif
