/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - OpenVoiceCommand: spoken commands
 *
 *  Pieces and threads:
 *
 *    UI thread     key action, listening state, the command table, and
 *                  carrying a command out
 *    DSP thread    audio_cb(): 16 kHz audio while listening, written to
 *                  the recogniser's stdin (never blocks: drops instead)
 *    reader        reads the recogniser's lines and hands them to the
 *                  UI thread through the scheduler
 *    ovcd          OpenVoiceCommand's recogniser, a separate program
 *                  (openvoicecommand/, GPL-3.0-or-later): it hears the
 *                  words and decides which command was said; here a
 *                  command is only its token, carried out on the radio
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE             /* pthread_timedjoin_np() (CMake sets it too) */
#endif

#include "voice_cmd.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <poll.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <pulse/simple.h>
#include <pulse/error.h>

#include "lvgl/lvgl.h"

#include "audio.h"
#include "cfg/cfg_api.h"
#include "cfg/encoder_bind_types.h"
#include "buttons.h"
#include "dialog.h"
#include "dialog_bt.h"
#include "display.h"
#include "dialog_ft8.h"
#include "bt_audio.h"
#include "bt_ctl.h"
#include "dsp.h"
#include "events.h"
#include "keyboard.h"
#include "adif_rec.h"
#include "lock_manager.h"
#include "cfg/memory.h"
#include "main_screen.h"
#include "msg.h"
#include "pubsub_ids.h"
#include "radio.h"
#include "meter.h"
#include "recorder.h"
#include "rtty.h"
#include "scheduler.h"
#include "settings_types.h"
#include "settings/dialog_settings.h"
#include "voice.h"
#include "wifi.h"

#include <ft8lib/constants.h>
#if __has_include("ft8/ft2.h")
#include "ft8/ft2.h"
#endif
/* The digital-mode windows, when this build has them (digi_window()). */
#if __has_include("dialog_jtty.h")
#include "dialog_jtty.h"
#define HAVE_JTTY 1
#endif
#if __has_include("dialog_psk.h")
#include "dialog_psk.h"
#define HAVE_PSK 1
#endif
#if __has_include("dialog_olivia.h")
#include "dialog_olivia.h"
#define HAVE_OLIVIA 1
#endif
#if __has_include("dialog_js8.h")
#include "dialog_js8.h"
#define HAVE_JS8 1
#endif
#if __has_include("dialog_wefax.h")
#define HAVE_WEFAX 1
#endif
#if __has_include("dialog_sstv.h")
#define HAVE_SSTV 1
#endif
#if __has_include("dialog_navtex.h")
#define HAVE_NAVTEX 1
#endif
#if __has_include("dialog_dsc.h")
#define HAVE_DSC 1
#endif
#if __has_include("dialog_channels.h")
#include "channels.h"
#include "dialog_channels.h"
#define HAVE_CHANNELS 1
#endif
#if __has_include("wspr_app.h")
#include "dialog_wspr.h"
#include "wspr_app.h"
#define HAVE_WSPR 1
#endif

/* The OpenVoiceCommand package: in the image, or on the card (which wins,
 * so a newer one can be tried without a new image). */
#define OVC_DIR_CARD    "/mnt/openvoicecommand"
#define OVC_DIR_IMAGE   "/usr/share/openvoicecommand"

#define RATE            16000
#define LISTEN_MS       6000    /* the longest we listen for one command */
#define ANSWER_WAIT_MS  4000    /* after the end: ovcd's answer */
#define IMIC_GAIN       30      /* built-in mic, when its setting is 0 */
#define FREQ_STEP_HZ    1000    /* "frequency up" / "frequency down" */

void voice_ctrl_apply(cfg_ctrl_t ctrl, int32_t diff, char *out, size_t size);   /* voice_ctrl.cpp */

typedef enum {
    V_NONE,             /* recogniser not started */
    V_LOADING,          /* started, model loading */
    V_READY,            /* waiting for the key */
    V_BEEP,             /* the start beep playing, microphone not open yet */
    V_LISTEN,           /* microphone open */
    V_FINAL,            /* microphone closed, last words on their way */
    V_FAILED            /* cannot run: see fail_text */
} vstate_t;

static vstate_t     state = V_NONE;
static unsigned     listen_gen;         /* each listening, so a late beep can tell it's stale */
static bool         listen_when_ready = false;
static char         fail_text[96];
static pid_t        child = -1;
static int          to_child = -1;
static int          from_child = -1;
static uint32_t     audio_sub = AUDIO_SUB_INVALID;
static atomic_bool  audio_on;
static atomic_int   audio_peak;         /* percent of full scale, this command */
static lv_timer_t  *timer = NULL;
static uint32_t     t_start;
static bool         window_open;        /* a dialog: MSG_DIALOG_START .. STOP */
static bool         heard_any;          /* words have come for this command */

/* ---- the commands ------------------------------------------------------- */

typedef ParamInt *(*const param_ref_t)(void);
typedef ComputedParamInt *(*const cparam_ref_t)(void);

typedef enum {
    K_BAND_STEP,        /* a: 1 up, 0 down */
    K_BAND,             /* a: a frequency in the band, Hz */
    K_MODE,             /* a: x6100_mode_t */
    K_CTRL,             /* a: cfg_ctrl_t, b: knob steps, as a turn of the knob */
    K_CTRL_TO,          /* a: cfg_ctrl_t, b: the value p (or cp) should get, by the knob */
    K_SET,              /* p = a */
    K_CSET,             /* cp = a */
    K_ACTION,           /* a: press_action_t, as a key with that action */
    K_APP,              /* a: press_action_t of an application window */
    K_FTX,              /* a: FT8 window protocol */
    K_CLOSE,            /* the whole window (the CHANNELS list first) */
    K_BACK,             /* one step back: as a press of the VOL knob (ESC) */
    K_VOICE_HELP,       /* Settings > Voice: OpenVoiceCommand's help and commands */
    K_VFO,              /* a: x6100_vfo_t */
    K_VFO_COPY,         /* the current VFO to the other, as a long press of A/B */
    K_BRIGHT,           /* a: +1 brighter, -1 dimmer */
    K_RECORD,           /* a: on */
    K_WIFI,             /* a: 1 on, 0 off, 2 scan */
    K_BT_POWER,         /* a: on */
    K_BT,               /* a: dialog_bt_voice_t */
    K_BT_FORGET,
    K_WHAT_FREQ,
    K_WHAT_POWER,
    K_WHAT_MODE,
    K_WHAT_BAND,
    K_WHAT_VOLUME,
    K_WHAT_TIME,
    K_S_METER,
    K_WHAT_FILTER,
    K_WHAT_AGC,
    K_WHAT_STEP,
    K_WHAT_SQL,
    K_WHAT_LOCATOR,
    K_WHAT_ADDRESS,
    K_STATUS,           /* band, frequency, mode, power and volume at once */
    K_REPEAT,           /* the last thing the radio said, again */
    K_FREQ_STEP,        /* a: +1 up, -1 down, by FREQ_STEP_HZ */
    K_MEMORY,           /* a: memory 1..MEM_HKEY_MAX_ID */
    K_CHANNEL,          /* a: +1 next, -1 previous channel of the CHANNELS list */
    K_CHANNEL_SAVE,     /* the frequency and mode as a new channel */
    K_HELP,             /* a: help_t */
    K_CANCEL
} kind_t;

typedef enum {
    HELP_ALL,
    HELP_BANDS,
    HELP_MODES,
    HELP_WINDOWS,
    HELP_AUDIO,
    HELP_QUESTIONS
} help_t;

typedef struct {
    const char   *token;        /* ovcd's name of the command */
    kind_t        kind;
    int32_t       a;
    int32_t       b;
    param_ref_t  *p;
    cparam_ref_t *cp;
} cmd_t;


/*
 * What each of ovcd's commands does here. The phrases (and the words the
 * model knows) are ovcd's, in openvoicecommand/src/ovc_commands.c; the
 * GUI passes ovcd the tokens below, so a window this build lacks is not
 * listened for.
 */
static const cmd_t cmds[] = {
    /* bands */
    {"band_up",                  K_BAND_STEP, 1},
    {"band_down",                K_BAND_STEP, 0},
    {"band_160",                 K_BAND, 1900000},
    {"band_80",                  K_BAND, 3650000},
    {"band_60",                  K_BAND, 5357000},
    {"band_40",                  K_BAND, 7100000},
    {"band_30",                  K_BAND, 10125000},
    {"band_20",                  K_BAND, 14150000},
    {"band_17",                  K_BAND, 18100000},
    {"band_15",                  K_BAND, 21200000},
    {"band_12",                  K_BAND, 24930000},
    {"band_10",                  K_BAND, 28500000},
    {"band_6",                   K_BAND, 50150000},

    /* modes */
    {"mode_usb",                 K_MODE, x6100_mode_usb},
    {"mode_lsb",                 K_MODE, x6100_mode_lsb},
    {"mode_cw",                  K_MODE, x6100_mode_cw},
    {"mode_cwr",                 K_MODE, x6100_mode_cwr},
    {"mode_am",                  K_MODE, x6100_mode_am},
    {"mode_fm",                  K_MODE, x6100_mode_nfm},
    {"mode_dig",                 K_MODE, x6100_mode_usb_dig},
    {"mode_ldig",                K_MODE, x6100_mode_lsb_dig},

    /* digital mode and other windows */
    {"app_ft8",                  K_FTX, FTX_PROTOCOL_FT8},
    {"app_ft4",                  K_FTX, FTX_PROTOCOL_FT4},
#if __has_include("ft8/ft2.h")
    {"app_ft2",                  K_FTX, FTX_PROTOCOL_FT2},
#endif
    {"app_rtty",                 K_APP, ACTION_APP_RTTY},
#if __has_include("dialog_wspr.h")
    {"app_wspr",                 K_APP, ACTION_APP_WSPR},
#endif
#if __has_include("dialog_psk.h")
    {"app_psk",                  K_APP, ACTION_APP_PSK},
#endif
#if __has_include("dialog_olivia.h")
    {"app_olivia",               K_APP, ACTION_APP_OLIVIA},
#endif
#if __has_include("dialog_jtty.h")
    {"app_jtty",                 K_APP, ACTION_APP_JTTY},
#endif
#ifdef HAVE_JS8
    {"app_js8",                  K_APP, ACTION_APP_JS8},
#endif
#ifdef HAVE_WEFAX
    {"app_wefax",                K_APP, ACTION_APP_WEFAX},
#endif
#ifdef HAVE_SSTV
    {"app_sstv",                 K_APP, ACTION_APP_SSTV},
#endif
#ifdef HAVE_NAVTEX
    {"app_navtex",               K_APP, ACTION_APP_NAVTEX},
#endif
#ifdef HAVE_DSC
    {"app_dsc",                  K_APP, ACTION_APP_DSC},
#endif
#ifdef HAVE_CHANNELS
    /* as the hand mic's V/M key: over an open window it is an overlay */
    {"app_channels",             K_ACTION, ACTION_APP_CHANNELS},
#endif
    /* "voice commands": Settings > Voice, with every command */
    {"app_voice",                K_VOICE_HELP},
    {"app_settings",             K_APP, ACTION_APP_SETTINGS},
    {"app_gps",                  K_APP, ACTION_APP_GPS},
    {"app_recorder",             K_APP, ACTION_APP_RECORDER},
    {"app_wifi",                 K_APP, ACTION_APP_WIFI},
    {"app_bt",                   K_APP, ACTION_APP_BT},
    {"app_qth",                  K_ACTION, ACTION_APP_QTH},
    {"app_callsign",             K_ACTION, ACTION_APP_CALLSIGN},
    {"close",                    K_CLOSE},
    {"back",                     K_BACK},

    /* audio */
    {"vol_up",                   K_CTRL, CTRL_VOL, 3},
    {"vol_down",                 K_CTRL, CTRL_VOL, -3},
    {"mute",                     K_ACTION, ACTION_MUTE},
    {"vol_0",                    K_CTRL_TO, CTRL_VOL, 0,  &cfg.volume},
    {"vol_5",                    K_CTRL_TO, CTRL_VOL, 5,  &cfg.volume},
    {"vol_10",                   K_CTRL_TO, CTRL_VOL, 10, &cfg.volume},
    {"vol_15",                   K_CTRL_TO, CTRL_VOL, 15, &cfg.volume},
    {"vol_20",                   K_CTRL_TO, CTRL_VOL, 20, &cfg.volume},
    {"vol_25",                   K_CTRL_TO, CTRL_VOL, 25, &cfg.volume},
    {"vol_30",                   K_CTRL_TO, CTRL_VOL, 30, &cfg.volume},
    {"vol_35",                   K_CTRL_TO, CTRL_VOL, 35, &cfg.volume},
    {"vol_40",                   K_CTRL_TO, CTRL_VOL, 40, &cfg.volume},
    {"vol_45",                   K_CTRL_TO, CTRL_VOL, 45, &cfg.volume},
    {"vol_50",                   K_CTRL_TO, CTRL_VOL, 50, &cfg.volume},
    {"vol_55",                   K_CTRL_TO, CTRL_VOL, 55, &cfg.volume},
    {"sql_up",                   K_CTRL, CTRL_SQL, 5},
    {"sql_down",                 K_CTRL, CTRL_SQL, -5},
    {"sql_off",                  K_CTRL_TO, CTRL_SQL, 0, &cfg.squelch},
    {"rfg_up",                   K_CTRL, CTRL_RFG, 10},
    {"rfg_down",                 K_CTRL, CTRL_RFG, -10},
    {"filter_wide",              K_CTRL, CTRL_FILTER_BW, 25},     /* 500 Hz */
    {"filter_narrow",            K_CTRL, CTRL_FILTER_BW, -25},
    {"filter_wider",             K_CTRL, CTRL_FILTER_BW, 5},      /* 100 Hz */
    {"filter_narrower",          K_CTRL, CTRL_FILTER_BW, -5},
    {"filter_250",               K_CTRL_TO, CTRL_FILTER_BW, 250,  NULL, &cfg.filter.bw},
    {"filter_500",               K_CTRL_TO, CTRL_FILTER_BW, 500,  NULL, &cfg.filter.bw},
    {"filter_1800",              K_CTRL_TO, CTRL_FILTER_BW, 1800, NULL, &cfg.filter.bw},
    {"filter_2400",              K_CTRL_TO, CTRL_FILTER_BW, 2400, NULL, &cfg.filter.bw},
    {"filter_2700",              K_CTRL_TO, CTRL_FILTER_BW, 2700, NULL, &cfg.filter.bw},
    {"shift_up",                 K_CTRL, CTRL_IF_SHIFT, 1},       /* 100 Hz */
    {"shift_down",               K_CTRL, CTRL_IF_SHIFT, -1},
    {"shift_center",             K_CTRL_TO, CTRL_IF_SHIFT, 0, &cfg.band.if_shift},
    {"nr_on",                    K_SET, 1, 0, &cfg.dsp.nr},
    {"nr_off",                   K_SET, 0, 0, &cfg.dsp.nr},
    {"nb_on",                    K_SET, 1, 0, &cfg.dsp.nb},
    {"nb_off",                   K_SET, 0, 0, &cfg.dsp.nb},
    {"notch_on",                 K_SET, 1, 0, &cfg.dsp.dnf},
    {"notch_off",                K_SET, 0, 0, &cfg.dsp.dnf},
    {"notch_auto_on",            K_SET, 1, 0, &cfg.dsp.dnf_auto},
    {"notch_auto_off",           K_SET, 0, 0, &cfg.dsp.dnf_auto},
    {"nr_up",                    K_CTRL, CTRL_NR_LEVEL, 2},       /* 10 */
    {"nr_down",                  K_CTRL, CTRL_NR_LEVEL, -2},
    {"nb_up",                    K_CTRL, CTRL_NB_LEVEL, 2},
    {"nb_down",                  K_CTRL, CTRL_NB_LEVEL, -2},
    {"agc_off",                  K_CSET, x6100_agc_off, 0, NULL, &cfg.cur.agc},
    {"agc_slow",                 K_CSET, x6100_agc_slow, 0, NULL, &cfg.cur.agc},
    {"agc_fast",                 K_CSET, x6100_agc_fast, 0, NULL, &cfg.cur.agc},
    {"agc_auto",                 K_CSET, x6100_agc_auto, 0, NULL, &cfg.cur.agc},
    {"att_on",                   K_CSET, 1, 0, NULL, &cfg.cur.att},
    {"att_off",                  K_CSET, 0, 0, NULL, &cfg.cur.att},
    {"pre_on",                   K_CSET, 1, 0, NULL, &cfg.cur.pre},
    {"pre_off",                  K_CSET, 0, 0, NULL, &cfg.cur.pre},

    /* transmitter settings (none of them transmits) */
    {"pwr_up",                   K_CTRL, CTRL_PWR, 10},      /* 1 W */
    {"pwr_down",                 K_CTRL, CTRL_PWR, -10},
    {"comp_up",                  K_CTRL, CTRL_COMP, 1},
    {"comp_down",                K_CTRL, CTRL_COMP, -1},
    {"atu_on",                   K_SET, 1, 0, &cfg.atu_enabled},
    {"atu_off",                  K_SET, 0, 0, &cfg.atu_enabled},
    {"vox_off",                  K_SET, 0, 0, &cfg.vox.on},

    /* CW key and decoder */
    {"key_speed_up",             K_CTRL, CTRL_KEY_SPEED, 2},      /* wpm */
    {"key_speed_down",           K_CTRL, CTRL_KEY_SPEED, -2},
    {"key_speed_15",             K_CTRL_TO, CTRL_KEY_SPEED, 15, &cfg.cw.key_speed},
    {"key_speed_20",             K_CTRL_TO, CTRL_KEY_SPEED, 20, &cfg.cw.key_speed},
    {"key_speed_25",             K_CTRL_TO, CTRL_KEY_SPEED, 25, &cfg.cw.key_speed},
    {"key_speed_30",             K_CTRL_TO, CTRL_KEY_SPEED, 30, &cfg.cw.key_speed},
    {"key_speed_35",             K_CTRL_TO, CTRL_KEY_SPEED, 35, &cfg.cw.key_speed},
    {"cw_decoder_on",            K_SET, 1, 0, &cfg.cw.decoder},
    {"cw_decoder_off",           K_SET, 0, 0, &cfg.cw.decoder},

    /* VFO */
    {"split_on",                 K_SET, 1, 0, &cfg.band.split},
    {"split_off",                K_SET, 0, 0, &cfg.band.split},
    {"vfo_a",                    K_VFO, X6100_VFO_A},
    {"vfo_b",                    K_VFO, X6100_VFO_B},
    {"vfo_copy",                 K_VFO_COPY},
    {"step_up",                  K_ACTION, ACTION_STEP_UP},
    {"step_down",                K_ACTION, ACTION_STEP_DOWN},
    {"zoom_in",                  K_CTRL, CTRL_SPECTRUM_FACTOR, 1},
    {"zoom_out",                 K_CTRL, CTRL_SPECTRUM_FACTOR, -1},
    {"rit_off",                  K_SET, 0, 0, &cfg.rit},
    {"xit_off",                  K_SET, 0, 0, &cfg.xit},
    {"rit_up",                   K_CTRL, CTRL_RIT, 5},            /* 50 Hz */
    {"rit_down",                 K_CTRL, CTRL_RIT, -5},
    {"xit_up",                   K_CTRL, CTRL_XIT, 5},
    {"xit_down",                 K_CTRL, CTRL_XIT, -5},

    /* display */
    {"text_large",               K_SET, 0, 0, &cfg.ui.digi_compact},
    {"text_compact",             K_SET, 1, 0, &cfg.ui.digi_compact},
    {"alc_on",                   K_SET, 1, 0, &cfg.ui.mag_alc},
    {"alc_off",                  K_SET, 0, 0, &cfg.ui.mag_alc},
    {"bright_up",                K_BRIGHT, 1},
    {"bright_down",              K_BRIGHT, -1},

    /* WiFi and Bluetooth (one chip: WiFi off takes Bluetooth with it) */
    {"wifi_on",                  K_WIFI, 1},
    {"wifi_off",                 K_WIFI, 0},
    {"wifi_scan",                K_WIFI, 2},
    {"bt_on",                    K_BT_POWER, 1},
    {"bt_off",                   K_BT_POWER, 0},
    {"bt_scan",                  K_BT, DIALOG_BT_SCAN},
    {"bt_connect",               K_BT, DIALOG_BT_CONNECT},
    {"bt_disconnect",            K_BT, DIALOG_BT_DISCONNECT},
    {"bt_forget",                K_BT_FORGET},
    {"bt_next",                  K_BT, DIALOG_BT_NEXT},
    {"bt_prev",                  K_BT, DIALOG_BT_PREV},

    /* other */
    {"rec_start",                K_RECORD, 1},
    {"rec_stop",                 K_RECORD, 0},
    {"screenshot",               K_ACTION, ACTION_SCREENSHOT},
    {"battery",                  K_ACTION, ACTION_BAT_INFO},
    {"what_freq",                K_WHAT_FREQ},
    {"what_power",               K_WHAT_POWER},
    {"what_mode",                K_WHAT_MODE},
    {"what_band",                K_WHAT_BAND},
    {"what_volume",              K_WHAT_VOLUME},
    {"what_time",                K_WHAT_TIME},
    {"s_meter",                  K_S_METER},
    {"what_filter",              K_WHAT_FILTER},
    {"what_agc",                 K_WHAT_AGC},
    {"what_step",                K_WHAT_STEP},
    {"what_squelch",             K_WHAT_SQL},
    {"what_locator",             K_WHAT_LOCATOR},
    {"what_address",             K_WHAT_ADDRESS},
    {"status",                   K_STATUS},
    {"repeat",                   K_REPEAT},
    {"freq_up",                  K_FREQ_STEP, 1},
    {"freq_down",                K_FREQ_STEP, -1},
    {"mem_1",                    K_MEMORY, 1},
    {"mem_2",                    K_MEMORY, 2},
    {"mem_3",                    K_MEMORY, 3},
    {"mem_4",                    K_MEMORY, 4},
    {"mem_5",                    K_MEMORY, 5},
    {"mem_6",                    K_MEMORY, 6},
    {"mem_7",                    K_MEMORY, 7},
    {"mem_8",                    K_MEMORY, 8},
    {"mem_9",                    K_MEMORY, 9},
#ifdef HAVE_CHANNELS
    {"ch_next",                  K_CHANNEL, 1},
    {"ch_prev",                  K_CHANNEL, -1},
    {"ch_save",                  K_CHANNEL_SAVE},
#endif
    {"help",                     K_HELP, HELP_ALL},
    {"help_bands",               K_HELP, HELP_BANDS},
    {"help_modes",               K_HELP, HELP_MODES},
    {"help_windows",             K_HELP, HELP_WINDOWS},
    {"help_audio",               K_HELP, HELP_AUDIO},
    {"help_questions",           K_HELP, HELP_QUESTIONS},
    {"cancel",                   K_CANCEL},
};

#define NCMDS (sizeof(cmds) / sizeof(cmds[0]))

/* ---- carrying a command out ----------------------------------------------- */

static char last_said[160];      /* for "repeat" on the screen */

static void say(const char *text)
{
    snprintf(last_said, sizeof(last_said), "%s", text);
    msg_update_text_fmt("#00FF80 OVC: %s", text);
    voice_say_text_fmt("%s", text);
}

/* What one step of K_CTRL is worth in a control's own unit (controls.cpp,
 * update_param()): K_CTRL_TO's value is in that unit, the knob counts
 * steps. */
static int32_t ctrl_unit(cfg_ctrl_t ctrl)
{
    switch (ctrl) {
        case CTRL_FILTER_BW:    return 20;      /* Hz */
        case CTRL_IF_SHIFT:     return 100;     /* Hz */
        case CTRL_RIT:
        case CTRL_XIT:          return 10;      /* Hz */
        default:                return 1;
    }
}

/* "1 9 2 . 1 6 8": the spoken form of a locator or an address */
static void spaced(const char *in, char *out, size_t size)
{
    size_t k = 0;

    for (; *in && k + 6 < size; in++) {
        if (*in == '.') {
            k += snprintf(out + k, size - k, "%sdot", k ? " " : "");
        } else {
            k += snprintf(out + k, size - k, "%s%c", k ? " " : "", *in);
        }
    }
    out[k < size ? k : size - 1] = '\0';
}

static const char *agc_name(int agc)
{
    switch (agc) {
        case x6100_agc_off:     return "a g c off";
        case x6100_agc_slow:    return "a g c slow";
        case x6100_agc_fast:    return "a g c fast";
        case x6100_agc_auto:    return "a g c auto";
        default:                return "a g c";
    }
}

static const char *digi_window(void);

/* The frequency is locked: by a digital-mode window, which keeps to its
 * own frequencies (its band keys step through them), or by the user. */
static void say_locked_freq(void)
{
    char buf[96];

    if (digi_window() != NULL) {
        snprintf(buf, sizeof(buf), "the %s window keeps its own frequencies, say band up or band down",
                 digi_window());
        say(buf);
    } else {
        say("frequency is locked");
    }
}

static void set_freq(int32_t hz)
{
    char buf[48];

    if (!cfg_is_valid_hw_freq(hz)) {
        snprintf(buf, sizeof(buf), "%.1f kHz is out of range", hz / 1000.0);
        say(buf);
        return;
    }
    if (lm_get_freq()) {
        say_locked_freq();
        return;
    }
    main_screen_set_freq((uint64_t)hz);
    msg_update_text_fmt("#00FF80 OVC: %.1f kHz", hz / 1000.0);
    voice_say_freq((uint64_t)hz);
}

/* Without "open " or "mode " in front, as the radio says it. */
static const char *bare(const char *phrase)
{
    if (strncmp(phrase, "open ", 5) == 0) {
        return phrase + 5;
    }
    if (strncmp(phrase, "mode ", 5) == 0) {
        return phrase + 5;
    }
    return phrase;
}

static const char *mode_name(x6100_mode_t m)
{
    switch (m) {
        case x6100_mode_lsb:     return "L S B";
        case x6100_mode_lsb_dig: return "lower digital";
        case x6100_mode_usb:     return "U S B";
        case x6100_mode_usb_dig: return "digital";
        case x6100_mode_cw:      return "C W";
        case x6100_mode_cwr:     return "C W reverse";
        case x6100_mode_am:      return "A M";
        case x6100_mode_nfm:     return "F M";
    }
    return "unknown";
}

#ifdef HAVE_WSPR
static bool wspr_open(void)
{
    return dialog_type_is_run(dialog_wspr);
}

/* The window's labels (its TX pwr button) show the new value. */
static void refresh_buttons(void)
{
    buttons_page_t *page = buttons_get_cur_page();

    for (int i = 0; page != NULL && i < BUTTONS; i++) {
        if (page->items[i] != NULL && page->items[i]->disp_btn != NULL) {
            buttons_refresh(page->items[i]);
        }
    }
}
#endif

/*
 * A digital-mode window open: it sets the receive filter for itself (its
 * waterfall and decoding follow the filter it found when it opened) and
 * transmits at most DIGI_MAX_PWR_W. The spoken name of the window, NULL
 * when none is open.
 */
#define DIGI_MAX_PWR_W  5.0f

static const char *digi_window(void)
{
    if (dialog_type_is_run(dialog_ft8)) {
        switch (param_i_get(cfg.ft8.protocol())) {
            case FTX_PROTOCOL_FT4: return "F T 4";
#if __has_include("ft8/ft2.h")
            case FTX_PROTOCOL_FT2: return "F T 2";
#endif
            default:               return "F T 8";
        }
    }
#ifdef HAVE_JS8
    if (dialog_type_is_run(dialog_js8)) {
        return "J S 8";
    }
#endif
#ifdef HAVE_WSPR
    if (dialog_type_is_run(dialog_wspr)) {
        return "W S P R";
    }
#endif
#ifdef HAVE_PSK
    if (dialog_type_is_run(dialog_psk)) {
        return "P S K";
    }
#endif
#ifdef HAVE_OLIVIA
    if (dialog_type_is_run(dialog_olivia)) {
        return "Olivia";
    }
#endif
#ifdef HAVE_JTTY
    if (dialog_type_is_run(dialog_jtty)) {
        return "J T T Y";
    }
#endif
    return NULL;
}

/* RIT, XIT and split: not to be set in a digital-mode window. It sends on
 * the frequency it shows, XIT or split would move the transmission off it
 * (their marks are hidden there), and they stay after it is closed.
 * Switching them off is always fine. Says why when it is refused. */
static bool digi_offset_ok(void)
{
    const char *w = digi_window();
    char        buf[96];

    if (w == NULL) {
        return true;
    }
    snprintf(buf, sizeof(buf), "not while the %s window is open", w);
    say(buf);
    return false;
}

/* In a digital-mode window: above its power the setting stays as it is
 * (the window would cap it anyway) and the radio says why. */
static bool digi_power_ok(float watts)
{
    const char *w = digi_window();
    char        buf[96];

    if (w == NULL || watts <= DIGI_MAX_PWR_W) {
        return true;
    }
    snprintf(buf, sizeof(buf), "%s transmits at most %d watts", w, (int)DIGI_MAX_PWR_W);
    say(buf);
    return false;
}

/* "power ...": the radio's power, or WSPR's in the WSPR window. */
static void set_power(int32_t mw)
{
    char buf[96];

#ifdef HAVE_WSPR
    if (wspr_open()) {
        if (mw < WSPR_PWR_MIN_MW || mw > WSPR_PWR_MAX_MW) {
            snprintf(buf, sizeof(buf), "W S P R power is %d to %d milliwatts", WSPR_PWR_MIN_MW,
                     WSPR_PWR_MAX_MW);
            say(buf);
            return;
        }
        wspr_app_set_tx_pwr_mw((uint16_t)mw);
        refresh_buttons();
        msg_update_text_fmt("#00FF80 OVC: WSPR TX %u mW, reported %d dBm",
                            (unsigned)wspr_app_get_tx_pwr_mw(), wspr_app_tx_dbm());
        snprintf(buf, sizeof(buf), "W S P R power %u milliwatts",
                 (unsigned)wspr_app_get_tx_pwr_mw());
        voice_say_text_fmt("%s", buf);
        return;
    }
#endif
    if (mw < 100 || mw > 10000) {
        say("power is point one to ten watts");
        return;
    }
    if (!digi_power_ok(mw / 1000.0f)) {
        return;
    }
    param_f_set(cfg.pwr(), (float)lroundf(mw / 100.0f) / 10.0f);
    snprintf(buf, sizeof(buf), "power %.1f watts", param_f_get(cfg.pwr()));
    say(buf);
}

/* ---- a band in a digital-mode window -------------------------------------- */

/*
 * A digital-mode window locks the band and the frequency and keeps to its
 * own frequencies; its band keys (EVENT_BAND_UP / DOWN) step through them.
 * "forty meters" there steps the same way, one step at a time as the keys
 * would, until the radio is on that band, the window has no frequency on
 * it, or the window does not move (it is transmitting, say).
 */
#define WALK_STEP_MS    400
#define WALK_MAX_STEPS  16

static lv_timer_t *walk_timer;
static char        walk_band[8];        /* "40m" */
static int32_t     walk_target;         /* a frequency in that band, Hz */
static int32_t     walk_last;           /* before the last step */
static bool        walk_up;
static int         walk_left;

/* "40m" as said: "40 meters" */
static void band_words(const char *band, char *out, size_t size)
{
    snprintf(out, size, "%d meters", atoi(band));
}

/* The band and the frequency the window went to: "40 meters, 7074 kilohertz". */
static void say_band_freq(void)
{
    int32_t     hz = cparam_i_get(cfg.cur.fg_freq());
    const char *b = adif_band_name((uint64_t)hz);
    char        band[24] = "";
    char        buf[96];

    if (b[0]) {
        band_words(b, band, sizeof(band));
    }
    if (hz % 1000 == 0) {
        snprintf(buf, sizeof(buf), "%s%s%d kilohertz", band, band[0] ? ", " : "", (int)(hz / 1000));
    } else {
        snprintf(buf, sizeof(buf), "%s%s%.1f kilohertz", band, band[0] ? ", " : "", hz / 1000.0);
    }
    say(buf);
}

static lv_timer_t *announce_timer;

static void announce_cb(lv_timer_t *t)
{
    (void)t;
    announce_timer = NULL;              /* a one-shot: LVGL deletes it */
    say_band_freq();
}

/* The band and frequency once a digital window has taken the band key's
 * event (as the band walk, WALK_STEP_MS later). */
static void announce_later(void)
{
    if (announce_timer) {
        lv_timer_reset(announce_timer);
        return;
    }
    announce_timer = lv_timer_create(announce_cb, WALK_STEP_MS, NULL);
    lv_timer_set_repeat_count(announce_timer, 1);
}

static void walk_stop(void)
{
    if (walk_timer) {
        lv_timer_del(walk_timer);
        walk_timer = NULL;
    }
}

static void walk_step(void)
{
    walk_last = cparam_i_get(cfg.cur.fg_freq());
    walk_left--;
    dialog_send(walk_up ? EVENT_BAND_UP : EVENT_BAND_DOWN, NULL);
}

static void walk_cb(lv_timer_t *t)
{
    int32_t     hz = cparam_i_get(cfg.cur.fg_freq());
    const char *w = digi_window();
    char        band[24];
    char        buf[96];

    (void)t;
    if (w == NULL) {                    /* the window closed meanwhile */
        walk_stop();
        return;
    }
    if (strcmp(adif_band_name((uint64_t)hz), walk_band) == 0) {
        walk_stop();
        say_band_freq();
        return;
    }
    band_words(walk_band, band, sizeof(band));
    if (hz == walk_last) {
        walk_stop();
        snprintf(buf, sizeof(buf), "the %s window did not change band", w);
        say(buf);
        return;
    }
    if ((walk_up && hz > walk_target) || (!walk_up && hz < walk_target) || walk_left <= 0) {
        walk_stop();
        snprintf(buf, sizeof(buf), "%s has no frequency on %s", w, band);
        say(buf);
        return;
    }
    walk_step();
}

static void walk_start(int32_t target)
{
    int32_t hz = cparam_i_get(cfg.cur.fg_freq());

    walk_stop();
    snprintf(walk_band, sizeof(walk_band), "%s", adif_band_name((uint64_t)target));
    if (strcmp(adif_band_name((uint64_t)hz), walk_band) == 0) {
        say_band_freq();                /* already there */
        return;
    }
    walk_target = target;
    walk_up = target > hz;
    walk_left = WALK_MAX_STEPS;
    walk_step();
    walk_timer = lv_timer_create(walk_cb, WALK_STEP_MS, NULL);
}

static bool     forget_armed;           /* "bluetooth forget" said once */
static uint32_t forget_when;

/* What the radio would transmit with: WSPR has a power of its own. */
static float tx_power_w(void)
{
#ifdef HAVE_WSPR
    if (wspr_open()) {
        return (float)wspr_app_get_tx_pwr_mw() / 1000.0f;
    }
#endif
    return param_f_get(cfg.pwr());
}

/* Every window closed, as "close" said until none is left: the CHANNELS
 * overlay, RTTY, the dialog. False when CHANNELS stays open (a channel
 * being edited). */
static bool close_windows(void)
{
#ifdef HAVE_CHANNELS
    if (dialog_channels_is_open()) {
        dialog_channels_toggle(NULL, false);
        if (dialog_channels_is_open()) {
            return false;
        }
    }
#endif
    if (rtty_get_state() != RTTY_OFF) {
        main_screen_start_app(ACTION_NONE);
        buttons_load_page_group(buttons_group_gen);
    } else {
        dialog_destruct();
    }
    return true;
}

/* `phrase`: what was said, as ovcd heard it (the answer repeats it) */
static void run(const cmd_t *c, const char *phrase)
{
    char buf[96];

    switch (c->kind) {
        case K_BAND_STEP:
            /* As the band keys: a digital-mode window locks the band and
             * steps through its own frequencies on the event. */
            walk_stop();
            if (!lm_get_band()) {
                cfg_band_load_next(c->a != 0);
            } else if (digi_window() == NULL) {
                say("band is locked");
                return;
            }
            dialog_send(c->a ? EVENT_BAND_UP : EVENT_BAND_DOWN, NULL);
            if (digi_window() != NULL) {
                /* dialog_send() only queues the event: the frequency is
                 * still the old one now */
                announce_later();
            } else {
                say(phrase);
            }
            break;

        case K_BAND:
            if (lm_get_band() && digi_window() != NULL) {
                walk_start(c->a);
                break;
            }
            if (lm_get_band()) {
                say("band is locked");
                return;
            }
            if (!cfg_band_load_by_freq((uint32_t)c->a)) {
                say("no such band here");
                return;
            }
            say(phrase);
            break;

        case K_MODE:
            if (lm_get_mode()) {
                say("mode is locked");
                return;
            }
            cparam_i_set(cfg.cur.mode(), c->a);
            say(bare(phrase));
            break;

        case K_CTRL:
        case K_CTRL_TO:
            if ((c->a == CTRL_RIT || c->a == CTRL_XIT) && !digi_offset_ok()) {
                break;
            }
            if (c->a == CTRL_FILTER_BW && digi_window() != NULL) {
                /* its waterfall and decoding use the filter it opened with */
                snprintf(buf, sizeof(buf), "the filter is set by the %s window", digi_window());
                say(buf);
                break;
            }
            if (c->a == CTRL_PWR && c->b > 0 &&
                !digi_power_ok(param_f_get(cfg.pwr()) + c->b / 10.0f)) {
                break;
            }
            if (c->kind == K_CTRL_TO && c->cp) {
                /* the filter: the width said, not the nearest one the
                 * knob's 20 Hz steps reach (250 gave 240 or 260) */
                cparam_i_set((*c->cp)(), c->b);
                voice_ctrl_apply((cfg_ctrl_t)c->a, 0, buf, sizeof(buf));
            } else if (c->kind == K_CTRL_TO) {
                int32_t unit = ctrl_unit((cfg_ctrl_t)c->a);
                int32_t now = param_i_get((*c->p)());
                int32_t d = c->b - now;

                /* to the nearest step: the knob's value is a whole number of them */
                voice_ctrl_apply((cfg_ctrl_t)c->a, (d + (d < 0 ? -unit : unit) / 2) / unit,
                                 buf, sizeof(buf));
            } else {
                voice_ctrl_apply((cfg_ctrl_t)c->a, c->b, buf, sizeof(buf));
            }
            if (buf[0] == '\0' && c->a == CTRL_IF_SHIFT) {
                say("I F shift is not supported by this radio's base firmware");
                break;
            }
            say(buf);
            break;

        case K_SET:
#ifdef HAVE_JS8
            /* JS8 keeps NR, NB and the notch off while it is open */
            if (c->a && dialog_type_is_run(dialog_js8) &&
                (c->p == &cfg.dsp.nr || c->p == &cfg.dsp.nb || c->p == &cfg.dsp.dnf ||
                 c->p == &cfg.dsp.dnf_auto)) {
                say("J S 8 keeps it off while its window is open");
                break;
            }
#endif
            if (c->a && c->p == &cfg.band.split && !digi_offset_ok()) {
                break;
            }
            param_i_set((*c->p)(), c->a);
            say(phrase);
            break;

        case K_CSET:
            cparam_i_set((*c->cp)(), c->a);
            say(phrase);
            break;

        case K_ACTION:
            if (c->a == ACTION_APP_QTH || c->a == ACTION_APP_CALLSIGN) {
                /* Their keys are on the main screen only. A text box over
                 * an app would leave the app running with nothing to
                 * close it (current_dialog is NULL after the box): an app
                 * calling CQ would go on transmitting. */
                if (!close_windows()) {
                    say("finish editing the channel first");
                    break;
                }
            }
            main_screen_action((press_action_t)c->a);
            break;

        case K_APP:
            main_screen_start_app((press_action_t)c->a);
            break;

        case K_VOICE_HELP:
            dialog_settings_show_voice();
            if (!dialog_type_is_run(dialog_settings)) {
                main_screen_start_app(ACTION_APP_SETTINGS);
            }
            say("settings, voice");
            break;

        case K_FTX:
            /* the window reads it when it opens */
            param_i_set(cfg.ft8.protocol(), c->a);
            main_screen_start_app(ACTION_APP_FT8);
            say(bare(phrase));
            break;

        case K_CLOSE:
#ifdef HAVE_CHANNELS
            /* Over another window CHANNELS is an overlay outside dialog.c:
             * close it first, or the window under it would go instead. */
            if (dialog_channels_is_open()) {
                dialog_channels_toggle(NULL, false);    /* open: closes it */
                say(dialog_channels_is_open() ? "finish editing the channel first"
                                              : "channels closed");
                break;
            }
#endif
            if (rtty_get_state() != RTTY_OFF) {
                main_screen_start_app(ACTION_NONE);     /* RTTY, on the main screen */
                buttons_load_page_group(buttons_group_gen);
            } else {
                dialog_destruct();                      /* nothing when none is open */
            }
            say("window closed");
            break;

        case K_BACK: {
            /* What a press of the VOL knob does in the open window: close
             * a menu or a text box first, the window last; a window with a
             * map goes back to its list (dialog_back()). On the
             * main screen the VOL knob switches its edit and select modes
             * instead, so nothing is sent there. */
            bool overlay = false;

#ifdef HAVE_CHANNELS
            overlay = dialog_channels_is_open();
#endif
            if (overlay) {
                msg_update_text_fmt("#00FF80 OVC: back");
                lv_group_send_data(keyboard_group, LV_KEY_ESC);
            } else if (window_open) {
                /* a step the window takes itself (its map back to its
                 * list), else what the VOL press does there */
                msg_update_text_fmt("#00FF80 OVC: back");
                if (dialog_back()) {
                    voice_say_text_fmt("back");
                } else {
                    lv_group_send_data(keyboard_group, LV_KEY_ESC);
                }
            } else if (rtty_get_state() != RTTY_OFF) {
                main_screen_start_app(ACTION_NONE);     /* RTTY, on the main screen */
                buttons_load_page_group(buttons_group_gen);
                say("window closed");
            } else {
                say("main screen");
            }
            break;
        }

        case K_VFO:
            if (lm_get_ab()) {
                say("V F O is locked");
            } else if (param_i_get(cfg.band.current_vfo()) != c->a) {
                radio_toggle_vfo();
                say(phrase);
            } else {
                say(phrase);
            }
            break;

        case K_VFO_COPY: {
            x6100_vfo_t cur = (x6100_vfo_t)param_i_get(cfg.band.current_vfo());

            if (lm_get_ab()) {
                say("V F O is locked");
                break;
            }
            /* as a long press of the A/B key (main_screen.c) */
            cfg_band_vfo_copy();
            say(cur == X6100_VFO_A ? "V F O copied from A to B" : "V F O copied from B to A");
            break;
        }

        case K_BRIGHT: {
            /* Settings > Display's brightness (0..9; its idle level may be
             * -1, the screen off, but this one never is) */
            int32_t v = param_i_get(cfg.display.brightness_normal()) + c->a;

            v = v < 0 ? 0 : (v > 9 ? 9 : v);
            param_i_set(cfg.display.brightness_normal(), v);
            display_set_brightness((int16_t)v);
            snprintf(buf, sizeof(buf), "brightness %d", (int)v);
            say(buf);
            break;
        }

        case K_RECORD:
            if (recorder_is_on() != (c->a != 0)) {
                main_screen_action(ACTION_RECORDER);
            } else {
                say(c->a ? "already recording" : "not recording");
            }
            break;

        case K_WIFI:
            if (c->a == 2) {
                if (!param_i_get(cfg.network.wifi_enabled())) {
                    wifi_power_on();
                }
                main_screen_start_app(ACTION_APP_WIFI);
                if (wifi_get_status() != WIFI_OFF && wifi_get_status() != WIFI_STARTING &&
                    !wifi_scanning()) {
                    wifi_start_scan();
                }
                say("wifi scan");
            } else if (c->a) {
                wifi_power_on();
                say("wifi on");
            } else {
                wifi_power_off();
                say("wifi and bluetooth off");
            }
            break;

        case K_BT_POWER:
            bt_ctl_request(c->a != 0);
            say(c->a ? "bluetooth on" : "bluetooth off");
            break;

        case K_BT:
            if (!dialog_bt_voice((dialog_bt_voice_t)c->a)) {
                main_screen_start_app(ACTION_APP_BT);
                if (c->a == DIALOG_BT_SCAN) {
                    dialog_bt_voice(DIALOG_BT_SCAN);
                } else {
                    say("bluetooth window open, pick a device and say it again");
                }
            }
            break;

        case K_BT_FORGET:
            if (!dialog_type_is_run(dialog_bt)) {
                main_screen_start_app(ACTION_APP_BT);
                say("bluetooth window open, pick a device and say it again");
            } else if (forget_armed && lv_tick_elaps(forget_when) < 8000) {
                forget_armed = false;
                dialog_bt_voice(DIALOG_BT_FORGET);
            } else {
                forget_armed = true;
                forget_when = lv_tick_get();
                say("say bluetooth forget again to forget the highlighted device");
            }
            break;

        case K_WHAT_FREQ: {
            int32_t f = cparam_i_get(cfg.cur.fg_freq());

            msg_update_text_fmt("#00FF80 OVC: %.1f kHz", f / 1000.0);
            voice_say_freq((uint64_t)f);
            break;
        }

        case K_WHAT_POWER:
#ifdef HAVE_WSPR
            if (wspr_open()) {
                snprintf(buf, sizeof(buf), "W S P R power %u milliwatts",
                         (unsigned)wspr_app_get_tx_pwr_mw());
                say(buf);
                break;
            }
#endif
            snprintf(buf, sizeof(buf), "power %.1f watts", param_f_get(cfg.pwr()));
            say(buf);
            break;

        case K_WHAT_MODE:
            say(mode_name((x6100_mode_t)cparam_i_get(cfg.cur.mode())));
            break;

        case K_WHAT_BAND: {
            const char *b = adif_band_name((uint64_t)cparam_i_get(cfg.cur.fg_freq()));

            if (b[0] == '\0') {
                say("outside the amateur bands");
            } else {
                int m = atoi(b);    /* "40m", "160m" */

                snprintf(buf, sizeof(buf), "%d meters", m);
                say(buf);
            }
            break;
        }

        case K_WHAT_VOLUME:
            snprintf(buf, sizeof(buf), "volume %d", (int)param_i_get(cfg.volume()));
            say(buf);
            break;

        case K_WHAT_TIME: {
            time_t    now = time(NULL);
            struct tm tm;

            gmtime_r(&now, &tm);
            snprintf(buf, sizeof(buf), "%02d %02d U T C", tm.tm_hour, tm.tm_min);
            msg_update_text_fmt("#00FF80 OVC: %02d:%02d UTC", tm.tm_hour, tm.tm_min);
            voice_say_text_fmt("%s", buf);
            break;
        }

        case K_S_METER: {
            float db = dsp_get_s_meter_db();

            if (db < S1) {
                snprintf(buf, sizeof(buf), "below S 1");
            } else if (db <= S9) {
                snprintf(buf, sizeof(buf), "S %d", (int)lroundf((db - S1) / 6.0f) + 1);
            } else {
                snprintf(buf, sizeof(buf), "S 9 plus %d d B", (int)lroundf(db - S9));
            }
            say(buf);
            break;
        }

        case K_WHAT_FILTER:
            snprintf(buf, sizeof(buf), "filter %d hertz", (int)cparam_i_get(cfg.filter.bw()));
            say(buf);
            break;

        case K_WHAT_AGC:
            say(agc_name(cparam_i_get(cfg.cur.agc())));
            break;

        case K_WHAT_STEP:
            snprintf(buf, sizeof(buf), "step %d hertz", (int)param_i_get(cfg.mode.freq_step()));
            say(buf);
            break;

        case K_WHAT_SQL: {
            int32_t q = param_i_get(cfg.squelch());

            if (q == 0) {
                say("squelch off");
            } else {
                snprintf(buf, sizeof(buf), "squelch %d", (int)q);
                say(buf);
            }
            break;
        }

        case K_WHAT_LOCATOR: {
            char grid[16];
            char words[48];

            param_t_get_into(cfg.qth(), grid, sizeof(grid));
            if (grid[0] == '\0') {
                say("no locator set");
                break;
            }
            spaced(grid, words, sizeof(words));
            snprintf(last_said, sizeof(last_said), "locator %s", grid);
            msg_update_text_fmt("#00FF80 OVC: locator %s", grid);
            voice_say_text_fmt("locator|%s", words);
            break;
        }

        case K_WHAT_ADDRESS: {
            char  ip[16] = "";
            char  gw[16] = "";
            char *ip_p = ip;
            char *gw_p = gw;

            if (wifi_get_status() != WIFI_CONNECTED || !wifi_get_ipaddr(&ip_p, &gw_p) ||
                ip[0] == '\0') {
                say("wifi is not connected");
                break;
            }
            snprintf(last_said, sizeof(last_said), "address %s", ip);
            msg_update_text_fmt("#00FF80 OVC: address %s", ip);
            /* "192 dot 168 dot 1 dot 20": the numbers whole, the dots said */
            {
                char   words[64];
                size_t k = 0;

                for (const char *q = ip; *q && k + 6 < sizeof(words); q++) {
                    if (*q == '.') {
                        k += snprintf(words + k, sizeof(words) - k, " dot ");
                    } else {
                        words[k++] = *q;
                        words[k] = '\0';
                    }
                }
                voice_say_text_fmt("address|%s", words);
            }
            break;
        }

        case K_STATUS: {
            int32_t     f = cparam_i_get(cfg.cur.fg_freq());
            const char *b = adif_band_name((uint64_t)f);
            const char *m = mode_name((x6100_mode_t)cparam_i_get(cfg.cur.mode()));
            float       w = tx_power_w();
            int         v = (int)param_i_get(cfg.volume());
            int         mhz = f / 1000000;
            int         khz = (f / 1000) % 1000;
            int         hz100 = (f / 100) % 10;
            char        band[16] = "";

            if (b[0] != '\0') {
                snprintf(band, sizeof(band), "%d meters", atoi(b));
            }
            snprintf(last_said, sizeof(last_said), "%s%s%.1f kHz, %s, %.1f W, volume %d",
                     band, band[0] ? ", " : "", f / 1000.0, m, w, v);
            msg_update_text_fmt("#00FF80 OVC: %s", last_said);
            /* the frequency as voice_say_freq() puts it: megahertz, then kilohertz */
            if (hz100) {
                voice_say_text_fmt("%s|%d.|%d.%d|%s|power %.1f watts|volume %d", band, mhz, khz,
                                   hz100, m, w, v);
            } else {
                voice_say_text_fmt("%s|%d.|%d|%s|power %.1f watts|volume %d", band, mhz, khz, m,
                                   w, v);
            }
            break;
        }

        case K_REPEAT:
            /* the screen gets OpenVoiceCommand's last answer; the voice
             * repeats whatever the radio said last (a knob too) */
            msg_update_text_fmt("#00FF80 OVC: %s", last_said[0] ? last_said : "nothing yet");
            voice_say_again();
            break;

        case K_FREQ_STEP: {
            int32_t f = cparam_i_get(cfg.cur.fg_freq()) + c->a * FREQ_STEP_HZ;

            set_freq(f);
            break;
        }

        case K_MEMORY:
            if (lm_get_freq()) {
                say_locked_freq();
                break;
            }
            if (cfg_memory_load((uint16_t)c->a)) {
                snprintf(buf, sizeof(buf), "memory %d loaded", (int)c->a);
            } else {
                snprintf(buf, sizeof(buf), "memory %d is empty", (int)c->a);
            }
            say(buf);
            break;

#ifdef HAVE_CHANNELS
        case K_CHANNEL: {
            const char *name;

            if (lm_get_freq()) {
                say_locked_freq();
                break;
            }
            if (dialog_channels_busy()) {
                say("finish editing the channel first");
                break;
            }
            if (!dialog_channels_recall_relative((int8_t)c->a)) {
                /* recall_row() says "Frequency locked" for a mode lock */
                if (dialog_channels_empty()) {
                    say("no channels saved");
                }
                break;
            }
            name = dialog_channels_last_recalled_name();
            if (strncmp(name, "CHANNEL ", 8) == 0) {
                snprintf(buf, sizeof(buf), "channel %s", name + 8);
            } else {
                snprintf(buf, sizeof(buf), "channel %s", name);
            }
            say(buf);
            break;
        }

        case K_CHANNEL_SAVE: {
            /* As the broadcast overlay saves one (broadcast_overlay.c): with
             * the CHANNELS window open it holds the list, else load it from
             * the card first, so the new one is added to what is there. */
            bool open = dialog_channels_is_open();

            if (open && dialog_channels_busy()) {
                say("finish editing the channel first");
            } else if (!open && !channels_load()) {
                say("cannot read the channel list");
            } else if (channels_count() >= CHANNELS_MAX) {
                say("the channel list is full");
            } else if (!channels_add_current()) {
                say("channel not saved");
            } else {
                if (open) {
                    dialog_channels_show_added();
                }
                snprintf(buf, sizeof(buf), "saved as channel %u", (unsigned)channels_count());
                say(buf);
            }
            break;
        }
#endif

        case K_HELP: {
            static const char *const help[] = {
                [HELP_ALL] = "say a command, for example forty meters, u s b, power five watts, "
                             "or settings. For more, say help bands, help modes, help windows, "
                             "help audio, or help questions",
                [HELP_BANDS] = "band up, band down, forty meters, twenty meters and the others "
                               "from one sixty to six meters, frequency and the digits in "
                               "kilohertz, frequency up, frequency down, memory one to nine",
                [HELP_MODES] = "u s b, l s b, c w, c w reverse, a m, f m, digital, lower digital",
                [HELP_WINDOWS] = "settings, recorder, q t h, call sign, g p s, wifi, bluetooth, "
                                 "f t eight, f t four, r t t y, nav tex, d s c, channels, "
                                 "next channel, previous channel, save channel, voice commands, "
                                 "back, close",
                [HELP_AUDIO] = "volume up, volume down, louder, quieter, volume and a number, "
                               "mute, squelch up, squelch down, filter wide, filter narrow, "
                               "filter twenty four hundred, shift up, shift center, noise "
                               "reduction on, notch auto on, a g c fast, pre amp on, key speed "
                               "twenty, power and a value",
                [HELP_QUESTIONS] = "status, what frequency, what mode, what band, what power, "
                                   "what volume, what filter, what a g c, what step, what "
                                   "squelch, what grid, what address, what time, s meter, "
                                   "battery, repeat",
            };

            msg_update_text_fmt("#00FF80 OVC: %s", help[c->a]);
            voice_say_text_fmt("%s", help[c->a]);
            break;
        }

        case K_CANCEL:
            msg_update_text_fmt("#FFFFFF OVC: cancelled");
            break;
    }
}

/* ---- beeps ---------------------------------------------------------------- */

/* A short tone when the radio starts listening (speak now) and a lower one
 * when it stops: what tells someone who can't see the screen. Played before
 * the microphone opens and after it closes, on the speaker as the spoken
 * prompts are (or on the Bluetooth headphones while listening there). */
typedef enum {
    BEEP_START,
    BEEP_END
} beep_t;

typedef struct {
    beep_t   kind;
    unsigned gen;
    bool     bt;                /* START: the headset microphone is ready */
    char     src[96];
} beep_job_t;

static pthread_mutex_t beep_mutex = PTHREAD_MUTEX_INITIALIZER;

static void beep_done_ui(void *arg);

/* Plays it and waits until it has been heard (about 0.1 s). */
static void beep_play(beep_t kind)
{
    const float    hz = kind == BEEP_START ? 880.0f : 440.0f;
    const unsigned n = AUDIO_PLAY_RATE * (kind == BEEP_START ? 90 : 120) / 1000;
    const unsigned ramp = AUDIO_PLAY_RATE * 5 / 1000;
    int16_t       *buf = malloc(n * sizeof(int16_t));
    char           bt_sink[96];
    bool           bt;

    /* App audio goes to the modulator while transmitting: never then. */
    if (buf && radio_get_state() == RADIO_RX) {
        for (unsigned i = 0; i < n; i++) {
            float env = 1.0f;

            if (i < ramp) {
                env = (float)i / ramp;
            } else if (n - i < ramp) {
                env = (float)(n - i) / ramp;
            }
            buf[i] = (int16_t)(sinf(2.0f * (float)M_PI * hz * i / AUDIO_PLAY_RATE) * env * 9000.0f);
        }
        pthread_mutex_lock(&beep_mutex);
        bt = bt_audio_playback_begin(bt_sink, sizeof(bt_sink));
        if (bt) {
            audio_player_t *player = audio_create_player_on(bt_sink, AUDIO_PLAY_RATE, 1);

            if (player) {
                audio_player_send(player, buf, n);
                audio_player_wait(player);
                audio_player_release(player);
            }
            bt_audio_playback_end();
        } else {
            audio_player_t *player = audio_get_player(AUDIO_PLAY_RATE, 1);

            audio_set_play_mode(AUDIO_PLAY_ON);
            audio_player_send(player, buf, n);
            audio_player_wait(player);
            audio_set_play_mode(AUDIO_PLAY_OFF);
        }
        pthread_mutex_unlock(&beep_mutex);
    }
    free(buf);
}

static void *beep_thread(void *arg)
{
    beep_job_t job = *(beep_job_t *)arg;

    free(arg);
    if (job.kind == BEEP_START) {
        /* Listening on the headphones: the headset microphone, ready
         * before the beep (the first time the headset changes to HFP). */
        job.bt = bt_audio_mic_begin(job.src, sizeof(job.src));
    }
    beep_play(job.kind);
    if (job.kind == BEEP_START) {
        scheduler_put(beep_done_ui, &job, sizeof(job));
    }
    return NULL;
}

static void beep(beep_t kind)
{
    beep_job_t *job = malloc(sizeof(*job));
    pthread_t   th;

    beep_job_t  none = {.kind = kind, .gen = listen_gen};

    if (!job || radio_get_state() != RADIO_RX) {
        free(job);
        if (kind == BEEP_START) {
            scheduler_put(beep_done_ui, &none, sizeof(none));
        }
        return;
    }
    *job = none;
    if (pthread_create(&th, NULL, beep_thread, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        if (kind == BEEP_START) {
            scheduler_put(beep_done_ui, &none, sizeof(none));
        }
    }
}

/* ---- the microphone ------------------------------------------------------- */

/* 16 kHz mono samples to the recogniser, and the peak of this command. */
static void send_pcm(const int16_t *s, size_t n)
{
    int peak = atomic_load(&audio_peak);

    while (n > 0) {
        uint16_t k = n > 1000 ? 1000 : (uint16_t)n;
        uint8_t  frame[3 + 2000];

        for (uint16_t i = 0; i < k; i++) {
            int a = abs(s[i]) * 100 / 32768;

            if (a > peak) {
                peak = a;
            }
        }
        frame[0] = 'A';
        memcpy(frame + 1, &k, 2);
        memcpy(frame + 3, s, (size_t)k * 2);
        /* one write, under PIPE_BUF: whole or not at all */
        if (write(to_child, frame, 3 + (size_t)k * 2) < 0 && errno != EAGAIN) {
            break;
        }
        s += k;
        n -= k;
    }
    atomic_store(&audio_peak, peak);
}

/* DSP thread. Mono 16 kHz floats, full scale 1.0. */
static void audio_cb(size_t n, float *x)
{
    if (!atomic_load(&audio_on) || to_child < 0) {
        return;
    }
    while (n > 0) {
        size_t  k = n > 1000 ? 1000 : n;
        int16_t s[1000];

        for (size_t i = 0; i < k; i++) {
            float v = x[i] * 32767.0f;

            if (v > 32767.0f) {
                v = 32767.0f;
            } else if (v < -32768.0f) {
                v = -32768.0f;
            }
            s[i] = (int16_t)v;
        }
        send_pcm(s, k);
        x += k;
        n -= k;
    }
}

/*
 * The Bluetooth headset's microphone, while listening plays into the
 * headphones (bt_audio.c): the commands are heard there and the answers
 * and beeps play there too. Read from its PulseAudio source at 16 kHz.
 */
static bool         mic_bt;             /* this listening uses the headset */
static char         bt_src[96];
static atomic_bool  bt_run;
static atomic_bool  bt_alive;      /* a capture thread exists (mic_close() may leave one) */
static pthread_t    bt_th;

static void *bt_capture(void *arg)
{
    static const pa_sample_spec spec = {.format = PA_SAMPLE_S16LE, .rate = RATE, .channels = 1};
    pa_buffer_attr attr = {
        .maxlength = (uint32_t)-1, .tlength = (uint32_t)-1, .prebuf = (uint32_t)-1,
        .minreq = (uint32_t)-1, .fragsize = RATE / 50 * 2,      /* 20 ms */
    };
    int            err = 0;
    pa_simple     *pa = pa_simple_new(NULL, "X6100 GUI", PA_STREAM_RECORD, (const char *)arg,
                                      "OpenVoiceCommand", &spec, NULL, &attr, &err);
    int16_t        buf[RATE / 50];

    if (!pa) {
        LV_LOG_ERROR("OVC: headset microphone %s: %s", (const char *)arg, pa_strerror(err));
        atomic_store(&bt_alive, false);
        return NULL;
    }
    while (atomic_load(&bt_run)) {
        if (pa_simple_read(pa, buf, sizeof(buf), &err) < 0) {
            LV_LOG_ERROR("OVC: headset microphone: %s", pa_strerror(err));
            break;
        }
        if (atomic_load(&audio_on) && to_child >= 0) {
            send_pcm(buf, sizeof(buf) / sizeof(buf[0]));
        }
    }
    pa_simple_free(pa);
    atomic_store(&bt_alive, false);
    return NULL;
}

/* VOX is off while a command is spoken, whichever microphone listens:
 * the radio's microphone hears the operator too, and nobody can tell
 * what the base board's VOX does in record mode. Back as set, but only
 * VOX_BACK_MS after listening has ended and the microphone path is as it
 * was: the last words of someone still talking are not to key it. */
#define VOX_BACK_MS 2000

static bool        vox_held;
static lv_timer_t *vox_timer;

static void vox_back_cb(lv_timer_t *t)
{
    (void)t;
    vox_timer = NULL;                   /* a one-shot: LVGL deletes it */
    vox_held = false;
    x6100_control_vox_set(param_i_get(cfg.vox.on()) != 0);
}

static void vox_hold(bool on)
{
    if (on) {
        if (vox_timer) {                /* the next command, soon after */
            lv_timer_del(vox_timer);
            vox_timer = NULL;
        }
        if (param_i_get(cfg.vox.on())) {
            x6100_control_vox_set(false);
            vox_held = true;
        }
    } else if (vox_held && !vox_timer) {
        vox_timer = lv_timer_create(vox_back_cb, VOX_BACK_MS, NULL);
        lv_timer_set_repeat_count(vox_timer, 1);
    }
}

static void mic_open(void)
{
    atomic_store(&audio_peak, 0);
    vox_hold(true);
    if (mic_bt && atomic_load(&bt_alive)) {
        /* the last capture is still stuck in a read (mic_close()) */
        mic_bt = false;
        bt_audio_mic_end();
    }
    if (mic_bt) {
        atomic_store(&bt_run, true);
        atomic_store(&audio_on, true);
        atomic_store(&bt_alive, true);
        if (pthread_create(&bt_th, NULL, bt_capture, bt_src) != 0) {
            atomic_store(&bt_alive, false);
            atomic_store(&bt_run, false);
            mic_bt = false;
            bt_audio_mic_end();
            /* falls back to the radio's microphone below */
        } else {
            return;
        }
    }
    if (param_i_get(cfg.voice.cmd_mic()) == VOICE_CMD_MIC_HAND) {
        audio_set_play_mode(AUDIO_PLAY_VOICE_REC);      /* hand microphone */
    } else {
        int gain = param_i_get(cfg.imic());

        x6100_control_hmic_set(0);
        x6100_control_imic_set((uint8_t)(gain > 0 ? gain : IMIC_GAIN));
        x6100_control_record_set(true);
    }
    if (audio_sub == AUDIO_SUB_INVALID) {
        audio_sub = dsp_audio_subscribe_float(audio_cb, RATE);
    }
    atomic_store(&audio_on, true);
    dsp_audio_set_active(audio_sub, true);
    radio_mute_speaker_for_command(true);   /* what it plays would reach the microphone */
}

static void mic_close(void)
{
    atomic_store(&audio_on, false);
    vox_hold(false);                    /* back later, not now */
    if (mic_bt) {
        struct timespec ts;

        atomic_store(&bt_run, false);
        /* A read is 20 ms; a headset that went away can leave it hanging,
         * and this is the UI thread: wait 300 ms at most, then let the
         * thread end by itself (bt_alive keeps the next listening off it). */
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 300 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        if (pthread_timedjoin_np(bt_th, NULL, &ts) != 0) {
            pthread_detach(bt_th);
        }
        mic_bt = false;
        bt_audio_mic_end();             /* the headphones play again */
        return;
    }
    dsp_audio_set_active(audio_sub, false);
    audio_set_play_mode(AUDIO_PLAY_OFF);                /* both mics as set */
    radio_mute_speaker_for_command(false);
}

/* ---- listening ------------------------------------------------------------ */

static void send_byte(char c)
{
    if (to_child >= 0) {
        ssize_t r;

        do {
            r = write(to_child, &c, 1);
        } while (r < 0 && errno == EINTR);
    }
}

static void stop_timer(void)
{
    if (timer) {
        lv_timer_del(timer);
        timer = NULL;
    }
}

static void finish(const char *why)
{
    stop_timer();
    if (state == V_LISTEN) {
        mic_close();
    }
    if (state == V_BEEP || state == V_LISTEN || state == V_FINAL) {
        state = V_READY;
        listen_gen++;                   /* a start beep still playing won't open the mic */
    }
    voice_hold(false);                  /* the answer may be spoken */
    if (why) {
        msg_update_text_fmt("#FFA040 OVC: %s", why);
        if (radio_get_state() == RADIO_RX) {    /* nothing to the modulator */
            voice_say_text_fmt("%s", why);
        }
    }
}

static void timer_cb(lv_timer_t *t)
{
    (void)t;
    if (radio_get_state() != RADIO_RX) {
        send_byte('S');
        finish("stopped, transmitting");
        return;
    }
    if (state == V_LISTEN) {
        if (lv_tick_elaps(t_start) >= LISTEN_MS) {
            mic_close();
            state = V_FINAL;
            t_start = lv_tick_get();
            /* Stopped listening. Here, not in a thread: done before any
             * answer is spoken, so the two never overlap. */
            beep_play(BEEP_END);
            send_byte('E');
            return;
        }
        /* the mic level, twice a second, until words come */
        if (!heard_any && (lv_tick_elaps(t_start) / 100) % 5 == 0) {
            msg_update_text_fmt("#00FF80 OVC: listening...  (mic %d%%)",
                                atomic_load(&audio_peak));
        }
    } else if (state == V_FINAL && lv_tick_elaps(t_start) >= ANSWER_WAIT_MS) {
        finish("not understood");       /* ovcd always answers: it must be stuck */
    }
}

static void listen_start(void)
{
    if (radio_get_state() != RADIO_RX) {
        msg_update_text_fmt("#FFA040 OVC: not while transmitting");
        return;
    }
    heard_any = false;
    send_byte('S');
    stop_timer();
    /* Speech under way ends now: at its end it would switch the
     * microphone path off under the command (AUDIO_PLAY_OFF). */
    voice_hold(true);
    state = V_BEEP;
    listen_gen++;
    msg_update_text_fmt("#00FF80 OVC: listening...");
    beep(BEEP_START);                   /* then beep_done_ui() opens the mic */
}

/* UI thread: the start beep is over, speak now. */
static void beep_done_ui(void *arg)
{
    const beep_job_t *job = arg;

    if (state != V_BEEP || job->gen != listen_gen) {
        if (job->bt) {
            bt_audio_mic_end();         /* cancelled meanwhile */
        }
        return;
    }
    mic_bt = job->bt;
    if (mic_bt) {
        snprintf(bt_src, sizeof(bt_src), "%s", job->src);
    }
    if (radio_get_state() != RADIO_RX) {
        if (mic_bt) {
            mic_bt = false;
            bt_audio_mic_end();
        }
        finish("stopped, transmitting");
        return;
    }
    mic_open();
    state = V_LISTEN;
    t_start = lv_tick_get();
    timer = lv_timer_create(timer_cb, 100, NULL);
}

/* ---- lines from the recogniser (UI thread) -------------------------------- */

typedef struct {
    char line[200];
} line_t;

static const cmd_t *find_cmd(const char *token)
{
    for (size_t i = 0; i < NCMDS; i++) {
        if (strcmp(cmds[i].token, token) == 0) {
            return &cmds[i];
        }
    }
    return NULL;
}

/* ovcd's decision on the command being said: carried out, or why not. */
static void answer(const char *l)
{
    if (strncmp(l, "C ", 2) == 0) {
        char        token[32];
        const char *phrase = strchr(l + 2, ' ');
        const cmd_t *c;

        snprintf(token, sizeof(token), "%.*s", phrase ? (int)(phrase - l - 2) : 31, l + 2);
        c = find_cmd(token);
        finish(NULL);
        if (c != NULL) {
            run(c, phrase ? phrase + 1 : token);
        }
    } else if (strncmp(l, "FREQ ", 5) == 0) {
        finish(NULL);
        set_freq((int32_t)atol(l + 5));
    } else if (strncmp(l, "POWER ", 6) == 0) {
        finish(NULL);
        set_power((int32_t)atol(l + 6));
    } else if (strcmp(l, "N QUIET") == 0) {
        finish("microphone too quiet, speak closer to it");
    } else if (strcmp(l, "N NOTCMD") == 0) {
        finish("not a command");
    } else if (strncmp(l, "N UNKNOWN", 9) == 0) {
        char buf[200];

        snprintf(buf, sizeof(buf), "not understood%s%s", l[9] == ' ' ? ": " : "",
                 l[9] == ' ' ? l + 10 : "");
        finish(buf);
    }
}

static void line_ui(void *arg)
{
    const char *l = ((line_t *)arg)->line;

    if (strncmp(l, "READY", 5) == 0) {
        LV_LOG_USER("voice: %s", l);
        state = V_READY;
        if (listen_when_ready) {
            listen_when_ready = false;
            listen_start();
        }
    } else if (strncmp(l, "ERR ", 4) == 0) {
        snprintf(fail_text, sizeof(fail_text), "%s", l + 4);
        finish(NULL);
        state = V_FAILED;
        msg_update_text_fmt("#FF4040 OVC: %s", fail_text);
        voice_say_text_fmt("%s", fail_text);
    } else if (strncmp(l, "H ", 2) == 0) {
        if (state == V_LISTEN || state == V_FINAL) {
            heard_any = true;
            msg_update_text_fmt("#00FF80 OVC: %s", l + 2);
        }
    } else if (l[0] == 'C' || strncmp(l, "FREQ ", 5) == 0 || strncmp(l, "POWER ", 6) == 0 ||
               l[0] == 'N') {
        if (state == V_LISTEN || state == V_FINAL) {
            answer(l);
        }
    } else if (strcmp(l, "EOF") == 0) {
        finish(NULL);
        if (state != V_FAILED) {
            snprintf(fail_text, sizeof(fail_text), "the recogniser stopped");
            msg_update_text_fmt("#FF4040 OVC: %s", fail_text);
            voice_say_text_fmt("%s", fail_text);
        }
        state = V_NONE;                 /* the next key press starts it again */
        listen_when_ready = false;
    }
}

static void *reader(void *arg)
{
    FILE  *f = fdopen((int)(intptr_t)arg, "r");
    line_t l;

    while (f && fgets(l.line, sizeof(l.line), f)) {
        l.line[strcspn(l.line, "\r\n")] = '\0';
        scheduler_put(line_ui, &l, sizeof(l));
    }
    if (f) {
        fclose(f);
    }
    if (child > 0) {
        waitpid(child, NULL, 0);
    }
    snprintf(l.line, sizeof(l.line), "EOF");
    scheduler_put(line_ui, &l, sizeof(l));
    return NULL;
}

/* ---- the recogniser process ----------------------------------------------- */

static bool exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0;
}

/* Where the recogniser is: its program, loader, libraries and model. */
typedef struct {
    char helper[64];
    char loader[64];
    char libs[64];
    char model[96];
} vosk_paths_t;

static bool find_vosk(vosk_paths_t *v)
{
    static const char *const dirs[] = {OVC_DIR_CARD, OVC_DIR_IMAGE};
    static const char *const models[] = {"model", "vosk-model-small-en-us-0.15"};

    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        snprintf(v->helper, sizeof(v->helper), "%s/bin/ovcd", dirs[i]);
        snprintf(v->loader, sizeof(v->loader), "%s/lib/ld-linux-armhf.so.3", dirs[i]);
        snprintf(v->libs, sizeof(v->libs), "%s/lib", dirs[i]);
        if (!exists(v->helper) || !exists(v->loader)) {
            continue;
        }
        for (size_t m = 0; m < sizeof(models) / sizeof(models[0]); m++) {
            snprintf(v->model, sizeof(v->model), "%s/%s", dirs[i], models[m]);
            if (exists(v->model)) {
                return true;
            }
        }
    }
    return false;
}

/* What ovcd may listen for: the tokens of cmds[], "frequency ..." and
 * "power ...". */
static char *token_list(void)
{
    size_t cap = 32;
    char  *s;

    for (size_t i = 0; i < NCMDS; i++) {
        cap += strlen(cmds[i].token) + 1;
    }
    s = malloc(cap);
    strcpy(s, "FREQ,POWER");
    for (size_t i = 0; i < NCMDS; i++) {
        strcat(s, ",");
        strcat(s, cmds[i].token);
    }
    return s;
}

static bool start_helper(void)
{
    int         in[2];
    int         out[2];
    static vosk_paths_t v;
    char       *tokens;
    pthread_t   th;

    if (!find_vosk(&v)) {
        snprintf(fail_text, sizeof(fail_text), "recogniser not installed");
        state = V_FAILED;
        return false;
    }
    if (pipe(in) < 0 || pipe(out) < 0) {
        snprintf(fail_text, sizeof(fail_text), "no pipe");
        state = V_FAILED;
        return false;
    }
    tokens = token_list();

    signal(SIGPIPE, SIG_IGN);           /* a write to a dead recogniser fails, no more */
    child = fork();
    if (child == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        for (int fd = 3; fd < 1024; fd++) {
            close(fd);
        }
        setpriority(PRIO_PROCESS, 0, 5);    /* the GUI and the DSP first */
        execl(v.loader, v.loader, "--library-path", v.libs, v.helper, v.model, tokens,
              (char *)NULL);
        _exit(127);
    }
    free(tokens);
    close(in[0]);
    close(out[1]);
    if (child < 0) {
        close(in[1]);
        close(out[0]);
        snprintf(fail_text, sizeof(fail_text), "cannot start the recogniser");
        state = V_FAILED;
        return false;
    }
    to_child = in[1];
    from_child = out[0];
    fcntl(to_child, F_SETFL, fcntl(to_child, F_GETFL) | O_NONBLOCK);
    fcntl(to_child, F_SETFD, FD_CLOEXEC);
    fcntl(from_child, F_SETFD, FD_CLOEXEC);
    pthread_create(&th, NULL, reader, (void *)(intptr_t)from_child);
    pthread_detach(th);
    state = V_LOADING;
    return true;
}

/* "ovcd --list TOKENS": no model is loaded, so it answers at once. */
#define LIST_TIMEOUT_MS 3000

static char *run_list(const vosk_paths_t *v)
{
    int     out[2];
    char   *tokens = token_list();
    char   *buf = NULL;
    size_t  len = 0;
    size_t  cap = 0;
    int     st = 0;
    pid_t   pid;

    if (pipe(out) < 0) {
        free(tokens);
        return NULL;
    }
    pid = fork();
    if (pid == 0) {
        int null = open("/dev/null", O_WRONLY);

        dup2(out[1], 1);
        if (null >= 0) {
            dup2(null, 2);
        }
        for (int fd = 3; fd < 1024; fd++) {
            close(fd);
        }
        execl(v->loader, v->loader, "--library-path", v->libs, v->helper, "--list", tokens,
              (char *)NULL);
        _exit(127);
    }
    free(tokens);
    close(out[1]);
    if (pid < 0) {
        close(out[0]);
        return NULL;
    }
    /* This runs on the UI thread (Settings > Voice): 3 s at most. ovcd
     * prints its list without loading the model, in well under that. */
    uint32_t t0 = lv_tick_get();
    bool     late = false;

    for (;;) {
        struct pollfd pfd = {.fd = out[0], .events = POLLIN};
        int32_t       left = LIST_TIMEOUT_MS - (int32_t)lv_tick_elaps(t0);
        ssize_t       r;
        int           pr;

        if (left <= 0 || (pr = poll(&pfd, 1, left)) == 0) {
            late = true;
            break;
        }
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (len + 4096 + 1 > cap) {
            char *nb = realloc(buf, cap ? cap * 2 : 16384);

            if (!nb) {
                break;
            }
            buf = nb;
            cap = cap ? cap * 2 : 16384;
        }
        r = read(out[0], buf + len, cap - len - 1);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            break;
        }
        len += (size_t)r;
    }
    close(out[0]);
    if (late) {
        LV_LOG_ERROR("OVC: ovcd --list took longer than %d ms", LIST_TIMEOUT_MS);
        kill(pid, SIGKILL);
    }
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    if (late) {
        free(buf);
        return NULL;
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || len == 0) {
        free(buf);
        return NULL;
    }
    buf[len] = '\0';
    return buf;
}

/* ---- public --------------------------------------------------------------- */

static bool key_has_action(void)
{
    ParamInt *keys[] = {
        cfg.keys.long_gen(), cfg.keys.long_app(), cfg.keys.long_key(), cfg.keys.long_msg(),
        cfg.keys.long_dfn(), cfg.keys.long_dfl(), cfg.keys.press_f1(), cfg.keys.press_f2(),
        cfg.keys.long_f1(),  cfg.keys.long_f2(),
    };

    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (param_i_get(keys[i]) == ACTION_VOICE_CMD) {
            return true;
        }
    }
    return false;
}

static void on_dialog_msg(void *s, lv_msg_t *m)
{
    window_open = lv_msg_get_id(m) == MSG_DIALOG_START;
}

void voice_cmd_init(void)
{
    vosk_paths_t v;

    atomic_store(&audio_on, false);
    lv_msg_subscribe(MSG_DIALOG_START, on_dialog_msg, NULL);
    lv_msg_subscribe(MSG_DIALOG_STOP, on_dialog_msg, NULL);
    /* By default the recogniser waits for the first press of the key. */
    if (param_i_get(cfg.voice.cmd_load()) == VOICE_CMD_LOAD_AT_START && key_has_action() && find_vosk(&v)) {
        start_helper();
    }
}

void voice_cmd_action(void)
{
    switch (state) {
        case V_BEEP:
        case V_LISTEN:
        case V_FINAL:
            send_byte('S');
            finish("cancelled");
            break;

        case V_NONE:
            if (!start_helper()) {
                msg_update_text_fmt("#FF4040 OVC: %s", fail_text);
                voice_say_text_fmt("%s", fail_text);
                break;
            }
            /* fall through */
        case V_LOADING:
            listen_when_ready = true;
            msg_update_text_fmt("#FFFFFF OVC: loading, a few seconds...");
            voice_say_text_fmt("Open Voice Command loading, a few seconds");
            break;

        case V_READY:
            listen_start();
            break;

        case V_FAILED:
            msg_update_text_fmt("#FF4040 OVC: %s", fail_text);
            voice_say_text_fmt("%s", fail_text);
            break;
    }
}

const char *voice_cmd_status(void)
{
    static char text[128];
    vosk_paths_t v;

    switch (state) {
        case V_NONE:
            return find_vosk(&v) ? "loads at the first press, in a few seconds"
                                 : "not installed in this image";
        case V_LOADING:
            return "loading, a few seconds...";
        case V_READY:
            return "ready";
        case V_BEEP:
        case V_LISTEN:
        case V_FINAL:
            return "listening";
        case V_FAILED:
            snprintf(text, sizeof(text), "%s", fail_text);
            return text;
    }
    return "";
}

char *voice_cmd_list(void)
{
    vosk_paths_t v;

    return find_vosk(&v) ? run_list(&v) : NULL;     /* voice_help.c keeps it */
}
