#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(INKHUD_NAV_BAR)

#include "./HomeApplet.h"

#include "MessageStore.h"
#include "airtime.h"
#include "gps/RTC.h"
#include "main.h"
#include "mesh/NodeDB.h"
#include "modules/ExternalNotificationModule.h"

#include <algorithm>
using namespace NicheGraphics;

void InkHUD::HomeApplet::onActivate()
{
    textMessageObserver.observe(textMessageModule);
    powerStatusObserver.observe(&powerStatus->onNewStatus);
}

void InkHUD::HomeApplet::onDeactivate()
{
    textMessageObserver.unobserve(textMessageModule);
    powerStatusObserver.unobserve(&powerStatus->onNewStatus);
}

int InkHUD::HomeApplet::onReceiveTextMessage(const meshtastic_MeshPacket *p)
{
    if (isForeground())
        requestUpdate();

    return 0;
}

// Battery changes by a few mV all the time; only redraw when what we print would differ
int InkHUD::HomeApplet::onPowerStatusUpdate(const meshtastic::Status *status)
{
    const meshtastic::PowerStatus *power = (const meshtastic::PowerStatus *)status;
    const uint8_t soc = std::min<uint8_t>(((power->getBatteryChargePercent() + 5) / 10) * 10, 100);
    const bool changed = soc != shownSoc || power->getHasUSB() != shownUsb || power->getIsCharging() != shownCharging;

    shownSoc = soc;
    shownUsb = power->getHasUSB();
    shownCharging = power->getIsCharging();

    if (changed && isForeground())
        requestUpdate();

    return 0;
}

bool InkHUD::HomeApplet::onLocalTouch(int16_t, int16_t y, bool longPress)
{
    if (longPress || y < alertsTop || y >= alertsBottom || !externalNotificationModule ||
        !moduleConfig.external_notification.enabled)
        return false;

    const bool mute = !externalNotificationModule->getMute();
    externalNotificationModule->setMute(mute);
    if (mute)
        externalNotificationModule->stopNow();
    requestUpdate(Drivers::EInk::UpdateTypes::FAST);
    return true;
}

void InkHUD::HomeApplet::onRender(bool full)
{
    constexpr int16_t PAD = 4;
    constexpr int16_t ROW_GAP = 5;
    const uint16_t textWidth = width() - 2 * PAD;

    drawHeader("Home");
    int16_t y = getHeaderHeight() + 5;

    setFont(fontMedium);
    printAt(PAD, y, fitText(parse(owner.long_name), textWidth));
    y += fontMedium.lineHeight() + 2;

    setFont(fontSmall);
    printAt(PAD, y, fitText(parse(owner.short_name) + "  " + hexifyNodeNum(nodeDB->getNodeNum()), textWidth));
    y += fontSmall.lineHeight() + 6;
    drawDivider(y);
    y += 6;

    auto row = [&](const char *label, const std::string &value) {
        printAt(PAD, y, label);
        printAt(width() - PAD, y, value, RIGHT);
        y += fontSmall.lineHeight() + ROW_GAP;
    };

    row("Nodes", std::to_string(nodeDB->getNumOnlineMeshNodes()) + " online / " + std::to_string(nodeDB->getNumMeshNodes()));

    std::string battery = "No battery";
    if (powerStatus->getHasBattery()) {
        const uint8_t soc = std::min<uint8_t>(((powerStatus->getBatteryChargePercent() + 5) / 10) * 10, 100);
        battery = std::to_string(soc) + "%";
        if (powerStatus->getIsCharging())
            battery += " charging";
    } else if (powerStatus->getHasUSB()) {
        battery = "USB power";
    }
    row("Battery", battery);

    char airtime[32] = "";
    if (airTime)
        snprintf(airtime, sizeof(airtime), "%.0f%% busy, %.0f%% TX", airTime->channelUtilizationPercent(),
                 airTime->utilizationTXPercent());
    row("Airtime", airtime);

    const std::string now = getTimeString();
    row("Time", now.empty() ? "--:--" : now);

    alertsTop = y;
    const char *alerts = !externalNotificationModule || !moduleConfig.external_notification.enabled ? "Off"
                         : externalNotificationModule->getMute()                                    ? "Muted (tap)"
                                                                                                    : "On (tap)";
    row("Alerts", alerts);
    alertsBottom = y;

    y += 1;
    drawDivider(y);
    y += 6;

    printAt(PAD, y, "Latest message");
    y += fontSmall.lineHeight() + 4;

    const StoredMessage *latest = nullptr;
    const auto &stored = messageStore.getLiveMessages();
    for (auto it = stored.rbegin(); it != stored.rend(); ++it) {
        if (messageStore.isMessageVisible(*it)) {
            latest = &*it;
            break;
        }
    }

    if (!latest) {
        printAt(PAD, y, "Nothing received yet");
        return;
    }

    std::string info = senderName(latest->sender) + " - ";
    info += latest->type == MessageType::DM_TO_US ? std::string("DM") : parse(channelTitle(latest->channelIndex));
    const std::string when = getTimeString(latest->timestamp);
    if (!when.empty())
        info += " - " + when;
    printAt(PAD, y, fitText(info, textWidth));
    y += fontSmall.lineHeight() + 4;

    setFont(fontMedium);
    const int16_t room = std::min<int16_t>(height() - y, 5 * fontMedium.lineHeight());
    if (room >= fontMedium.lineHeight()) {
        setCrop(0, y, width(), room);
        printWrapped(PAD, y, textWidth, parse(std::string(MessageStore::getText(*latest))));
        resetCrop();
    }
}

#endif
