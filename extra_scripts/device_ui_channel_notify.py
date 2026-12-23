#!/usr/bin/env python3
# trunk-ignore-all(ruff/F821)
# trunk-ignore-all(flake8/F821): For SConstruct imports
from pathlib import Path
import shutil

Import("env")

root = (
    Path(env.subst("$PROJECT_LIBDEPS_DIR"))
    / env.subst("$PIOENV")
    / "meshtastic-device-ui"
)
payload = Path(env.subst("$PROJECT_DIR")) / "extra_scripts" / "device_ui_channel_notify"


def patch(path, old, new):
    text = path.read_text(encoding="utf-8")
    if new in text:
        return
    if text.count(old) != 1:
        raise RuntimeError(f"device-ui channel notification patch mismatch: {path}")
    with path.open("w", encoding="utf-8", newline="\n") as output:
        output.write(text.replace(old, new, 1))


def copy_if_changed(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    if not target.exists() or source.read_bytes() != target.read_bytes():
        shutil.copyfile(source, target)


if not root.is_dir():
    raise RuntimeError(f"device-ui not installed at {root}")

headers = root / "include" / "graphics" / "view" / "TFT"
source = root / "source" / "graphics" / "TFT"
for name in ("ChannelNotifyBridge.h", "ChannelNotifyPanel.h"):
    copy_if_changed(payload / name, headers / name)
copy_if_changed(payload / "ChannelNotifyPanel.cpp", source / "ChannelNotifyPanel.cpp")

header = headers / "TFTView_320x240.h"
implementation = source / "TFTView_320x240.cpp"
keyboard = root / "source" / "input" / "I2CKeyboardInputDriver.cpp"

patch(
    header,
    "    void restoreActivePanelFocus(void);\n",
    "    void restoreActivePanelFocus(void);\n"
    "    static void channelNotifyEnter(lv_group_t *group, lv_obj_t *focus);\n"
    "    static void channelNotifyLeave(void);\n",
)
patch(
    implementation,
    '#include "graphics/view/TFT/DropdownKeyNavigation.h"\n',
    '#include "graphics/view/TFT/ChannelNotifyPanel.h"\n'
    '#include "graphics/view/TFT/DropdownKeyNavigation.h"\n',
)
patch(
    implementation,
    "void TFTView_320x240::restoreGroupFocus(lv_group_t *group, lv_obj_t *obj)\n",
    "void TFTView_320x240::channelNotifyEnter(lv_group_t *group, lv_obj_t *focus)\n"
    "{\n"
    "    THIS->restoreGroupFocus(group, focus);\n"
    "}\n\n"
    "void TFTView_320x240::channelNotifyLeave(void)\n"
    "{\n"
    "    THIS->restoreActivePanelFocus();\n"
    "}\n\n"
    "void TFTView_320x240::restoreGroupFocus(lv_group_t *group, lv_obj_t *obj)\n",
)
patch(
    implementation,
    "void TFTView_320x240::ui_events_init(void)\n{\n",
    "void TFTView_320x240::ui_events_init(void)\n{\n"
    "    ChannelNotifyPanel::setView({channelNotifyEnter, channelNotifyLeave});\n",
)
patch(
    implementation,
    "        updateGroupChannel(ch.index);\n    } else {\n"
    "        // display smaller button with just the channel number\n",
    "        ChannelNotifyPanel::attachCog(btn[ch.index], ch.index);\n"
    "        updateGroupChannel(ch.index);\n    } else {\n"
    "        ChannelNotifyPanel::detachCog(btn[ch.index]);\n"
    "        // display smaller button with just the channel number\n",
)
patch(
    implementation,
    "        if (lv_obj_get_child_count(btn[ch.index]) == 2) {\n"
    "            lv_obj_delete(lv_obj_get_child(btn[ch.index], 1));\n"
    "        }\n",
    "        while (lv_obj_get_child_count(btn[ch.index]) > 1) {\n"
    "            lv_obj_delete(lv_obj_get_child(btn[ch.index], 1));\n"
    "        }\n",
)
patch(
    implementation,
    "    lv_obj_t *bellImage = lv_obj_get_child(btn[chId], 2);\n",
    "    ChannelNotifyPanel::recolorCog(btn[chId]);\n"
    "    lv_obj_t *bellImage = lv_obj_get_child(btn[chId], 2);\n",
)
patch(
    keyboard,
    '#include "input/I2CKeyboardInputDriver.h"\n',
    '#include "input/I2CKeyboardInputDriver.h"\n'
    '#include "graphics/view/TFT/ChannelNotifyBridge.h"\n',
)
patch(
    keyboard,
    "void TDeckKeyboardInputDriver::readKeyboard(uint8_t address, lv_indev_t *indev, lv_indev_data_t *data)\n{\n",
    "void TDeckKeyboardInputDriver::readKeyboard(uint8_t address, lv_indev_t *indev, lv_indev_data_t *data)\n{\n"
    "    ChannelNotifyBridge::applyPendingKeyboardBacklight();\n",
)
print("*** device-ui per-channel notification panel enabled ***")
