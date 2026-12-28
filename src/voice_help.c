/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - OpenVoiceCommand: what Settings > Voice shows
 *  about it (settings_page_voice.cpp): how to use it, and every command
 *  this build can carry out, grouped (from "ovcd --list").
 */

#include "voice_help.h"

#include "voice_cmd.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* ---- how to use it --------------------------------------------------------- */

const char *voice_help_intro(void)
{
    return "## How to use it\n"
           "Press Press & Speak above, or the OpenVoiceCommand key: HMic F2 by default, any "
           "long-press or HMic key can be set to it in Settings > Interface.\n"
           "After the high beep, say one command. The radio carries it out and shows what it "
           "did, and with Voice mode on it also says it.\n"
           "A low beep means it stopped listening. Press the key again while it listens to "
           "cancel.\n"
           "## Try\n"
           "forty meters,   u s b,   power five watts,   what frequency,   settings,   back,   "
           "close\n"
           "## Good to know\n"
           "English only. Letters are spoken one by one: u s b, r t t y.\n"
           "Recognition runs on the radio itself, without the internet. No command keys the "
           "transmitter.\n"
           "OpenVoiceCommand mic: the hand or the built-in microphone. OpenVoiceCommand load: "
           "at the first press of the key, or when the radio starts.\n"
           "Turn the MFK to go through these lines; with Voice mode on each line is read "
           "out, and a press of the MFK reads it again.\n";
}

/* ---- the list of commands -------------------------------------------------- */

static char *list_text;                 /* built at the first call, kept */

typedef struct {
    const char *word;           /* the token up to its first '_', or all of it */
    int         section;
} word_section_t;

enum {
    S_BANDS,
    S_MODES,
    S_WINDOWS,
    S_AUDIO,
    S_TX,
    S_CW,
    S_DISPLAY,
    S_RADIO_LINKS,
    S_QUESTIONS,
    S_OTHER,
    S_COUNT
};

static const char *const section_title[S_COUNT] = {
    [S_BANDS] = "Bands (also with \"band\" first: band six meters), frequency and channels",
    [S_MODES] = "Modes",
    [S_WINDOWS] = "Windows (say the name, or \"open\" and the name)",
    [S_AUDIO] = "Audio and receiving",
    [S_TX] = "Power, transmitting and VFO",
    [S_CW] = "CW key and decoder",
    [S_DISPLAY] = "Display",
    [S_RADIO_LINKS] = "WiFi and Bluetooth",
    [S_QUESTIONS] = "Questions and help",
    [S_OTHER] = "Other",
};

static const word_section_t words[] = {
    {"band", S_BANDS},     {"freq", S_BANDS},      {"FREQ", S_BANDS},   {"mem", S_BANDS},
    {"step", S_BANDS},     {"ch", S_BANDS},        {"mode", S_MODES},   {"app", S_WINDOWS},
    {"close", S_WINDOWS},  {"back", S_WINDOWS},
    {"vol", S_AUDIO},      {"mute", S_AUDIO},      {"sql", S_AUDIO},    {"filter", S_AUDIO},
    {"nr", S_AUDIO},       {"nb", S_AUDIO},        {"notch", S_AUDIO},  {"agc", S_AUDIO},
    {"att", S_AUDIO},      {"pre", S_AUDIO},       {"rfg", S_AUDIO},    {"rec", S_AUDIO},
    {"pwr", S_TX},         {"POWER", S_TX},        {"comp", S_TX},      {"alc", S_TX},
    {"atu", S_TX},         {"vox", S_TX},          {"split", S_TX},     {"rit", S_TX},
    {"xit", S_TX},         {"vfo", S_TX},          {"zoom", S_DISPLAY}, {"text", S_DISPLAY},
    {"screenshot", S_DISPLAY}, {"wifi", S_RADIO_LINKS}, {"bt", S_RADIO_LINKS},
    {"what", S_QUESTIONS}, {"s", S_QUESTIONS},     {"battery", S_QUESTIONS},
    {"help", S_QUESTIONS}, {"cancel", S_QUESTIONS},
    {"shift", S_AUDIO},    {"key", S_CW},          {"cw", S_CW},        {"bright", S_DISPLAY},
    {"status", S_QUESTIONS}, {"repeat", S_QUESTIONS},
};

static int section_of(const char *token)
{
    size_t n = strcspn(token, "_");

    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (strlen(words[i].word) == n && strncmp(token, words[i].word, n) == 0) {
            return words[i].section;
        }
    }
    return S_OTHER;
}

typedef struct {
    char *token;
    char *phrase;
} item_t;

/* Appends to a growing string. */
static void put(char **s, size_t *len, size_t *cap, const char *t)
{
    size_t n = strlen(t);

    if (*len + n + 1 > *cap) {
        *cap = (*len + n + 1) * 2;
        *s = realloc(*s, *cap);
    }
    memcpy(*s + *len, t, n + 1);
    *len += n;
}

/* The length of a token's base: "band_40" and "vol_15" have a number
 * after their last '_', and a series of them (bands, memories, volume
 * values) goes on one line; any other token is a base of its own. */
static size_t base_len(const char *token)
{
    const char *u = strrchr(token, '_');

    if (u && u[1] && strspn(u + 1, "0123456789") == strlen(u + 1)) {
        return (size_t)(u - token);
    }
    return strlen(token);
}

static bool same_base(const char *a, const char *b)
{
    size_t n = base_len(a);

    return n == base_len(b) && strncmp(a, b, n) == 0;
}

/* Whether the token has a phrase that does not start with "open ". */
static bool has_plain(const item_t *items, size_t n, const char *token)
{
    for (size_t i = 0; i < n; i++) {
        if (strcmp(items[i].token, token) == 0 && strncmp(items[i].phrase, "open ", 5) != 0) {
            return true;
        }
    }
    return false;
}

/* "token<TAB>phrase" lines into the text of the window: one line for each
 * token, its phrases after one another; "open X" left out when "X" is
 * there (the section title says it). */
static char *build_list(char *raw)
{
    item_t *items = NULL;
    size_t  n = 0;
    size_t  cap_items = 0;
    char   *s = NULL;
    size_t  len = 0;
    size_t  cap = 0;
    char   *save = NULL;

    for (char *l = strtok_r(raw, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *tab = strchr(l, '\t');

        if (!tab || tab == l || !tab[1]) {
            continue;
        }
        *tab = '\0';
        if (n == cap_items) {
            cap_items = cap_items ? cap_items * 2 : 128;
            items = realloc(items, cap_items * sizeof(items[0]));
        }
        items[n].token = l;
        items[n].phrase = tab + 1;
        n++;
    }

    put(&s, &len, &cap, "");
    for (int sec = 0; sec < S_COUNT; sec++) {
        bool titled = false;

        for (size_t i = 0; i < n; i++) {
            bool first = true;

            if (section_of(items[i].token) != sec) {
                continue;
            }
            /* the first item of this token, or of its series, gathers the rest */
            for (size_t j = 0; j < i; j++) {
                first &= !same_base(items[j].token, items[i].token);
            }
            if (!first) {
                continue;
            }
            if (!titled) {
                put(&s, &len, &cap, "## ");
                put(&s, &len, &cap, section_title[sec]);
                put(&s, &len, &cap, "\n");
                titled = true;
            }
            /* FREQ and POWER are examples, one a line */
            bool one_a_line = strcmp(items[i].token, "FREQ") == 0 ||
                              strcmp(items[i].token, "POWER") == 0;
            bool plain = has_plain(items, n, items[i].token);
            bool started = false;

            for (size_t j = i; j < n; j++) {
                bool series;

                if (!same_base(items[j].token, items[i].token)) {
                    continue;
                }
                if (plain && strncmp(items[j].phrase, "open ", 5) == 0) {
                    continue;
                }
                /* "band forty meters" next to "forty meters" (ovcd 0.2.1):
                 * the section title says it once */
                if (strncmp(items[j].token, "band_", 5) == 0 &&
                    items[j].token[5] >= '0' && items[j].token[5] <= '9' &&
                    strncmp(items[j].phrase, "band ", 5) == 0) {
                    continue;
                }
                series = strcmp(items[j].token, items[i].token) != 0;
                put(&s, &len, &cap,
                    started ? (one_a_line ? "\n" : series ? ",   " : "   /   ") : "");
                put(&s, &len, &cap, items[j].phrase);
                started = true;
            }
            if (strcmp(items[i].token, "POWER") == 0) {
                put(&s, &len, &cap, "   (milliwatts)\n"
                                    "power and a value: 0.1 to 10 watts, or 100 to 2000 "
                                    "milliwatts");
            } else if (strcmp(items[i].token, "FREQ") == 0) {
                put(&s, &len, &cap, "\nfrequency and the digits in kilohertz, "
                                    "\"point\" for the decimal point");
            }
            put(&s, &len, &cap, "\n");
        }
    }
    free(items);
    return s;
}

const char *voice_help_commands(void)
{
    if (!list_text) {
        char *raw = voice_cmd_list();

        if (raw) {
            list_text = build_list(raw);
            free(raw);
        }
    }
    return list_text ? list_text
                     : "## No list of commands\n"
                       "It comes from OpenVoiceCommand, which is not installed in this image, "
                       "or is too old for it.\n";
}
