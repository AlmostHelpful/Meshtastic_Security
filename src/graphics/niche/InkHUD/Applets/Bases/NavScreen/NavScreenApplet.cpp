#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

#include "./NavScreenApplet.h"

#include "mesh/Channels.h"
#include "mesh/NodeDB.h"

using namespace NicheGraphics;

// Touch positions arrive in display coordinates
bool InkHUD::NavScreenApplet::onTouchPoint(uint16_t x, uint16_t y, bool longPress)
{
    Tile *tile = getTile();
    if (!tile)
        return false;

    const int16_t localX = (int16_t)x - tile->getLeft();
    const int16_t localY = (int16_t)y - tile->getTop();
    if (localX < 0 || localY < 0 || localX >= width() || localY >= height())
        return false;

    // A tap that hits nothing is still consumed. Otherwise it would switch to the next applet.
    // A long press that hits nothing keeps its usual job of opening the menu.
    return onLocalTouch(localX, localY, longPress) || !longPress;
}

std::string InkHUD::NavScreenApplet::senderName(NodeNum node)
{
    if (node == nodeDB->getNodeNum())
        return "Me";

    meshtastic_NodeInfoLite *info = nodeDB->getMeshNode(node);
    return info ? parseShortName(info) : hexifyNodeNum(node);
}

std::string InkHUD::NavScreenApplet::peerTitle(NodeNum node)
{
    meshtastic_NodeInfoLite *info = nodeDB->getMeshNode(node);
    if (!info)
        return hexifyNodeNum(node);

    if (nodeInfoLiteHasUser(info)) {
        const std::string longName = parse(info->long_name);
        if (!longName.empty() && isPrintable(longName))
            return longName;
    }

    return parseShortName(info);
}

std::string InkHUD::NavScreenApplet::fitText(const std::string &text, uint16_t maxWidth)
{
    // A row never holds more than this, so don't measure the rest of a long message
    constexpr size_t MAX_MEASURED = 96;

    std::string cut = text.substr(0, MAX_MEASURED);
    if (cut.size() == text.size() && getTextWidth(cut) <= maxWidth)
        return cut;

    while (!cut.empty() && getTextWidth(cut + "..") > maxWidth)
        cut.pop_back();

    return cut.empty() ? std::string() : cut + "..";
}

void InkHUD::NavScreenApplet::drawDivider(int16_t y)
{
    for (int16_t x = 0; x < width(); x += 2)
        drawPixel(x, y, BLACK);
}

std::string InkHUD::NavScreenApplet::channelTitle(uint8_t channel)
{
    if (channel >= MAX_NUM_CHANNELS)
        return "Channel " + std::to_string(channel);

    return channels.isDefaultChannel(channel) ? std::string("Public") : std::string(channels.getName(channel));
}

std::vector<uint8_t> InkHUD::NavScreenApplet::enabledChannels()
{
    std::vector<uint8_t> list;
    for (uint8_t ch = 0; ch < MAX_NUM_CHANNELS; ch++) {
        if (channels.getByIndex(ch).role != meshtastic_Channel_Role_DISABLED)
            list.push_back(ch);
    }
    return list;
}

#endif
