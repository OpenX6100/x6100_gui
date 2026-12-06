/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Xiegu X6100 LVGL GUI
 *
 *  Copyright (c) 2022-2023 Belousov Oleg aka R1CBU
 */

#pragma once

// Plain settings enums shared by UI/service code and the cfg parameter layer.
// Kept free of any params/ dependency so headers such as styles.h / display.h
// can expose these types without pulling the legacy params module.

typedef enum {
    BUTTONS_DARK = 0,
    BUTTONS_LIGHT,
    BUTTONS_TEMPORARILY
} buttons_light_t;

typedef enum {
    ACTION_NONE = 0,
    ACTION_SCREENSHOT,
    ACTION_RECORDER,
    ACTION_MUTE,
    ACTION_STEP_UP,
    ACTION_STEP_DOWN,
    ACTION_VOICE_MODE,
    ACTION_BAT_INFO,
    ACTION_NR_TOGGLE,
    ACTION_NB_TOGGLE,
    /* Saved on the card (hand mic F1/F2), so written out: never change them */
    ACTION_PRE_TOGGLE = 10,
    ACTION_ATT_TOGGLE = 11,

    /* Saved on the card too: a fixed value, clear of the list above. */
    ACTION_VOICE_CMD = 50,

    /* The ACTION_APP_* values are saved on the card (long-press keys), so
     * each is written out and never reused or changed; a new app takes
     * the next free number. 109 WeFax, 110 NavTex, 111 SSTV (Murus),
     * 112 JS8, 117 Channels, 118 JTTY, 119 DSC are taken. */
    ACTION_APP_RTTY = 100,
    ACTION_APP_FT8,
    ACTION_APP_SWRSCAN,
    ACTION_APP_GPS,
    ACTION_APP_SETTINGS,
    ACTION_APP_RECORDER,
    ACTION_APP_QTH,
    ACTION_APP_CALLSIGN,
    ACTION_APP_WIFI,
    /* The apps on their way in, with their fixed numbers (#283): each one's
     * line below its name, so they can be merged in any order. */
    /* WeFax */
    ACTION_APP_WEFAX = 109,
    /* NavTex */
    ACTION_APP_NAVTEX = 110,
    /* SSTV */
    ACTION_APP_SSTV = 111,
    /* JS8 */
    /* JS8 opens from the APP menu only, not as a long-press action (#283),
     * so its number is never stored. */
    ACTION_APP_JS8 = 112,
    /* WSPR */
    ACTION_APP_WSPR = 113,
    /* PSK31 */
    ACTION_APP_PSK = 114,
    /* Olivia */
    ACTION_APP_OLIVIA = 115,
    ACTION_APP_BT = 116,
    /* Channels: Hany's Channel List, also without the hand mic's V/M key */
    ACTION_APP_CHANNELS = 117,
    /* JTTY: APP menu only, not a long-press action */
    ACTION_APP_JTTY = 118,
    /* DSC: APP menu only, not a long-press action */
    ACTION_APP_DSC = 119,
} press_action_t;

typedef enum {
    FREQ_ACCEL_NONE = 0,
    FREQ_ACCEL_LITE,
    FREQ_ACCEL_STRONG,
} freq_accel_t;

/* Themes */
typedef enum {
    THEME_SIMPLE,
    THEME_BLACK,
    THEME_FLAT,
} themes_t;

/* Meter Color */
typedef enum {
    METER_GRAY,
    METER_COLORED,
} meter_color_t;

/* SWR Color */
typedef enum {
    SWR_GRAY,
    SWR_COLORED,
} swr_color_t;

/* Clock view */
typedef enum {
    CLOCK_TIME_ALLWAYS = 0,
    CLOCK_TIME_POWER,
    CLOCK_POWER_ALLWAYS
} clock_view_t;

/* Voice */
#define VOICES_NUM 4

typedef enum {
    VOICE_OFF = 0,
    VOICE_LCD,
    VOICE_ALWAYS
} voice_mode_t;

/* OpenVoiceCommand: the microphone that hears a command (voice_cmd_mic) */
typedef enum {
    VOICE_CMD_MIC_BUILTIN = 0,
    VOICE_CMD_MIC_HAND,
} voice_cmd_mic_t;

/* OpenVoiceCommand: when the recogniser loads (voice_cmd_load) */
typedef enum {
    VOICE_CMD_LOAD_AT_KEY = 0,      /* the first press of the command key */
    VOICE_CMD_LOAD_AT_START,        /* when the radio starts */
} voice_cmd_load_t;
