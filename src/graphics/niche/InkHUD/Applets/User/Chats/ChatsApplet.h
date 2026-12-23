#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

/*

Conversations, newest first: every enabled channel, and every person who sent us a direct message.
Tapping a row opens its thread. Tapping the header of a thread, or the Chats tab, goes back to the list.

Broadcasts on channels without a ThreadedMessageApplet of their own are stored here,
so every channel has a history. Direct messages are stored by InkHUD::Events.

*/

#pragma once

#include "configuration.h"

#include "MessageStore.h"
#include "graphics/niche/InkHUD/Applets/Bases/NavScreen/NavScreenApplet.h"

#include "modules/TextMessageModule.h"

#include <vector>

namespace NicheGraphics::InkHUD
{

class ChatsApplet : public NavScreenApplet, public SinglePortModule
{
  public:
    ChatsApplet();

    void onRender(bool full) override;
    void onActivate() override;
    void onDeactivate() override;
    void onNavUp() override;
    void onNavDown() override;
    ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override;
    bool approveNotification(Notification &n) override;

    static void showList();                       // The next render shows the list of conversations
    static void openChannelThread(uint8_t index); // The next render shows the thread of a channel

  protected:
    bool onLocalTouch(int16_t x, int16_t y, bool longPress) override;

  private:
    enum class View : uint8_t { LIST, THREAD };

    struct Conversation {
        bool direct;     // A person, otherwise a channel
        uint8_t channel; // Channel index
        NodeNum peer;    // The other side of a direct conversation
        size_t newest;   // Position of the latest message in the message store, or NO_MESSAGE
    };

    static constexpr size_t NO_MESSAGE = SIZE_MAX;
    static constexpr int16_t ROW_H = 43;         // Height of a row in the list
    static constexpr int16_t SCROLL_ZONE_W = 32; // Touch strip along the right edge, which scrolls
    static constexpr int16_t SCROLL_ZONE_H = 80; // Height of the thread scroll zones

    static ChatsApplet *instance;

    void openList();
    void openThread(bool direct, uint8_t channel, NodeNum peer);

    std::vector<Conversation> conversations();
    std::string conversationTitle(const Conversation &c);
    std::string preview(const Conversation &c, const StoredMessage *last);
    size_t visibleRows();
    void scrollList(int rows);

    bool inThread(const StoredMessage &m) const;
    size_t countThreadMessages() const;
    void scrollThread(int delta);
    static NodeNum peerOf(const StoredMessage &m);

    void drawList();
    void drawThread();

    bool touchList(int16_t x, int16_t y);
    bool touchThread(int16_t x, int16_t y);

    View view = View::LIST;
    bool threadDirect = false;
    uint8_t threadChannel = 0;
    NodeNum threadPeer = 0;
    size_t listScroll = 0;   // Conversations above the first row shown
    size_t threadScroll = 0; // Newest messages skipped, to show older ones
};

} // namespace NicheGraphics::InkHUD

#endif
