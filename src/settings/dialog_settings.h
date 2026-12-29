/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Xiegu X6100 LVGL GUI
 *
 *  Copyright (c) 2022-2023 Belousov Oleg aka R1CBU
 */

#pragma once

#ifdef __cplusplus

#include "../dialog.h"
#include "../helpers.h"

extern "C" {
#endif

extern dialog_t *dialog_settings;

/* Settings > Voice (OpenVoiceCommand's settings, help and commands): at
 * once when Settings is open, else when it opens next. */
void dialog_settings_show_voice(void);

#ifdef __cplusplus
}
#endif
