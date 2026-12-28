#include "settings_widgets.h"

#include <string.h>

#include <string>

#include "../voice.h"
#include "../voice_cmd.h"
#include "../voice_help.h"

/***** VOICE *****/

static void make_voice(SettingsPage &page) {
    uint8_t   col = 1;
    lv_obj_t *obj;

    page.label("Voice mode");

    obj = page.dropdown_int(page.grid, *cfg.voice.mode(), " Off \n When LCD off \n Always");

    lv_obj_set_size(obj, SMALL_6, 56);
    lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_START, 1, 6, LV_GRID_ALIGN_CENTER, page.row, 1);
    lv_obj_center(obj);

    /* * */

    page.row++;
    page.label("Voice rate, pitch, volume");

    obj = page.spinbox_int(page.grid, *cfg.voice.rate(), 50, 150, "Voice rate");

    lv_spinbox_set_digit_format(obj, 3, 0);
    lv_spinbox_set_digit_step_direction(obj, LV_DIR_LEFT);
    lv_obj_set_size(obj, SMALL_2, 56);
    lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_START, col, 2, LV_GRID_ALIGN_CENTER, page.row, 1);
    col += 2;

    obj = page.spinbox_int(page.grid, *cfg.voice.pitch(), 50, 150, "Voice pitch");

    lv_spinbox_set_digit_format(obj, 3, 0);
    lv_spinbox_set_digit_step_direction(obj, LV_DIR_LEFT);
    lv_obj_set_size(obj, SMALL_2, 56);
    lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_START, col, 2, LV_GRID_ALIGN_CENTER, page.row, 1);
    col += 2;

    obj = page.spinbox_int(page.grid, *cfg.voice.volume(), 50, 150, "Voice volume");

    lv_spinbox_set_digit_format(obj, 3, 0);
    lv_spinbox_set_digit_step_direction(obj, LV_DIR_LEFT);
    lv_obj_set_size(obj, SMALL_2, 56);
    lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_START, col, 2, LV_GRID_ALIGN_CENTER, page.row, 1);
    col += 2;

    page.row++;
}

static void make_voice_lang(SettingsPage &page) {
    page.label("Voice type");

    std::string options = "";
    for (auto &&item : voice_item) {
        options += " " + std::string(item.label) + " \n";
    }
    options[options.size() - 1] = '\0';

    lv_obj_t *obj = page.dropdown_int(page.grid, *cfg.voice.lang(), options.c_str());

    lv_obj_set_size(obj, SMALL_6, 56);
    lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_START, 1, 6, LV_GRID_ALIGN_CENTER, page.row, 1);
    lv_obj_center(obj);

    page.row++;
}

/***** OPENVOICECOMMAND (voice_cmd.c, voice_help.c) *****/

/*
 * Everything about OpenVoiceCommand is on this page: its two settings, a
 * Press & Speak button, and how to use it with every command, in a font
 * larger than the rest of the text it came from (sony_22): it is meant
 * for operators who see little. Each line of the text takes the focus in
 * turn (MFK), and with Voice mode on it is read out; a press of the MFK
 * reads it again.
 */
#define HELP_FONT    sony_36
#define HELP_HEADING 0x00FF80

static lv_obj_t   *status_label;
static lv_timer_t *status_timer;

/* "OpenVoiceCommand load" is a few pixels wider than the label column at
 * the page's font: closer letters keep both names whole. */
static void ovc_label(SettingsPage &page, const char *text) {
    lv_obj_t *obj = page.label(text);

    lv_obj_set_style_text_letter_space(obj, -1, 0);
}

/* A line is read a moment after it takes the focus, if it still has it.
 * Leaving the page deletes its objects one by one, and each deleted
 * focused object hands the focus on: read at once, the lines it lands
 * on would be read out while the page goes. */
static lv_obj_t   *say_obj;
static lv_timer_t *say_timer;

static void say_focused_cb(lv_timer_t *t) {
    (void)t;
    say_timer = nullptr;                /* a one-shot: LVGL deletes it */
    if (say_obj && lv_obj_is_valid(say_obj) && lv_obj_has_state(say_obj, LV_STATE_FOCUSED)) {
        if (lv_obj_check_type(say_obj, &lv_label_class)) {
            voice_say_text_fmt("%s", lv_label_get_text(say_obj));
        } else {
            voice_say_text_fmt("Press and speak");
        }
    }
    say_obj = nullptr;
}

static void say_later(lv_obj_t *obj) {
    say_obj = obj;
    if (say_timer) {
        lv_timer_reset(say_timer);
    } else {
        say_timer = lv_timer_create(say_focused_cb, 150, nullptr);
        lv_timer_set_repeat_count(say_timer, 1);
    }
}

static void say_line_cb(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target(e);

    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        voice_say_text_fmt("%s", lv_label_get_text(obj));   /* a press: at once */
    } else {
        say_later(obj);
    }
}

static void speak_cb(lv_event_t *e) {
    (void)e;
    voice_cmd_action();
}

static void say_speak_cb(lv_event_t *e) {
    say_later(lv_event_get_target(e));
}

static void status_cb(lv_timer_t *t) {
    char buf[128];

    (void)t;
    if (status_label) {
        snprintf(buf, sizeof(buf), "Recogniser: %s", voice_cmd_status());
        if (strcmp(buf, lv_label_get_text(status_label)) != 0) {
            lv_label_set_text(status_label, buf);
        }
    }
}

static void status_delete_cb(lv_event_t *e) {
    (void)e;
    if (status_timer) {
        lv_timer_del(status_timer);
        status_timer = nullptr;
    }
    status_label = nullptr;
}

static lv_obj_t *help_line(SettingsPage &page, lv_obj_t *box, const std::string &text, bool heading) {
    lv_obj_t *obj = lv_label_create(box);

    lv_label_set_text(obj, text.c_str());
    lv_obj_set_width(obj, lv_pct(100));
    lv_label_set_long_mode(obj, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(obj, &HELP_FONT, 0);
    lv_obj_set_style_text_line_space(obj, 4, 0);
    lv_obj_set_style_pad_ver(obj, 6, 0);
    if (heading) {
        lv_obj_set_style_text_color(obj, lv_color_hex(HELP_HEADING), 0);
        lv_obj_set_style_pad_top(obj, 22, 0);
    } else {
        lv_obj_set_style_pad_left(obj, 16, 0);
    }
    dialog_item(page.dialog, obj);
    /* Not scrollable (a label is by default): the MFK's press on a
     * scrollable object switches the page to editing, and its turns then
     * go to the line instead of moving to the next one, until the page is
     * left. A press is a click instead: the line is read again. */
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(obj, say_line_cb, LV_EVENT_FOCUSED, nullptr);
    lv_obj_add_event_cb(obj, say_line_cb, LV_EVENT_CLICKED, nullptr);
    return obj;
}

/* voice_help.c's text: a line each, "## " starts a heading. */
static void help_lines(SettingsPage &page, lv_obj_t *box, const char *text) {
    const char *p = text;

    while (*p) {
        const char *end = strchr(p, '\n');
        size_t      n = end ? (size_t)(end - p) : strlen(p);
        bool        heading = n >= 3 && strncmp(p, "## ", 3) == 0;

        if (heading) {
            help_line(page, box, std::string(p + 3, n - 3), true);
        } else if (n > 0) {
            help_line(page, box, std::string(p, n), false);
        }
        p += n + (end ? 1 : 0);
    }
}

static void make_voice_cmd(SettingsPage &page) {
    ovc_label(page, "OpenVoiceCommand mic");

    /* in the order of voice_cmd_mic_t */
    lv_obj_t *obj = page.dropdown_int(page.grid, *cfg.voice.cmd_mic(), " Built-in \n Hand ",
                                      "Open Voice Command microphone");

    lv_obj_set_size(obj, SMALL_6, 56);
    lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_START, 1, 6, LV_GRID_ALIGN_CENTER, page.row, 1);
    lv_obj_center(obj);

    page.row++;

    /* At key: loaded at the first press of the command key (a few seconds
     * then); At start: when the radio starts. */
    ovc_label(page, "OpenVoiceCommand load");

    /* in the order of voice_cmd_load_t */
    obj = page.dropdown_int(page.grid, *cfg.voice.cmd_load(), " At key \n At start ",
                            "Open Voice Command loading");

    lv_obj_set_size(obj, SMALL_6, 56);
    lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_START, 1, 6, LV_GRID_ALIGN_CENTER, page.row, 1);
    lv_obj_center(obj);

    page.row++;

    /* Press & Speak: listens for one command, as the OpenVoiceCommand key */
    page.label("OpenVoiceCommand");

    obj = lv_btn_create(page.grid);
    dialog_item(page.dialog, obj);
    lv_obj_set_size(obj, SMALL_6, 56);
    lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_START, 1, 6, LV_GRID_ALIGN_CENTER, page.row, 1);
    lv_obj_set_style_border_width(obj, 2, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(0x808080), 0);
    lv_obj_set_style_radius(obj, 6, 0);
    lv_obj_add_event_cb(obj, speak_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(obj, say_speak_cb, LV_EVENT_FOCUSED, nullptr);

    lv_obj_t *text = lv_label_create(obj);

    lv_label_set_text(text, "Press & Speak");
    lv_obj_center(text);

    page.row++;

    /* How to use it and every command: one cell across the page, as high
     * as its lines; the page scrolls to the focused one. */
    lv_obj_t *box = lv_obj_create(page.grid);

    lv_obj_remove_style_all(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(box, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_grid_cell(box, LV_GRID_ALIGN_STRETCH, 0, 7, LV_GRID_ALIGN_START, page.row, 1);
    page.row_dsc[page.row] = LV_GRID_CONTENT;

    status_label = help_line(page, box, "Recogniser: ", false);
    status_cb(nullptr);
    lv_obj_add_event_cb(status_label, status_delete_cb, LV_EVENT_DELETE, nullptr);
    if (!status_timer) {
        status_timer = lv_timer_create(status_cb, 1000, nullptr);
    }

    help_lines(page, box, voice_help_intro());
    help_lines(page, box, voice_help_commands());

    page.row++;
}

/***** PAGE *****/

void make_voice_page(SettingsPage &page) {
    page.reset();

    make_voice(page);
    make_voice_lang(page);
    page.delimiter();

    make_voice_cmd(page);

    page.finish();
}
