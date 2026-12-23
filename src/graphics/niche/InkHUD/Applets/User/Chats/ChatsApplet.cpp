#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

#include "./ChatsApplet.h"

#include "gps/RTC.h"
#include "mesh/Channels.h"
#include "mesh/NodeDB.h"

#include "graphics/niche/InkHUD/Applets/User/ThreadedMessage/ThreadedMessageApplet.h"

#include <algorithm>

using namespace NicheGraphics;

InkHUD::ChatsApplet *InkHUD::ChatsApplet::instance = nullptr;

InkHUD::ChatsApplet::ChatsApplet() : SinglePortModule("ChatsApplet", meshtastic_PortNum_TEXT_MESSAGE_APP)
{
    instance = this;
}

void InkHUD::ChatsApplet::onActivate()
{
    loopbackOk = true; // Also see the broadcasts this node sends
    setInputsSubscribed(NAV_UP | NAV_DOWN, true);
}

void InkHUD::ChatsApplet::onDeactivate()
{
    loopbackOk = false;
    setInputsSubscribed(NAV_UP | NAV_DOWN, false);
}

void InkHUD::ChatsApplet::showList()
{
    if (instance)
        instance->openList();
}

void InkHUD::ChatsApplet::openChannelThread(uint8_t index)
{
    if (instance)
        instance->openThread(false, index, 0);
}

void InkHUD::ChatsApplet::openList()
{
    view = View::LIST;
    listScroll = 0;
    if (isForeground())
        requestUpdate(Drivers::EInk::UpdateTypes::FAST);
}

void InkHUD::ChatsApplet::openThread(bool direct, uint8_t channel, NodeNum peer)
{
    view = View::THREAD;
    threadDirect = direct;
    threadChannel = channel;
    threadPeer = peer;
    threadScroll = 0;
    if (isForeground())
        requestUpdate(Drivers::EInk::UpdateTypes::FAST);
}

NodeNum InkHUD::ChatsApplet::peerOf(const StoredMessage &m)
{
    return m.sender == nodeDB->getNodeNum() ? m.dest : m.sender;
}

// Channels that are switched on, then everyone who sent us a direct message
// Newest first. Channels without any messages come last.
std::vector<InkHUD::ChatsApplet::Conversation> InkHUD::ChatsApplet::conversations()
{
    std::vector<Conversation> list;

    for (uint8_t ch : enabledChannels())
        list.push_back({false, ch, 0, NO_MESSAGE});

    const auto &stored = messageStore.getLiveMessages();
    for (size_t i = 0; i < stored.size(); i++) {
        const StoredMessage &m = stored[i];
        if (!messageStore.isMessageVisible(m))
            continue;

        const bool direct = m.type == MessageType::DM_TO_US;
        const NodeNum peer = direct ? peerOf(m) : 0;

        Conversation *match = nullptr;
        for (Conversation &c : list) {
            if (c.direct == direct && (direct ? c.peer == peer : c.channel == m.channelIndex)) {
                match = &c;
                break;
            }
        }

        if (match)
            match->newest = i; // Later messages come later in the store
        else if (direct)
            list.push_back({true, 0, peer, i});
    }

    std::stable_sort(list.begin(), list.end(), [](const Conversation &a, const Conversation &b) {
        const bool aHas = a.newest != NO_MESSAGE;
        const bool bHas = b.newest != NO_MESSAGE;
        return aHas != bHas ? aHas : (aHas && a.newest > b.newest);
    });

    return list;
}

std::string InkHUD::ChatsApplet::conversationTitle(const Conversation &c)
{
    return c.direct ? "@" + peerTitle(c.peer) : "#" + parse(channelTitle(c.channel));
}

size_t InkHUD::ChatsApplet::visibleRows()
{
    const int16_t room = height() - getHeaderHeight();
    return room > ROW_H ? room / ROW_H : 1;
}

bool InkHUD::ChatsApplet::inThread(const StoredMessage &m) const
{
    if (!messageStore.isMessageVisible(m))
        return false;

    if (threadDirect)
        return m.type == MessageType::DM_TO_US && peerOf(m) == threadPeer;

    return m.type == MessageType::BROADCAST && m.channelIndex == threadChannel;
}

size_t InkHUD::ChatsApplet::countThreadMessages() const
{
    size_t count = 0;
    for (const StoredMessage &m : messageStore.getLiveMessages()) {
        if (inThread(m))
            count++;
    }
    return count;
}

void InkHUD::ChatsApplet::scrollList(int rows)
{
    const size_t count = conversations().size();
    const size_t shown = visibleRows();
    const size_t limit = count > shown ? count - shown : 0;
    const size_t next = (size_t)std::clamp<int>((int)listScroll + rows, 0, (int)limit);
    if (next == listScroll)
        return;

    listScroll = next;
    requestUpdate(Drivers::EInk::UpdateTypes::FAST);
}

void InkHUD::ChatsApplet::scrollThread(int delta)
{
    const size_t count = countThreadMessages();
    const size_t limit = count ? count - 1 : 0;
    const size_t next = (size_t)std::clamp<int>((int)threadScroll + delta, 0, (int)limit);
    if (next == threadScroll)
        return;

    threadScroll = next;
    requestUpdate(Drivers::EInk::UpdateTypes::FAST);
}

void InkHUD::ChatsApplet::onNavUp()
{
    if (view == View::LIST)
        scrollList(-1);
    else
        scrollThread(1);
}

void InkHUD::ChatsApplet::onNavDown()
{
    if (view == View::LIST)
        scrollList(1);
    else
        scrollThread(-1);
}

ProcessMessage InkHUD::ChatsApplet::handleReceived(const meshtastic_MeshPacket &mp)
{
    if (!isActive())
        return ProcessMessage::CONTINUE;

    // Channels with their own ThreadedMessageApplet store their broadcasts there
    const bool direct = !isBroadcast(mp.to);
    if (!direct && !ThreadedMessageApplet::isChannelHandled(mp.channel) && !messageStore.tryAddFromPacket(mp))
        return ProcessMessage::CONTINUE;

    const bool mine = getFrom(&mp) == nodeDB->getNodeNum();
    const NodeNum peer = direct ? (mine ? mp.to : getFrom(&mp)) : 0;

    if (view == View::THREAD && threadDirect == direct && (direct ? threadPeer == peer : threadChannel == mp.channel))
        threadScroll = 0;

    if (!mine) {
        // If the new message brings us to the front, it should be the one on screen
        if (!isForeground())
            openThread(direct, mp.channel, peer);
        requestAutoshow();
    }

    requestUpdate();
    return ProcessMessage::CONTINUE;
}

// A message in the thread on screen doesn't need a banner on top of it
bool InkHUD::ChatsApplet::approveNotification(Notification &n)
{
    if (view != View::THREAD)
        return true;

    if (n.type == Notification::Type::NOTIFICATION_MESSAGE_BROADCAST)
        return threadDirect || n.getChannel() != threadChannel;

    if (n.type == Notification::Type::NOTIFICATION_MESSAGE_DIRECT)
        return !threadDirect || n.getSender() != threadPeer;

    return true;
}

bool InkHUD::ChatsApplet::onLocalTouch(int16_t x, int16_t y, bool longPress)
{
    if (longPress)
        return false;

    return view == View::LIST ? touchList(x, y) : touchThread(x, y);
}

bool InkHUD::ChatsApplet::touchList(int16_t x, int16_t y)
{
    if (y < getHeaderHeight())
        return false;

    const size_t row = (y - getHeaderHeight()) / ROW_H;
    if (row >= visibleRows())
        return false;

    const std::vector<Conversation> list = conversations();
    const size_t index = listScroll + row;
    if (index >= list.size())
        return false;

    openThread(list[index].direct, list[index].channel, list[index].peer);
    return true;
}

bool InkHUD::ChatsApplet::touchThread(int16_t x, int16_t y)
{
    if (y < getHeaderHeight()) {
        openList();
        return true;
    }

    if (x >= width() - SCROLL_ZONE_W) {
        if (y < getHeaderHeight() + SCROLL_ZONE_H) {
            scrollThread(1); // Older
            return true;
        }
        if (y >= height() - SCROLL_ZONE_H) {
            scrollThread(-1); // Newer
            return true;
        }
    }

    return false;
}

void InkHUD::ChatsApplet::onRender(bool full)
{
    if (view == View::LIST)
        drawList();
    else
        drawThread();
}

// What a row of the list shows under the name
std::string InkHUD::ChatsApplet::preview(const Conversation &c, const StoredMessage *last)
{
    if (!last)
        return "No messages yet";

    std::string text = parse(std::string(MessageStore::getText(*last)));
    std::replace(text.begin(), text.end(), '\n', ' ');
    std::replace(text.begin(), text.end(), '\r', ' ');

    // In a direct conversation only our own messages need the name
    if (c.direct && last->sender != nodeDB->getNodeNum())
        return text;

    return senderName(last->sender) + ": " + text;
}

void InkHUD::ChatsApplet::drawList()
{
    constexpr int16_t PAD = 4;
    constexpr int16_t TIME_PAD = 12; // Keeps the time clear of the scroll arrows

    drawHeader("Chats");

    const std::vector<Conversation> list = conversations();
    const auto &stored = messageStore.getLiveMessages();
    const size_t rows = visibleRows();
    if (listScroll + rows > list.size())
        listScroll = list.size() > rows ? list.size() - rows : 0;

    int16_t y = getHeaderHeight();
    for (size_t i = listScroll; i < list.size() && i < listScroll + rows; i++, y += ROW_H) {
        const Conversation &c = list[i];
        const StoredMessage *last = c.newest == NO_MESSAGE ? nullptr : &stored[c.newest];

        setFont(fontSmall);
        uint16_t timeW = 0;
        if (last) {
            const std::string when = getTimeString(last->timestamp);
            timeW = getTextWidth(when);
            printAt(width() - TIME_PAD, y + 6, when, RIGHT);
        }

        setFont(fontMedium);
        printAt(PAD, y + 4, fitText(conversationTitle(c), width() - PAD - TIME_PAD - timeW - 6));

        setFont(fontSmall);
        printAt(PAD, y + 4 + fontMedium.lineHeight() + 4, fitText(preview(c, last), width() - 2 * PAD));
        drawDivider(y + ROW_H - 1);
    }

    drawScrollHints(listScroll > 0, listScroll + rows < list.size());
}

// Same layout as ThreadedMessageApplet: newest at the bottom, each message under its sender and time
void InkHUD::ChatsApplet::drawThread()
{
    const Conversation c{threadDirect, threadChannel, threadPeer, NO_MESSAGE};
    drawHeader("< " + fitText(conversationTitle(c), width() - 48 - getTextWidth("< ")));

    const int16_t dividerY = getHeaderHeight() - 1;
    setCrop(0, dividerY + 2, width(), height() - (dividerY + 2));

    constexpr int16_t msgL = 2;
    const int16_t msgR = (width() - 1) - 2;
    const uint16_t msgW = (msgR - msgL) + 1;
    int16_t msgB = height() - 1;

    const auto &stored = messageStore.getLiveMessages();
    int msgIdx = (int)stored.size() - 1;
    const size_t total = countThreadMessages();
    threadScroll = std::min(threadScroll, total ? total - 1 : 0);
    size_t skipped = 0;
    size_t drawn = 0;
    int16_t contentTop = msgB;

    while (msgB >= (0 - fontSmall.lineHeight()) && msgIdx >= 0) {
        const StoredMessage &m = stored[msgIdx];
        if (!inThread(m)) {
            msgIdx--;
            continue;
        }
        if (skipped < threadScroll) {
            skipped++;
            msgIdx--;
            continue;
        }
        drawn++;

        const bool outgoing = m.sender == nodeDB->getNodeNum();
        const std::string body = parse(std::string(MessageStore::getText(m)));

        setFont(fontMedium);
        const int16_t dotsB = msgB;
        const uint16_t bodyH = getWrappedTextHeight(msgL, msgW, body);
        const int16_t bodyT = msgB - bodyH;
        if (outgoing && getTextWidth(body) < width())
            printAt(msgR, bodyT, body, RIGHT);
        else
            printWrapped(msgL, bodyT, msgW, body);
        msgB -= bodyH;
        msgB -= fontMedium.lineHeight() * 0.2;

        setFont(fontSmall);
        std::string info = senderName(m.sender);
        const std::string when = getTimeString(m.timestamp);
        if (!when.empty())
            info += " - " + when;

        const HorizontalAlignment align = outgoing ? RIGHT : LEFT;
        printAt(outgoing ? msgR : msgL, msgB, info, align, BOTTOM);
        printAt(outgoing ? msgR - 1 : msgL + 1, msgB, info, align, BOTTOM);

        const int16_t divY = msgB;
        const int16_t underline = getTextWidth(info) + fontSmall.lineHeight() / 2;
        for (int16_t x = outgoing ? msgR - underline : msgL; x <= (outgoing ? msgR : underline); x += 2)
            drawPixel(x, divY, BLACK);

        msgB -= fontSmall.lineHeight();
        contentTop = msgB;

        for (int16_t y = msgB; y < dotsB; y++)
            drawPixel(outgoing ? width() - 1 : 0, y, BLACK);

        msgB -= fontSmall.lineHeight() * 0.5;
        msgIdx--;
    }

    hatchRegion(0, dividerY + 1, width(), fontSmall.lineHeight() / 3, 2, WHITE);
    resetCrop();

    if (total == 0)
        printAt(X(0.5), Y(0.5), "No messages yet", CENTER, MIDDLE);

    const bool older = total > threadScroll + drawn;
    const bool cutOff = drawn > 0 && contentTop < dividerY + 2;
    drawScrollHints((threadScroll + 1 < total) && (older || cutOff), threadScroll > 0);
}

#endif
