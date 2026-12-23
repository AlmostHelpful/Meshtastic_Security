#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

/*

The home screen: who we are, how the node is doing, and the latest message.

The numbers are as of the last redraw. A new message or a battery change redraws it
while it is showing, but the clock does not tick, as every refresh costs the e-ink display.

*/

#pragma once

#include "configuration.h"

#include "PowerStatus.h"
#include "graphics/niche/InkHUD/Applets/Bases/NavScreen/NavScreenApplet.h"
#include "modules/TextMessageModule.h"

namespace NicheGraphics::InkHUD
{

class HomeApplet : public NavScreenApplet
{
  public:
    void onRender(bool full) override;
    void onActivate() override;
    void onDeactivate() override;

  protected:
    int onReceiveTextMessage(const meshtastic_MeshPacket *p);
    int onPowerStatusUpdate(const meshtastic::Status *status);
    bool onLocalTouch(int16_t x, int16_t y, bool longPress) override;

    CallbackObserver<HomeApplet, const meshtastic_MeshPacket *> textMessageObserver =
        CallbackObserver<HomeApplet, const meshtastic_MeshPacket *>(this, &HomeApplet::onReceiveTextMessage);
    CallbackObserver<HomeApplet, const meshtastic::Status *> powerStatusObserver =
        CallbackObserver<HomeApplet, const meshtastic::Status *>(this, &HomeApplet::onPowerStatusUpdate);

    uint8_t shownSoc = 0xFF;
    bool shownUsb = false;
    bool shownCharging = false;
    int16_t alertsTop = -1;
    int16_t alertsBottom = -1;
};

} // namespace NicheGraphics::InkHUD

#endif
