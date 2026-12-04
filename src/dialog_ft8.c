/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Xiegu X6100 LVGL GUI
 *
 *  Copyright (c) 2022-2023 Belousov Oleg aka R1CBU
 */

#include "dialog_ft8.h"

#include "app_ports.h"
#include "ft8/worker.h"
#include "ft8/msg_encode.h"
#include "ft8/qso.h"
#include "ft8/utils.h"
#include "lvgl/lvgl.h"
#include "dialog.h"
#include "styles.h"
#include "cfg/cfg_api.h"
#include "cfg/digital_modes.h"
#include "radio.h"
#include "audio.h"
#include "dsp.h"
#include "keyboard.h"
#include "events.h"
#include "buttons.h"
#include "psk_reporter.h"
#include "main_screen.h"
#include "spectrum.h"
#include "waterfall.h"
#include "lock_manager.h"
#include "qth/qth.h"
#include "msg.h"
#include "util.h"
#include "recorder.h"
#include "textarea_window.h"
#include "dsp.h"

#include "ft8/audio_worker.h"
#include "ft8/ft2.h"
#include "ft8/cq_scheduler.h"
#include "ft8_ui/table_view.h"
#include "ft8_ui/map_view.h"
#include "ft8/tx_worker.h"
#include "app_wf.h"
#include "widgets/lv_finder.h"

#include "ft8/worker.h"
#include "adif.h"
#include "ft8_udp.h"
#include "qso_log.h"
#include "dxcc.h"
#include "scheduler.h"
#include "digi_menu.h"
#include "ftx_freqs.h"
#include "band_plan.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <errno.h>
#include <ctype.h>

#define WIDTH           771

#define UNKNOWN_SNR     99

#define MAX_PWR         5.0f
/* The radio's filter is wider than the window the app works in, so its
 * roll-off falls outside what's shown and decoded. */
#define FTX_FILTER_LOW  100
#define FTX_FILTER_HIGH 3100
#define FTX_SHOWN_LOW   200
#define FTX_SHOWN_HIGH  3000

#define FT8_WIDTH_HZ    50
#define FT4_WIDTH_HZ    83
#define FT2_WIDTH_HZ    167

#define MAX_TX_START_DELAY 1.5f
/* A station picked by hand, as WSJT-X: up to 75 % into the slot (tx_worker.c
 * leaves out what's already past). FT4's 75 % is after its message has ended. */
#define PICKED_TX_START_FT8 11.25f
#define PICKED_TX_START_FT4 5.0f

/* ---- FT8 / FT4 / FT2 ------------------------------------------------
 * cfg.ft8.protocol: FTX_PROTOCOL_FT4 (0), FTX_PROTOCOL_FT8 (1) or
 * FTX_PROTOCOL_FT2 (2, ft8/ft2.h). */

static int ftx_mode(void) {
    return param_i_get(cfg.ft8.protocol());
}

static bool ftx_is_ft2(void) {
    return ftx_mode() == (int)FTX_PROTOCOL_FT2;
}

static const char *ftx_mode_name(void) {
    switch (ftx_mode()) {
        case FTX_PROTOCOL_FT8: return "FT8";
        case FTX_PROTOCOL_FT4: return "FT4";
        default:               return "FT2";
    }
}

static int ftx_width_hz(void) {
    switch (ftx_mode()) {
        case FTX_PROTOCOL_FT8: return FT8_WIDTH_HZ;
        case FTX_PROTOCOL_FT4: return FT4_WIDTH_HZ;
        default:               return FT2_WIDTH_HZ;
    }
}

/* A transmission may start this late into its slot. FT2 lasts 2.52 s
 * and must end inside the 3.75 s slot. A CQ or an automatic reply would
 * rather wait for a slot it can fill. */
static float ftx_max_tx_start(bool picked) {
    if (ftx_is_ft2()) return 0.8f;
    if (!picked) return MAX_TX_START_DELAY;
    return ftx_mode() == FTX_PROTOCOL_FT4 ? PICKED_TX_START_FT4 : PICKED_TX_START_FT8;
}

static qso_log_mode_t ftx_log_mode(void) {
    switch (ftx_mode()) {
        case FTX_PROTOCOL_FT8: return MODE_FT8;
        case FTX_PROTOCOL_FT4: return MODE_FT4;
        default:               return MODE_FT2;
    }
}

typedef enum {
    RX_PROCESS,
    TX_PROCESS,
} ft8_state_t;

/* ft8_cell_type_t and cell_data_t live in ft8_ui/table_view.h */

/* slot_info_t lives in ft8/audio_worker.h */

static ft8_state_t state = RX_PROCESS;
static SubjectInt *tx_enabled;
static SubjectInt *cq_enabled;
static bool        tx_time_slot;
static bool        tx_picked;       /* the operator chose this station just now */

/* tx_msg and tx_time_slot: written by the GUI, the decoder and the TX
 * thread (ft8/tx_worker.c), so under tx_mux */
static ftx_tx_msg_t    tx_msg;
static pthread_mutex_t tx_mux = PTHREAD_MUTEX_INITIALIZER;
/* What is on the air, and a message found too late to swap in (the TX
 * thread only) */
static char            tx_on_air[sizeof(tx_msg.msg)];
static int32_t         tx_on_air_freq;
static char            tx_not_swapped[sizeof(tx_msg.msg)];
/* Counts the stops (tx_stop_done); a transmission started before one ends */
static atomic_uint     tx_stop_seq;
static unsigned        tx_seq_at_start;

/* The lv_table widget is owned by ft8_ui/table_view; expose its handle as
 * `table` so existing fade/group/anim call sites need no rename. */
#define table (table_view_obj())

static lv_timer_t *timer = NULL;
static lv_anim_t   fade;
static bool        fade_run        = false;
static bool        disable_buttons = false;

#define PSK_MIN_STEP 5
#define PSK_KNOB_MS  4000       /* the MFK sets the time this long after the button */
static lv_obj_t   *psk_knob;
static lv_timer_t *psk_knob_timer;
static int         psk_up = -1; /* last told: listening, or no connection */

static lv_obj_t *finder;
static lv_obj_t *waterfall;

/* Audio capture, decimation, FFT, decoder thread and stop-flag plumbing
 * all live in ft8/audio_worker.c. The dialog just creates/destroys the
 * worker and exposes a handful of callbacks. */
static audio_worker_t *audio_worker = NULL;

static adif_log         ft8_log;
static FTxQsoProcessor *qso_processor;

static double cur_lat, cur_lon;

static int32_t filter_low, filter_high;

static float base_gain_offset;

static uint32_t dsp_audio_sub_id = AUDIO_SUB_INVALID;

/* NR, NB and the notches: off on the radio while the app is open, as in JS8 */
static Observer *dsp_watch[4];
static int      saved_filter_low, saved_filter_high;
static bool     filter_saved;

static void construct_cb(lv_obj_t *parent);
static void key_cb(lv_event_t * e);
static void destruct_cb();
static void audio_cb(unsigned int n, float *samples);
static void rotary_cb(int32_t diff, uint16_t dt);

/* audio_worker callbacks (run on worker thread). UI mutations must go
 * through scheduler_put() to land on the LVGL task. */
static void on_message_cb(const char *text, int snr, float freq_hz, float time_sec,
                          const slot_info_t *info, void *ctx);
static void on_slot_end_cb(const slot_info_t *info, void *ctx);
static void on_tick_cb(const slot_info_t *info, bool new_slot,
                       float sec_since_slot_start, void *ctx);
/* The TX thread's (ft8/tx_worker.c) */
static void tx_tick_cb(bool odd, float sec_since_slot_start, void *ctx);

static const char * cq_all_label_getter();
static const char * protocol_label_getter();
static const char * tx_cq_label_getter();
static const char * tx_call_label_getter();
static const char * hold_freq_label_getter();
static const char * auto_label_getter();

static void show_cq_all_cb(struct button_data_t *btn_data);
static void mode_ft4_ft8_cb(struct button_data_t *btn_data);
static void tx_cq_en_dis_cb(struct button_data_t *btn_data);
static void tx_call_en_dis_cb(struct button_data_t *btn_data);

static void hold_tx_freq_cb(struct button_data_t *btn_data);
static void mode_auto_cb(struct button_data_t *btn_data);
static void cq_modifier_cb(struct button_data_t *btn_data);
static void time_sync(struct button_data_t *btn_data);
static void freq_list_cb(struct button_data_t *btn_data);

static void force_save_qso(struct button_data_t *btn_data);
static const char * map_label_getter();
static const char * psk_label_getter();
static void psk_cb(struct button_data_t *btn_data);
static void psk_hold_cb(struct button_data_t *btn_data);
static void psk_update(void);
static void show_map_cb(struct button_data_t *btn_data);
static void map_mode_cb(struct button_data_t *btn_data);
static void add_msg_cb(void *data);

static void on_table_press(const cell_data_t *cell_data);
static void on_table_close(void);
static void on_table_vol_change(int32_t delta);

static void keyboard_open();
static bool keyboard_cancel_cb();
static bool keyboard_ok_cb();
static void keyboard_close();

static void add_info(const char * fmt, ...);
static void add_tx_text(const char * text);
static bool get_time_slot(struct timespec now, float *time_since_start);


// button label is current state, press action and name - next state

static buttons_page_t btn_page_1;
static buttons_page_t btn_page_2;
static buttons_page_t btn_page_3;

static button_data_t button_page_1 = { .type=BTN_TEXT, .label = "(Page: 1:3)", .press = button_next_page_cb, .next=&btn_page_2};
static button_data_t button_show_cq_all = { .type=BTN_TEXT_FN, .label_fn = cq_all_label_getter, .press = show_cq_all_cb};
static button_data_t button_mode_ft4_ft8 = { .type=BTN_TEXT_FN, .label_fn = protocol_label_getter, .press = mode_ft4_ft8_cb};
static button_data_t button_tx_cq_en_dis = { .type=BTN_TEXT_FN, .label_fn = tx_cq_label_getter, .press = tx_cq_en_dis_cb };
static button_data_t button_tx_call_en_dis = { .type=BTN_TEXT_FN, .label_fn = tx_call_label_getter, .press = tx_call_en_dis_cb};

static button_data_t button_page_2 = { .type=BTN_TEXT, .label = "(Page: 2:3)", .press = button_next_page_cb, .next=&btn_page_3};
static button_data_t button_hold_freq = { .type=BTN_TEXT_FN, .label_fn = hold_freq_label_getter, .press = hold_tx_freq_cb };
static button_data_t button_auto_en_dis = { .type=BTN_TEXT_FN, .label_fn = auto_label_getter, .press = mode_auto_cb };
static button_data_t button_force_save = { .type=BTN_TEXT, .label = "Force QSO\nsave", .press = force_save_qso };
static button_data_t button_show_map = { .type=BTN_TEXT_FN, .label_fn = map_label_getter, .press = show_map_cb, .hold = map_mode_cb };

static button_data_t button_page_3 = { .type=BTN_TEXT, .label = "(Page: 3:3)", .press = button_next_page_cb, .next=&btn_page_1};
static button_data_t button_cq_mod = { .type=BTN_TEXT, .label = "CQ\nModifier", .press = cq_modifier_cb };
static button_data_t button_time_sync = { .type=BTN_TEXT, .label = "Time\nSync", .press = time_sync };

static button_data_t button_psk = { .type=BTN_TEXT_FN, .label_fn = psk_label_getter, .press = psk_cb, .hold = psk_hold_cb };
static button_data_t button_freq_list = { .type=BTN_TEXT, .label = "Freq\nlist", .press = freq_list_cb };

static buttons_page_t btn_page_1 = {
    {&button_page_1, &button_show_cq_all, &button_mode_ft4_ft8, &button_tx_cq_en_dis, &button_tx_call_en_dis}
};

static buttons_page_t btn_page_2 = {
    {&button_page_2, &button_hold_freq, &button_auto_en_dis, &button_force_save, &button_show_map}
};

static buttons_page_t btn_page_3 = {
    {&button_page_3, &button_cq_mod, &button_time_sync, &button_psk, &button_freq_list}
};

static bool back_cb(void);

static dialog_t dialog = {
    .run = false,
    .construct_cb = construct_cb,
    .destruct_cb = destruct_cb,
    .rotary_cb = rotary_cb,
    .key_cb = key_cb,
    .back_cb = back_cb,
};

dialog_t *dialog_ft8 = &dialog;

/* ---- WSJT-X datagrams over UDP (ft8_udp.c) -----------------------------
 *
 * Status goes out whenever something a logger shows has changed - RX/TX,
 * the audio offset, the dial, the station being worked - and with every
 * heartbeat. One 250 ms timer compares and sends, so no existing code
 * path has to call it and turning the finder cannot burst packets.
 * Every ft8_udp_send_* returns at once when UDP is off. */

#define UDP_POLL_MS        250
#define UDP_HEARTBEAT_POLLS 60      /* 15 s, as WSJT-X */

static lv_timer_t *udp_timer = NULL;
static uint32_t    udp_polls = 0;
static int         udp_last_state = -1;
static int32_t     udp_last_df = -1;
static int64_t     udp_last_freq = -1;
static char        udp_last_dx[16];

static const char *udp_mode_str(void) {
    return ftx_mode_name();
}

/* The QSO partner is not exposed by the qso processor, but the pending TX
 * message always starts with it ("DXCALL MYCALL ..."), except for CQ. */
static void udp_current_dx_call(char *out, size_t out_sz) {
    size_t      i = 0;
    char        msg[sizeof(tx_msg.msg)];
    const char *src = msg;

    pthread_mutex_lock(&tx_mux);
    strcpy(msg, tx_msg.msg);
    pthread_mutex_unlock(&tx_mux);

    out[0] = '\0';
    if (src[0] == '\0') return;

    /* "<W1ABC> KF0QGT/6Y RR73" (a non-standard own call): W1ABC */
    if (src[0] == '<') src++;
    while (src[i] && src[i] != ' ' && src[i] != '>' && i < out_sz - 1) {
        out[i] = src[i];
        i++;
    }
    out[i] = '\0';

    if (strcmp(out, "CQ") == 0) out[0] = '\0';
}

static void udp_status_send(void) {
    char dx_call[16];
    char my_call[PARAM_TEXT_MAX];
    char my_grid[PARAM_TEXT_MAX];
    uint32_t df = (uint32_t)param_i_get(cfg.ft8.tx_freq());

    udp_current_dx_call(dx_call, sizeof(dx_call));
    param_t_get_into(cfg.callsign(), my_call, sizeof(my_call));
    param_t_get_into(cfg.qth(), my_grid, sizeof(my_grid));

    ft8_udp_send_status((uint64_t)cparam_i_get(cfg.cur.fg_freq()), udp_mode_str(),
                        my_call, my_grid, dx_call,
                        df,                         /* rx df (audio offset) */
                        df,                         /* tx df                */
                        state == TX_PROCESS,        /* transmitting */
                        state != TX_PROCESS);       /* decoding     */

    udp_last_state = (int)state;
    udp_last_df = (int32_t)df;
    udp_last_freq = (int64_t)cparam_i_get(cfg.cur.fg_freq());
    snprintf(udp_last_dx, sizeof(udp_last_dx), "%s", dx_call);
}

static void udp_timer_cb(lv_timer_t *t) {
    char dx_call[16];

    (void)t;

    if (++udp_polls >= UDP_HEARTBEAT_POLLS) {
        udp_polls = 0;
        ft8_udp_send_heartbeat();
        udp_status_send();
        return;
    }

    udp_current_dx_call(dx_call, sizeof(dx_call));
    if ((int)state != udp_last_state ||
        param_i_get(cfg.ft8.tx_freq()) != udp_last_df ||
        (int64_t)cparam_i_get(cfg.cur.fg_freq()) != udp_last_freq ||
        strcmp(dx_call, udp_last_dx) != 0) {
        udp_status_send();
    }
}

static void save_qso(const char *remote_callsign, const char *remote_grid, const int r_snr, const int s_snr) {
    time_t now = time(NULL);

    char * canonized_call = util_canonize_callsign(remote_callsign, false);
    qso_log_record_t qso = qso_log_record_create(
        PARAM_T_GET(cfg.callsign()),
        canonized_call,
        now, ftx_log_mode(),
        s_snr, r_snr, cparam_i_get(cfg.cur.fg_freq()), NULL, NULL,
        PARAM_T_GET(cfg.qth()), remote_grid
    );
    free(canonized_call);

    adif_add_qso(ft8_log, qso);

    // Save QSO to sqlite log
    qso_log_record_save(qso);

    /* Tell UDP listeners: the structured QSO Logged and the ADIF form, a
     * valid record (band from frequency, empty fields omitted). */
    {
        char my_call[PARAM_TEXT_MAX], my_grid[PARAM_TEXT_MAX];

        param_t_get_into(cfg.callsign(), my_call, sizeof(my_call));
        param_t_get_into(cfg.qth(), my_grid, sizeof(my_grid));
        ft8_udp_log_qso(now, qso.remote_call, remote_grid,
                        (uint64_t)cparam_i_get(cfg.cur.fg_freq()), udp_mode_str(),
                        s_snr, r_snr, (int)param_f_get(cfg.pwr()),
                        my_call, my_grid);
    }

    if (strlen(remote_grid) >= 4) {
        double lat, lon, dist;
        qth_str_to_pos(remote_grid, &lat, &lon);
        dist = qth_pos_dist(lat, lon, cur_lat, cur_lon);
        msg_schedule_long_text_fmt("Saved QSO de %s %d %d (%.0f km)", remote_callsign, s_snr, r_snr, dist);
    } else {
        msg_schedule_long_text_fmt("Saved QSO de %s %d %d", remote_callsign, s_snr, r_snr);
    }

    lv_finder_clear_cursor(finder);
}

/* Every way of stopping TX ends with this, after what it changes: a
 * transmission the TX thread had just decided on stops too. */
static void tx_stop_done(void) {
    atomic_fetch_add(&tx_stop_seq, 1);
}

static bool tx_msg_pending(void) {
    pthread_mutex_lock(&tx_mux);
    bool pending = tx_msg.msg[0] != '\0';
    pthread_mutex_unlock(&tx_mux);
    return pending;
}

static void worker_init() {
    qso_processor = ftx_qso_processor_init(PARAM_T_GET(cfg.callsign()), PARAM_T_GET(cfg.qth()),
                                           save_qso,
                                           param_i_get(cfg.ft8.max_repeats()));
    ftx_qso_processor_set_local_standard(qso_processor, ftx_call_is_standard(PARAM_T_GET(cfg.callsign())));
    ftx_worker_set_own_call(PARAM_T_GET(cfg.callsign()));

    audio_worker_cb_t cb = {
        .on_message  = on_message_cb,
        .on_psd      = NULL,        /* the waterfall listens itself (app_wf.c) */
        .on_slot_end = on_slot_end_cb,
        .on_tick     = on_tick_cb,
        .ctx         = NULL,
    };
    audio_worker = audio_worker_create(
        FTX_CAPTURE_RATE,
        param_i_get(cfg.ft8.protocol()),
        filter_low, filter_high,
        &cb);
    if (audio_worker) {
        audio_worker_start(audio_worker);
    }
    tx_worker_start(tx_tick_cb, NULL);
}

static void worker_done() {
    state = RX_PROCESS;     /* a transmission stops (tx_should_abort_cb) */
    pthread_mutex_lock(&tx_mux);
    tx_msg.msg[0] = '\0';
    pthread_mutex_unlock(&tx_mux);
    tx_stop_done();
    tx_worker_stop();

    if (audio_worker) {
        audio_worker_destroy(audio_worker);
        audio_worker = NULL;
    }
    radio_set_modem(false);

    if (qso_processor) {
        ftx_qso_processor_delete(qso_processor);
        qso_processor = NULL;
    }
    lv_finder_clear_cursor(finder);
}

/* Table widget lifecycle, draw, scroll and message insertion all live
 * in ft8_ui/table_view.c. The dialog only owns the surrounding state. */

static void key_cb(lv_event_t * e) {
    uint32_t key = *((uint32_t *) lv_event_get_param(e));

    switch (key) {
        case LV_KEY_ESC:
            on_table_close();
            break;

        case KEY_VOL_LEFT_EDIT:
        case KEY_VOL_LEFT_SELECT:
            radio_change_vol(-1);
            break;

        case KEY_VOL_RIGHT_EDIT:
        case KEY_VOL_RIGHT_SELECT:
            radio_change_vol(1);
            break;
    }
}

/* The receive filter, either way round: each edge is validated against the
 * other, so the one that stays clear of the other's old value goes first. */
static void rx_filter_set(int low, int high) {
    if (low < cparam_i_get(cfg.filter.high())) {
        cparam_i_set(cfg.filter.low(), low);
        cparam_i_set(cfg.filter.high(), high);
    } else {
        cparam_i_set(cfg.filter.high(), high);
        cparam_i_set(cfg.filter.low(), low);
    }
}

static void destruct_cb() {
    digi_menu_close();      /* the Freq list goes with the window: not left behind in digi_menu.c */
    dsp_audio_set_active(dsp_audio_sub_id, false);
    keyboard_close();
    worker_done();

    /* After worker_done(): the decoder thread, which also sends, has
     * stopped, so the socket can go. */
    if (udp_timer) {
        lv_timer_del(udp_timer);
        udp_timer = NULL;
    }
    ft8_udp_deinit();

    psk_reporter_watch(NULL, NULL, NULL, NULL);
    if (psk_knob_timer) {
        lv_timer_del(psk_knob_timer);
        psk_knob_timer = NULL;
    }
    psk_knob = NULL;        /* deleted with the window */
    psk_up   = -1;

    map_view_destroy();     /* its objects go with the window */
    table_view_destroy();

    app_wf_stop();          /* also turns the main screen's back on */
    waterfall_set_enabled(true);
    spectrum_set_enabled(true);

    for (unsigned i = 0; i < sizeof(dsp_watch) / sizeof(dsp_watch[0]); i++) {
        if (dsp_watch[i]) param_unsubscribe(dsp_watch[i]);
        dsp_watch[i] = NULL;
    }
    if (filter_saved) {
        rx_filter_set(saved_filter_low, saved_filter_high);
        filter_saved = false;
    }
    radio_set_rx_dsp_off(false);

    mem_load(MEM_BACKUP_ID);

    lm_set_mode(false);
    lm_set_ab(false);
    lm_set_freq(false);
    lm_set_band(false);

    radio_set_pwr(param_f_get(cfg.pwr()));
    adif_log_close(ft8_log);

    tx_worker_destruct();
}

static void load_band(int8_t dir) {
    cfg_digital_type_t type;
    switch (param_i_get(cfg.ft8.protocol())) {
        case FTX_PROTOCOL_FT8:
            type = CFG_DIG_TYPE_FT8;
            lv_finder_set_width(finder, FT8_WIDTH_HZ);
            break;

        case FTX_PROTOCOL_FT4:
            type = CFG_DIG_TYPE_FT4;
            lv_finder_set_width(finder, FT4_WIDTH_HZ);
            break;

        default:    /* FT2 */
            type = CFG_DIG_TYPE_FT2;
            lv_finder_set_width(finder, FT2_WIDTH_HZ);
            break;
    }
    bool res = cfg_digital_load(dir, type);
    if (res) {
        msg_update_text_fmt("%s", cfg_digital_label_get());
    }
    psk_update();
}

/// @brief Clean waterfall and table
static void clean_screen() {
    table_view_reset();
    map_view_clear();
    map_view_set_title(ftx_mode_name());
    app_wf_clear();

    int32_t *c = malloc(sizeof(int32_t));
    *c = LV_KEY_UP;

    lv_event_send(table, LV_EVENT_KEY, c);
}

static void band_cb(lv_event_t * e) {
    int8_t dir;

    if (lv_event_get_code(e) == EVENT_BAND_UP) {
        dir = 1;
    } else {
        dir = -1;
    }

    load_band(dir);

    worker_done();
    worker_init();
    clean_screen();
}

/*
 * Freq list (page 3): every FT8 or FT4 frequency WSJT-X knows for these
 * bands (ftx_freqs.c), the standard ones and the others, such as where
 * DXpeditions run Fox and Hound. The band buttons keep stepping through
 * the standard ones. The list starts on the frequency closest to the dial.
 */
static ftx_freq_t freq_list[DIGI_MENU_MAX];
static int        freq_list_n;

static void freq_label(const ftx_freq_t *f, char *out, size_t size) {
    const char *band = band_plan_band_name(f->hz);

    snprintf(out, size, "%s %s%s%s", ftx_mode_name(), band ? band : "", f->what ? " " : "",
             f->what ? f->what : "");
}

static void freq_list_pick(int item, void *ctx) {
    char label[48];

    (void)ctx;
    if (item < 0 || item >= freq_list_n) {
        return;
    }
    freq_label(&freq_list[item], label, sizeof(label));
    cfg_digital_set((int32_t)freq_list[item].hz, x6100_mode_usb_dig, label);
    msg_update_text_fmt("%s", label);
    psk_update();

    worker_done();
    worker_init();
    clean_screen();
}

static void freq_list_cb(struct button_data_t *btn_data) {
    static char text[DIGI_MENU_MAX][64];      /* digi_menu's ITEM_LEN */
    const char *items[DIGI_MENU_MAX];
    char        title[64];
    uint32_t    dial = (uint32_t)cparam_i_get(cfg.cur.fg_freq());
    int         protocol = param_i_get(cfg.ft8.protocol());

    (void)btn_data;
    if (digi_menu_is_open()) {
        digi_menu_close();
        return;
    }
    freq_list_n = ftx_freqs(protocol, band_plan_region(), freq_list, DIGI_MENU_MAX);
    if (freq_list_n == 0) {
        msg_update_text_fmt("%s: one frequency per band, on the band buttons", ftx_mode_name());
        return;
    }
    for (int i = 0; i < freq_list_n; i++) {
        char label[40];

        freq_label(&freq_list[i], label, sizeof(label));
        snprintf(text[i], sizeof(text[i]), "%s%2u.%03u.%u  %s", freq_list[i].hz == dial ? "* " : "  ",
                 (unsigned)(freq_list[i].hz / 1000000), (unsigned)(freq_list[i].hz / 1000 % 1000),
                 (unsigned)(freq_list[i].hz / 100 % 10), label);
        items[i] = text[i];
    }
    snprintf(title, sizeof(title), "%s frequencies: MFK to choose, press to tune", ftx_mode_name());
    digi_menu_open(dialog.obj, title, items, freq_list_n, freq_list_pick, NULL, NULL);
    digi_menu_select(ftx_freqs_closest(freq_list, freq_list_n, dial));
}

static void msg_timer(lv_timer_t *t) {
    lv_anim_set_values(&fade, lv_obj_get_style_opa_layered(table, 0), LV_OPA_COVER);
    lv_anim_start(&fade);
    timer = NULL;
}

static void fade_anim(void * obj, int32_t v) {
    lv_obj_set_style_opa_layered(obj, v, 0);
}

static void fade_ready(lv_anim_t * a) {
    fade_run = false;
}

static void set_freq(uint32_t freq) {
    if (freq > filter_high) {
        freq = filter_high;
    }

    if (freq < filter_low) {
        freq = filter_low;
    }

    param_i_set(cfg.ft8.tx_freq(), freq);

    lv_finder_set_value(finder, freq);
    lv_obj_invalidate(finder);
}

static void rotary_cb(int32_t diff, uint16_t dt) {
    /* Faster turns move further, as before the knob handed over each click
     * on its own (then 4-5 clicks in 30 ms moved 5 Hz each, 6 or more
     * 10 Hz). dt is the time per click in ms, 0 when unknown. */
    if (dt > 0 && dt <= 5) {
        diff *= 10;
    } else if (dt > 0 && dt < 8) {
        diff *= 5;
    }
    uint32_t f = param_i_get(cfg.ft8.tx_freq()) + diff;
    f = limit(f, filter_low, filter_high - ftx_width_hz());

    set_freq(f);

    if (!fade_run) {
        fade_run = true;
        lv_anim_set_values(&fade, lv_obj_get_style_opa_layered(table, 0), LV_OPA_TRANSP);
        lv_anim_start(&fade);
    }

    if (timer) {
        lv_timer_reset(timer);
    } else {
        timer = lv_timer_create(msg_timer, 1000, NULL);
        lv_timer_set_repeat_count(timer, 1);
    }

}

/* NR, NB, DNF or DNF auto changed while the app is open: on whichever thread
 * changed it (CAT's own), so radio calls only, nothing on the screen. */
static void dsp_held_cb(Subject *subj, void *user_data) {
    (void)subj;
    (void)user_data;
    radio_set_rx_dsp_off(true);
}

static void construct_cb(lv_obj_t *parent) {
    dialog.obj = dialog_init(parent);

    /* FT8 dialog owns the full screen + audio pipe; main_screen's spectrum
     * and waterfall are not visible, so skip their DSP cost entirely. The
     * companion lv_obj_invalidate() in tx_info handles the side effect of
     * losing the spectrum redraw that previously refreshed PWR/SWR bars. */
    waterfall_set_enabled(false);
    spectrum_set_enabled(false);

    lv_obj_add_event_cb(dialog.obj, band_cb, EVENT_BAND_UP, NULL);
    lv_obj_add_event_cb(dialog.obj, band_cb, EVENT_BAND_DOWN, NULL);

    // Fill subjects for buttons
    button_show_cq_all.subj = (Subject*)cfg.ft8.show_all();
    button_mode_ft4_ft8.subj = (Subject*)cfg.ft8.protocol();
    button_hold_freq.subj = (Subject*)cfg.ft8.hold_freq();
    button_auto_en_dis.subj = (Subject*)cfg.ft8.auto_mode();

    if (!cq_enabled) {
        cq_enabled = subject_i_create(false);
        button_tx_cq_en_dis.subj = (Subject*)cq_enabled;
    } else {
        subject_i_set(cq_enabled, false);
    }
    if (!tx_enabled) {
        tx_enabled = subject_i_create(true);
        button_tx_call_en_dis.subj = (Subject*)tx_enabled;
    }
    buttons_load_page(&btn_page_1);

    /* Audio pipeline (cbuffer/firdecim/spgramcf/decoder thread) is created
     * lazily inside worker_init() -> audio_worker_create(). */

    /* Waterfall */

    /* The shared waterfall (app_wf.c, as JS8's) shows through this box,
     * started below once the filter is known. */
    waterfall = lv_obj_create(dialog.obj);
    lv_obj_remove_style_all(waterfall);
    lv_obj_clear_flag(waterfall, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(waterfall, WIDTH, 325);
    lv_obj_set_pos(waterfall, 13, 13);

    /* Freq finder */

    finder = lv_finder_create(waterfall);

    lv_finder_set_width(finder, 50);
    lv_finder_set_value(finder, param_i_get(cfg.ft8.tx_freq()));

    lv_obj_set_size(finder, WIDTH, 325);
    lv_obj_set_pos(finder, 0, 0);

    lv_obj_set_style_radius(finder, 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(finder, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(finder, LV_OPA_0, LV_PART_MAIN);

    lv_obj_set_style_bg_color(finder, style.colors.mark, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(finder, LV_OPA_50, LV_PART_INDICATOR);

    lv_obj_set_style_border_width(finder, 1, LV_PART_INDICATOR);
    lv_obj_set_style_border_color(finder, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_border_opa(finder, LV_OPA_50, LV_PART_INDICATOR);

    /* Table */

    table_view_build(dialog.obj, 13, 13 + 55, WIDTH, 325 - 55);

    /* Settings > Interface > Decoder text. Compact: 12 rows, sony_28
     * (line height 20) with 1 px padding = 22 px rows in the 270 px
     * table. Large: 8 rows, the dialog font as it is (sony_36 + 3 + 3 =
     * 34 px). Read when the window opens. */
    if (param_i_get(cfg.ui.digi_compact())) {
        lv_obj_set_style_text_font(table, &sony_28, LV_PART_ITEMS);
        lv_obj_set_style_pad_top(table, 1, LV_PART_ITEMS);
        lv_obj_set_style_pad_bottom(table, 1, LV_PART_ITEMS);
    }
    table_view_set_press_cb(on_table_press);
    table_view_actions_t tv_actions = {
        .on_close      = on_table_close,
        .on_vol_change = on_table_vol_change,
    };
    table_view_set_actions(&tv_actions);
    /* Settings > Interface > FT8/FT4 info: distance, country or both. */
    table_view_set_info((table_view_info_t)param_i_get(cfg.ui.ft8_info()));

    /* Fade */

    lv_anim_init(&fade);
    lv_anim_set_var(&fade, table);
    lv_anim_set_time(&fade, 250);
    lv_anim_set_exec_cb(&fade, fade_anim);
    lv_anim_set_ready_cb(&fade, fade_ready);

    /* * */

    lv_group_add_obj(keyboard_group, table);
    lv_group_set_editing(keyboard_group, true);

    mem_save(MEM_BACKUP_ID);
    load_band(0);

    /* The radio's filter while the app is open (your own comes back on
     * close): a little wider than the window shown. */
    saved_filter_low  = cparam_i_get(cfg.filter.low());
    saved_filter_high = cparam_i_get(cfg.filter.high());
    filter_saved      = true;
    rx_filter_set(FTX_FILTER_LOW, FTX_FILTER_HIGH);

    filter_low = FTX_SHOWN_LOW;
    filter_high = FTX_SHOWN_HIGH;

    lv_finder_set_range(finder, filter_low, filter_high);

    const app_wf_cfg_t wf_cfg = {.lo_hz = filter_low, .hi_hz = filter_high};
    if (!app_wf_start(waterfall, &wf_cfg)) msg_update_text_fmt("No memory for the waterfall");

    qth_str_to_pos(PARAM_T_GET(cfg.qth()), &cur_lat, &cur_lon);

    lm_set_ab(true);
    lm_set_mode(true);
    lm_set_freq(true);
    lm_set_band(true);

    /* The base applies noise reduction, the noise blanker and the notches in
     * DIGI modes too, and they damage steady tones (the auto-notch goes for
     * exactly those). Off while the app is open, radio only, the settings
     * kept; turned on meanwhile (CAT, a front-panel control): off again. */
    radio_set_rx_dsp_off(true);
    dsp_watch[0] = subject_subscribe((Subject *)cfg.dsp.nr(), dsp_held_cb, NULL);
    dsp_watch[1] = subject_subscribe((Subject *)cfg.dsp.nb(), dsp_held_cb, NULL);
    dsp_watch[2] = subject_subscribe((Subject *)cfg.dsp.dnf(), dsp_held_cb, NULL);
    dsp_watch[3] = subject_subscribe((Subject *)cfg.dsp.dnf_auto(), dsp_held_cb, NULL);

    // setup tx_worker (with lower sample rate), before worker_init() starts its thread
    tx_worker_construct(&app_ports, AUDIO_PLAY_RATE / 8);

    worker_init();

    if (dsp_audio_sub_id == AUDIO_SUB_INVALID) {
        dsp_audio_sub_id = dsp_audio_subscribe_float(audio_cb, FTX_CAPTURE_RATE);
    }
    dsp_audio_set_active(dsp_audio_sub_id, true);

    /* Logger */
    ft8_log = adif_log_init("/mnt/ft_log.adi");

    /* WSJT-X compatible datagrams over UDP (GridTracker, JTAlert, ...). */
    ft8_udp_init();
    udp_polls = 0;
    udp_last_state = -1;
    ft8_udp_send_heartbeat();
    udp_status_send();
    udp_timer = lv_timer_create(udp_timer_cb, UDP_POLL_MS, NULL);
    if (ft8_udp_is_enabled()) {
        msg_schedule_text_fmt("UDP -> %s:%u", ft8_udp_host(), ft8_udp_port());
    }

    if (param_f_get(cfg.pwr()) > MAX_PWR) {
        radio_set_pwr(MAX_PWR);
        msg_schedule_text_fmt("Power was limited to %0.0fW", MAX_PWR);
    }

    // setup gain offset
    float target_pwr = LV_MIN(param_f_get(cfg.pwr()), MAX_PWR);
    if (x6100_control_get_base_ver().rev >= 3) {
        // patched firmware has a true power control
        base_gain_offset = -9.4f;
    } else {
        base_gain_offset = -16.4f + log10f(target_pwr) * 10.0f;
    }
}

/* Buttons */

const char *cq_all_label_getter() {
    static char buf[32];
    sprintf(buf, "Show:\n%s", param_i_get(cfg.ft8.show_all()) ? "All": "CQ");
    return buf;
}

const char *protocol_label_getter() {
    static char buf[32];
    sprintf(buf, "Mode:\n%s", ftx_mode_name());
    return buf;
}

const char *tx_cq_label_getter() {
    static char buf[32];
    sprintf(buf, "TX CQ:\n%s", subject_i_get(cq_enabled) ? "Enabled": "Disabled");
    return buf;
}

const char *tx_call_label_getter() {
    static char buf[32];
    sprintf(buf, "TX Call:\n%s", subject_i_get(tx_enabled) ? "Enabled": "Disabled");
    return buf;
}

const char *hold_freq_label_getter() {
    static char buf[32];
    sprintf(buf, "Hold Freq:\n%s", param_i_get(cfg.ft8.hold_freq()) ? "Enabled": "Disabled");
    return buf;
}

const char *auto_label_getter() {
    static char buf[32];
    sprintf(buf, "Auto:\n%s", param_i_get(cfg.ft8.auto_mode()) ? "Enabled": "Disabled");
    return buf;
}

/* ---- Show: Map (ft8_ui/map_view.c) ------------------------------------ */

/* Every message for the list goes to the map too (both on the LVGL thread). */
static void add_msg_cb(void *data) {
    table_view_add_msg_cb(data);
    map_view_add((const cell_data_t *)data);
}

/* With Show: CQ the list leaves out other stations' QSOs; the map still
 * shows who is on the air and with whom. */
static void map_only_cb(void *data) {
    map_view_add((const cell_data_t *)data);
}

static const char *map_label_getter() {
    return map_view_shown() ? "Show:\nList" : "Show:\nMap";
}

static void show_map_cb(struct button_data_t *btn_data) {
    if (disable_buttons) return;
    const map_view_actions_t actions = {
        .waterfall     = waterfall,
        .on_press      = on_table_press,
        .on_close      = on_table_close,
        .on_vol_change = on_table_vol_change,
    };
    map_view_set_title(ftx_mode_name());
    if (map_view_show(dialog.obj, table, !map_view_shown(), &actions) && map_view_shown())
        msg_update_text_fmt("Map: turn MFK to pick a station, press to call it. Hold: Auto/Close-in/World");
    buttons_refresh(btn_data);
}

/* "back" (OpenVoiceCommand) on the map: the list again, as Show: List;
 * ESC there would close the window. */
static bool back_cb(void) {
    if (!map_view_shown() || disable_buttons) return false;
    show_map_cb(&button_show_map);
    return true;
}

/* Held: the map's view, Auto -> Close-in -> World. */
static void map_mode_cb(struct button_data_t *btn_data) {
    (void)btn_data;
    if (disable_buttons || !map_view_shown()) return;
    msg_update_text_fmt("Map: %s", map_view_next_mode());
}

/* ---- PSK Reporter: who hears you, on the map ---- */

static void psk_on_spot(const char *call, const char *grid, int snr, int64_t when) {
    map_view_heard_you(call, grid, snr, when);
}

/* -1: nothing to report yet. The map says who heard you only while listening. */
static void psk_set_up(int up) {
    psk_up = up;
    map_view_set_you_up(up == 1);
}

static void psk_on_state(bool up) {
    if (psk_up == (int)up) return;
    psk_set_up(up);
    msg_update_text_fmt("PSK Reporter: %s", up ? "listening for who hears you" : "no connection, trying again");
}

/* What's wanted now: band and mode change here, and it's off outside the bands. */
static void psk_update(void) {
    static const psk_reporter_cb_t cb = {.on_spot = psk_on_spot, .on_state = psk_on_state};
    bool on = param_i_get(cfg.ft8.psk());
    const char *band = on ? psk_reporter_band(cparam_i_get(cfg.cur.fg_freq())) : NULL;
    map_view_set_you_minutes(on ? param_i_get(cfg.ft8.psk_min()) : 0);
    if (!band) psk_set_up(-1);
    psk_reporter_watch(PARAM_T_GET(cfg.callsign()), band, ftx_mode_name(), &cb);
}

static const char * psk_label_getter() {
    static char buf[32];
    if (param_i_get(cfg.ft8.psk()))
        snprintf(buf, sizeof(buf), "PSK Rep:\n%d min", (int)param_i_get(cfg.ft8.psk_min()));
    else
        snprintf(buf, sizeof(buf), "PSK Rep:\nOff");
    return buf;
}

/* The MFK back to whatever had it (unless something else took it since). */
static void psk_knob_end_cb(lv_timer_t *t) {
    (void)t;
    psk_knob_timer = NULL;
    if (!psk_knob) return;
    bool had = lv_group_get_focused(keyboard_group) == psk_knob;
    lv_group_remove_obj(psk_knob);
    if (!had) return;
    if (map_view_shown()) {
        map_view_focus();
    } else {
        lv_group_focus_obj(table);
        lv_group_set_editing(keyboard_group, true);
    }
}

static void psk_knob_key_cb(lv_event_t *e) {
    uint32_t key = *((uint32_t *) lv_event_get_param(e));
    int      dir = 0;
    switch (key) {
        case LV_KEY_RIGHT:
        case LV_KEY_DOWN:
            dir = 1;
            break;
        case LV_KEY_LEFT:
        case LV_KEY_UP:
            dir = -1;
            break;
        case LV_KEY_ESC:
            if (psk_knob_timer) lv_timer_ready(psk_knob_timer);
            return;
        case KEY_VOL_LEFT_EDIT:
        case KEY_VOL_LEFT_SELECT:
            radio_change_vol(-1);
            return;
        case KEY_VOL_RIGHT_EDIT:
        case KEY_VOL_RIGHT_SELECT:
            radio_change_vol(1);
            return;
        default:
            return;
    }
    int m = LV_CLAMP(PSK_MIN_STEP, (int)param_i_get(cfg.ft8.psk_min()) + dir * PSK_MIN_STEP, 60);
    param_i_set(cfg.ft8.psk_min(), m);
    map_view_set_you_minutes(m);
    msg_update_text_fmt("PSK Reporter: lines stay %d min", m);
    buttons_refresh(&button_psk);
    if (psk_knob_timer) lv_timer_reset(psk_knob_timer);
}

/* For a few seconds the MFK sets the time, in the list or on the map. */
static void psk_knob_start(void) {
    if (!psk_knob) {
        psk_knob = lv_obj_create(dialog.obj);
        lv_obj_remove_style_all(psk_knob);
        lv_obj_set_size(psk_knob, 0, 0);
        lv_obj_add_event_cb(psk_knob, psk_knob_key_cb, LV_EVENT_KEY, NULL);
    }
    if (lv_obj_get_group(psk_knob) != keyboard_group) lv_group_add_obj(keyboard_group, psk_knob);
    lv_group_focus_obj(psk_knob);
    lv_group_set_editing(keyboard_group, true);
    if (psk_knob_timer) {
        lv_timer_reset(psk_knob_timer);
    } else {
        psk_knob_timer = lv_timer_create(psk_knob_end_cb, PSK_KNOB_MS, NULL);
        lv_timer_set_repeat_count(psk_knob_timer, 1);
    }
    msg_update_text_fmt("PSK Reporter: turn MFK to set how long lines stay (%d min)", (int)param_i_get(cfg.ft8.psk_min()));
}

static void psk_cb(struct button_data_t *btn_data) {
    if (disable_buttons) return;
    bool on = !param_i_get(cfg.ft8.psk());
    if (on && strlen(PARAM_T_GET(cfg.callsign())) < 3) {
        msg_update_text_fmt("PSK Reporter: set your callsign first");
        return;
    }
    param_i_set(cfg.ft8.psk(), on);
    psk_set_up(-1);
    if (!on) map_view_forget_you();
    psk_update();
    buttons_refresh(btn_data);
    if (on) psk_knob_start();
    else msg_update_text_fmt("PSK Reporter off");
}

/* Held, while on: the time, without switching it off and on. */
static void psk_hold_cb(struct button_data_t *btn_data) {
    (void)btn_data;
    if (disable_buttons || !param_i_get(cfg.ft8.psk())) return;
    psk_knob_start();
}

static void show_cq_all_cb(struct button_data_t *btn_data) {
    if (disable_buttons) return;
    param_i_set(cfg.ft8.show_all(), !param_i_get(cfg.ft8.show_all()));
}

static void mode_ft4_ft8_cb(struct button_data_t *btn_data) {
    if (disable_buttons) return;

    /* FT8 -> FT4 -> FT2 -> FT8 */
    int proto = param_i_get(cfg.ft8.protocol());
    if (proto == FTX_PROTOCOL_FT8)
        proto = FTX_PROTOCOL_FT4;
    else if (proto == FTX_PROTOCOL_FT4)
        proto = FTX_PROTOCOL_FT2;
    else {
        proto = FTX_PROTOCOL_FT8;
    }
    worker_done();          /* the TX thread stops before the mode changes */
    param_i_set(cfg.ft8.protocol(), proto);
    subject_i_set(cq_enabled, false);

    worker_init();
    clean_screen();
    load_band(0);
}

static void mode_auto_cb(struct button_data_t *btn_data) {
    if (disable_buttons) return;
    bool new_val = !param_i_get(cfg.ft8.auto_mode());
    param_i_set(cfg.ft8.auto_mode(), new_val);
    ftx_qso_processor_set_auto(qso_processor, new_val);
}

static void hold_tx_freq_cb(struct button_data_t *btn_data) {
    if (disable_buttons) return;
    param_i_set(cfg.ft8.hold_freq(), !param_i_get(cfg.ft8.hold_freq()));
}

static void tx_cq_en_dis_cb(struct button_data_t *btn_data) {
    if (disable_buttons) return;

    if (!subject_i_get(cq_enabled)){
        if (strlen(PARAM_T_GET(cfg.callsign())) == 0) {
            msg_schedule_text_fmt("Call sign required");
            return;
        }
        if (!ftx_call_is_usable(PARAM_T_GET(cfg.callsign()))) {
            msg_schedule_text_fmt("Callsign %s is too long for FT8/FT4", PARAM_T_GET(cfg.callsign()));
            return;
        }
        subject_i_set(cq_enabled, true);
        subject_i_set(tx_enabled, true);

        pthread_mutex_lock(&tx_mux);
        cq_make_message(PARAM_T_GET(cfg.callsign()), PARAM_T_GET(cfg.qth()), PARAM_T_GET(cfg.ft8.cq_modifier()), tx_msg.msg);

        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        float time_since_slot_start;
        tx_time_slot = !get_time_slot(now, &time_since_slot_start);
        if (time_since_slot_start < ftx_max_tx_start(false)) {
            tx_time_slot = !tx_time_slot;
        }
        tx_picked = false;

        if (tx_msg.msg[2] == '_') {
            msg_schedule_text_fmt("Next TX: CQ %s", tx_msg.msg + 3);
        } else {
            msg_schedule_text_fmt("Next TX: %s", tx_msg.msg);
        }
        tx_msg.repeats = param_i_get(cfg.ft8.max_repeats());
        ftx_qso_processor_reset(qso_processor);
        pthread_mutex_unlock(&tx_mux);
        lv_finder_clear_cursor(finder);
    } else {
        if (state == TX_PROCESS) {
            state = RX_PROCESS;
        }
        subject_i_set(cq_enabled, false);
        pthread_mutex_lock(&tx_mux);
        tx_msg.msg[0] = '\0';
        pthread_mutex_unlock(&tx_mux);
        tx_stop_done();
    }
}

static void tx_call_en_dis_cb(struct button_data_t *btn_data) {
    if (disable_buttons)
        return;

    if (!subject_i_get(tx_enabled)) {
        if (strlen(PARAM_T_GET(cfg.callsign())) == 0) {
            msg_schedule_text_fmt("Call sign required");
            return;
        }
        if (!ftx_call_is_usable(PARAM_T_GET(cfg.callsign()))) {
            msg_schedule_text_fmt("Callsign %s is too long for FT8/FT4", PARAM_T_GET(cfg.callsign()));
            return;
        }
        subject_i_set(tx_enabled, true);
    } else {
        if (state == TX_PROCESS) {
            state = RX_PROCESS;
        }
        tx_picked = false;
        subject_i_set(tx_enabled, false);
        tx_stop_done();
    }
}

static void tx_call_off() {
    state     = RX_PROCESS;
    tx_picked = false;
    subject_i_set(tx_enabled, false);
    tx_stop_done();
}

static void cq_modifier_cb(struct button_data_t *btn_data) {
    if (disable_buttons) return;
    keyboard_open();
}

static void time_sync(struct button_data_t *btn_data) {
    /* Pressed as a slot is heard to start: put the clock on the nearest
     * slot boundary, to the fraction of a second (FT2's slots start at
     * .25, .5 and .75 s, and FT2 allows 0.8 s). */
    struct timespec tp;
    clock_gettime(CLOCK_REALTIME, &tp);
    double sec       = (double)(tp.tv_sec % 60) + tp.tv_nsec / 1e9;
    double slot_time = ftx_slot_time(param_i_get(cfg.ft8.protocol()));
    double drift     = fmod(sec + slot_time / 2, slot_time) - slot_time / 2;
    int64_t ns       = (int64_t)tp.tv_sec * 1000000000LL + tp.tv_nsec - (int64_t)llround(drift * 1e9);

    tp.tv_sec  = (time_t)(ns / 1000000000LL);
    tp.tv_nsec = (long)(ns % 1000000000LL);

    int res = clock_settime(CLOCK_REALTIME, &tp);
    if (res != 0)
    {
        LV_LOG_ERROR("Can't set system time: %s\n", strerror(errno));
        return;
    }
}

static void force_save_qso(struct button_data_t *btn_data) {
    if (ftx_qso_processor_can_save_qso(qso_processor)) {
        ftx_qso_processor_force_save_qso(qso_processor);
    } else {
        msg_schedule_text_fmt("Can't save incomplete QSO");
    }
}

static void on_table_press(const cell_data_t *cell_data) {
    if (state == TX_PROCESS) {
        tx_call_off();
        return;
    }

    if ((cell_data == NULL) ||
        (cell_data->cell_type == CELL_TX_MSG) ||
        (cell_data->cell_type == CELL_RX_INFO) ||
        (cell_data->cell_type == CELL_START_QSO)
    ) {
        msg_schedule_text_fmt("What should I do about it?");
        return;
    }

    char next_tx[sizeof(tx_msg.msg)];

    pthread_mutex_lock(&tx_mux);
    ftx_qso_processor_start_qso(qso_processor, (ftx_msg_meta_t *)&cell_data->meta, &tx_msg);
    strcpy(next_tx, tx_msg.msg);
    if (next_tx[0]) {
        if (!param_i_get(cfg.ft8.hold_freq())) {
            set_freq(cell_data->meta.freq_hz);
        }
        tx_time_slot = !cell_data->odd;
        tx_picked    = true;
    }
    pthread_mutex_unlock(&tx_mux);

    if (next_tx[0]) {
        lv_finder_set_cursor(finder, cell_data->meta.freq_hz);
        subject_i_set(tx_enabled, true);
        {
            cell_data_t cd;
            cd.cell_type = CELL_START_QSO;
            snprintf(cd.text, sizeof(cd.text), "Start QSO with %s", cell_data->meta.call_de);
            scheduler_put(add_msg_cb, &cd, sizeof(cell_data_t));
        }
        msg_schedule_text_fmt("Next TX: %s", next_tx);
    } else {
        msg_schedule_text_fmt("Invalid message");
        tx_call_off();
    }
}

/* The RFG knob's press (ESC), as JS8: the first stops TX, sending or waiting
 * for its slot; the next closes the app. */
static void on_table_close(void) {
    if (state == TX_PROCESS || subject_i_get(cq_enabled) || (tx_msg_pending() && subject_i_get(tx_enabled))) {
        tx_call_off();
        subject_i_set(cq_enabled, false);
        pthread_mutex_lock(&tx_mux);
        tx_msg.msg[0] = '\0';
        pthread_mutex_unlock(&tx_mux);
        tx_stop_done();
        msg_update_text_fmt("TX stopped");
        return;
    }
    dialog_destruct(&dialog);
}

static void on_table_vol_change(int32_t delta) {
    radio_change_vol(delta);
}

static void keyboard_open() {
    lv_group_remove_obj(table);
    textarea_window_open(keyboard_ok_cb, keyboard_cancel_cb);
    lv_obj_t *text = textarea_window_text();

    lv_textarea_set_accepted_chars(text,
        "0123456789"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    );

    if (strlen(PARAM_T_GET(cfg.ft8.cq_modifier())) > 0) {
        textarea_window_set(PARAM_T_GET(cfg.ft8.cq_modifier()));
    } else {
        lv_obj_t *text = textarea_window_text();
        lv_textarea_set_placeholder_text(text, " CQ modifier");
    }
    disable_buttons = true;
}

static void keyboard_close() {
    textarea_window_close();
    if (map_view_shown()) {
        map_view_focus();   /* the hidden list stays out of the MFK group */
    } else {
        lv_group_add_obj(keyboard_group, table);
        lv_group_set_editing(keyboard_group, true);
    }
    disable_buttons = false;
}

static bool keyboard_cancel_cb() {
    keyboard_close();
    return true;
}

static bool keyboard_ok_cb() {
    char *cq_mod = (char *)textarea_window_get();
    if ((strlen(cq_mod) > 0) && !is_cq_modifier(cq_mod)) {
        msg_schedule_text_fmt("Unsupported CQ modifier");
        return false;
    }
    param_t_set(cfg.ft8.cq_modifier(), cq_mod);
    keyboard_close();
    return true;
}

static void audio_cb(size_t n, float *samples) {
    if (state == RX_PROCESS) {
        audio_worker_feed(audio_worker, n, samples);
    }
}

static bool get_time_slot(struct timespec now, float *sec_since_start) {
    return ftx_slot_pos(param_i_get(cfg.ft8.protocol()), now, sec_since_start);
}


/* CQ message composition has moved to ft8/cq_scheduler.c
 * (see cq_make_message()). */

/* TX waveform synthesis + per-block ALC gain correction live in
 * ft8/tx_worker.c. The dialog owns the per-session abort flag and what
 * should be on the air: a decode that moves the QSO on while a message is
 * going out swaps it, as WSJT-X does, while the far end can still get the
 * new one whole and a late start would be allowed. On another frequency
 * this one stops and the TX thread starts the new one at once. */
static bool tx_should_abort_cb(void *ctx) {
    (void)ctx;
    struct timespec now;
    float           sec;
    char            next_tx[sizeof(tx_msg.msg)];

    if (state != TX_PROCESS || atomic_load(&tx_stop_seq) != tx_seq_at_start) {
        return true;
    }
    clock_gettime(CLOCK_REALTIME, &now);
    bool odd = get_time_slot(now, &sec);
    if (sec >= ftx_max_tx_start(false)) {
        return false;
    }

    /* Never waits while sending: the decoder holds the lock through a QSO
     * save (the SD card); the next part looks again */
    if (pthread_mutex_trylock(&tx_mux) != 0) {
        return false;
    }
    strcpy(next_tx, tx_msg.msg);
    bool moved_on   = next_tx[0] && tx_time_slot == odd && strcmp(next_tx, tx_on_air) != 0 &&
                      strcmp(next_tx, tx_not_swapped) != 0;
    /* Each decode's frequency differs by a few Hz: only a move off the
     * signal's own width is another frequency */
    bool other_freq = abs((int)param_i_get(cfg.ft8.tx_freq()) - (int)tx_on_air_freq) > ftx_width_hz();
    pthread_mutex_unlock(&tx_mux);

    if (!moved_on) {
        return false;
    }
    if (other_freq) {
        return true;
    }
    if (tx_worker_swap(next_tx)) {
        strcpy(tx_on_air, next_tx);
        add_tx_text(next_tx);
    } else {
        strcpy(tx_not_swapped, next_tx);
    }
    return false;
}

/**
 * Add INFO message to the table
 */
static void add_info(const char * fmt, ...) {
    va_list     args;
    cell_data_t  cell_data;
    cell_data.cell_type = CELL_RX_INFO;

    va_start(args, fmt);
    vsnprintf(cell_data.text, sizeof(cell_data.text), fmt, args);
    va_end(args);

    scheduler_put(add_msg_cb, &cell_data, sizeof(cell_data_t));
}

/**
 * Add TX message to the table
 */
static void add_tx_text(const char * text) {
    cell_data_t  cell_data;
    cell_data.cell_type = CELL_TX_MSG;

    strncpy(cell_data.text, text, sizeof(cell_data.text) - 1);
    if (strncmp(cell_data.text, "CQ_", 3) == 0) {
        cell_data.text[2] = ' ';
    }
    scheduler_put(add_msg_cb, &cell_data, sizeof(cell_data_t));
}

/**
 * Parse and add RX messages to the table
 */
static void add_rx_text(int16_t snr, const char * text, slot_info_t *s_info, float freq_hz, float time_sec) {

    ftx_msg_meta_t meta;
    /* The parser fills call_de only for the messages it knows. */
    memset(&meta, 0, sizeof(meta));
    meta.freq_hz = freq_hz;
    meta.time_sec = time_sec;
    char old_msg[sizeof(tx_msg.msg)];
    char next_tx[sizeof(tx_msg.msg)];

    /* The message, its frequency and slot change together: the TX thread
     * may swap a message going out for it (tx_should_abort_cb). */
    pthread_mutex_lock(&tx_mux);
    strcpy(old_msg, tx_msg.msg);
    ftx_qso_processor_add_rx_text(qso_processor, text, snr, &meta, &tx_msg);
    strcpy(next_tx, tx_msg.msg);
    bool changed = (next_tx[0] != '\0') && (strcmp(old_msg, next_tx) != 0);
    if (changed) {
        if (!param_i_get(cfg.ft8.hold_freq())) {
            set_freq(freq_hz);
        }
        tx_time_slot = !s_info->odd;
        tx_picked    = false;
    }
    pthread_mutex_unlock(&tx_mux);

    if (changed) {
        lv_finder_set_cursor(finder, meta.freq_hz);
        msg_schedule_text_fmt("Next TX: %s", next_tx);
        if (subject_i_get(cq_enabled)) {
            subject_i_set(cq_enabled, false);
        }
    }

    ft8_cell_type_t cell_type;
    bool            map_only = false;
    if (meta.to_me) {
        cell_type = CELL_RX_TO_ME;
    } else if (meta.type == FTX_MSG_TYPE_CQ) {
        cell_type = CELL_RX_CQ;
    } else {
        cell_type = CELL_RX_MSG;
        map_only  = !param_i_get(cfg.ft8.show_all());
    }

    cell_data_t  cell_data;
    if (meta.type == FTX_MSG_TYPE_CQ) {
        cell_data.worked_type = qso_log_search_worked(
            meta.call_de,
            ftx_log_mode(),
            qso_log_freq_to_band(cparam_i_get(cfg.cur.fg_freq()))
        );
    }

    cell_data.cell_type = cell_type;
    strncpy(cell_data.text, text, sizeof(cell_data.text) - 1);
    cell_data.meta = meta;
    /* Country of the sender, from the call (cty.dat), as in JTDX. */
    cell_data.country[0]    = '\0';
    cell_data.cty_prefix[0] = '\0';
    if (meta.type != FXT_MSG_TYPE_OTHER && meta.call_de[0] != '\0') {
        const char *name, *prefix;
        if (dxcc_lookup(meta.call_de, &name, &prefix)) {
            snprintf(cell_data.country, sizeof(cell_data.country), "%s", name);
            snprintf(cell_data.cty_prefix, sizeof(cell_data.cty_prefix), "%s", prefix);
        }
    }
    cell_data.odd = s_info->odd;
    if (PARAM_T_GET(cfg.qth())[0] != 0) {
        if (strlen(meta.grid) > 0) {
            double lat, lon;
            qth_str_to_pos(meta.grid, &lat, &lon);
            cell_data.dist = qth_pos_dist(lat, lon, cur_lat, cur_lon);
        } else {
            cell_data.dist = 0;
        }
    } else {
        cell_data.dist = 0;
    }
    scheduler_put(map_only ? map_only_cb : add_msg_cb, (void*)&cell_data, sizeof(cell_data_t));
}

/* ---- audio_worker callbacks (run on the worker thread) ---------------- */

static void on_message_cb(const char *text, int snr, float freq_hz, float time_sec,
                          const slot_info_t *info, void *ctx) {
    (void)ctx;

    /* Mirror the decode to WSJT-X compatible listeners before the UI
     * work, so they see it promptly. Worker thread; the emitter only
     * builds a datagram on the stack and hands it to a non-blocking
     * socket. */
    ft8_udp_send_decode_at(info->start_ms, true,
                        param_i_get(cfg.ft8.protocol()) == FTX_PROTOCOL_FT8 ? "~" : "+",
                        text, (int32_t)snr, time_sec, (uint32_t)(freq_hz + 0.5f));

    add_rx_text((int16_t)snr, text, (slot_info_t *)info, freq_hz, time_sec);
}

/**
 * Helper function to update UI in main thread
 */

static void on_slot_end_cb(const slot_info_t *info, void *ctx) {
    (void)info;
    (void)ctx;
    if (qso_processor) {
        ftx_qso_processor_start_new_slot(qso_processor);
    }
}

/* On the TX thread (ft8/tx_worker.c), at each slot's start and every
 * 100 ms: keys on time, whatever the decoder is doing (it may still be on
 * the slot just ended; tx_should_abort_cb takes what it finds late). */
static void tx_tick_cb(bool odd, float sec_since_slot_start, void *ctx) {
    (void)ctx;
    unsigned seq = atomic_load(&tx_stop_seq);     /* before anything is looked at */

    if (!subject_i_get(tx_enabled)) {
        return;
    }
    pthread_mutex_lock(&tx_mux);
    bool go = tx_msg.msg[0] != '\0' && tx_time_slot == odd && sec_since_slot_start < ftx_max_tx_start(tx_picked);
    if (go) {
        strcpy(tx_on_air, tx_msg.msg);
        tx_on_air_freq    = (int32_t)param_i_get(cfg.ft8.tx_freq());
        tx_not_swapped[0] = '\0';
        tx_seq_at_start   = seq;
    }
    pthread_mutex_unlock(&tx_mux);
    if (!go) {
        return;
    }

    state = TX_PROCESS;
    add_tx_text(tx_on_air);
    /* tx_worker sends at FT8_TX_AUDIO_HZ with the VFO moved to put it on tx_freq */
    app_wf_set_tx_shift(tx_on_air_freq - FT8_TX_AUDIO_HZ);
    bool sent = tx_worker_run(tx_on_air, tx_on_air_freq, base_gain_offset, tx_should_abort_cb, NULL);
    state = RX_PROCESS;
    if (!sent) {
        return;     /* stopped, or the next message goes out now */
    }

    pthread_mutex_lock(&tx_mux);
    tx_picked = false;      /* only the first TX after a pick can start late */
    if (strcmp(tx_msg.msg, tx_on_air) == 0) {   /* not moved on meanwhile */
        if (tx_msg.repeats > 0) {
            tx_msg.repeats--;
        }
        if (tx_msg.repeats == 0) {
            if (strncmp(tx_msg.msg, "CQ", 2) == 0) {
                subject_i_set(cq_enabled, false);
            }
            tx_msg.msg[0] = '\0';
        }
    }
    pthread_mutex_unlock(&tx_mux);
}

static void on_tick_cb(const slot_info_t *info, bool new_slot,
                       float sec_since_slot_start, void *ctx) {
    (void)info;
    (void)sec_since_slot_start;
    (void)ctx;

    bool have_tx_msg = tx_msg_pending();

    /* No state change here: the TX thread may have keyed already */
    if (new_slot) {
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);

        /* FT2: an RX line every 3.75 s would fill the table; one for the
         * slot starting on 0, 15, 30 or 45 s, as FT8's (the other slots
         * start 3.75, 7.5 and 11.25 s after those). */
        if ((!have_tx_msg || !subject_i_get(tx_enabled)) &&
            (!ftx_is_ft2() || now.tv_sec % 15 < 3)) {
            struct tm *ts = localtime(&now.tv_sec);
            add_info("RX %s %02i:%02i:%02i", cfg_digital_label_get(),
                     ts->tm_hour, ts->tm_min, ts->tm_sec);
        }
    }
}
