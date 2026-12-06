/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - Bluetooth window
 */

#pragma once

#include "dialog.h"

#ifdef __cplusplus
extern "C" {
#endif

extern dialog_t *dialog_bt;

/* Spoken commands (voice_cmd.c) acting on the open window, as its
 * buttons do. False when the window is not open. */
typedef enum {
    DIALOG_BT_SCAN,
    DIALOG_BT_CONNECT,          /* the highlighted device, if not connected */
    DIALOG_BT_DISCONNECT,       /* the highlighted device, if connected */
    DIALOG_BT_FORGET,           /* the highlighted device */
    DIALOG_BT_NEXT,             /* highlight the next device */
    DIALOG_BT_PREV,             /* highlight the one before */
} dialog_bt_voice_t;

bool dialog_bt_voice(dialog_bt_voice_t what);

#ifdef __cplusplus
}
#endif
