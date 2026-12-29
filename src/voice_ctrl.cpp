/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - OpenVoiceCommand: knob controls from C
 *
 *  A spoken "volume up" or "power down" does what a turn of the knob on
 *  that control does, with the same limits, message and speech.
 */

#include <cstdio>
#include <string>

#include "controls.h"

extern "C" void voice_ctrl_apply(cfg_ctrl_t ctrl, int32_t diff, char *out, size_t size) {
    std::string msg(64, '\0');

    controls_encoder_update(ctrl, diff, msg);
    snprintf(out, size, "%s", msg.c_str());
}
