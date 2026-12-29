/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - OpenVoiceCommand: the text Settings > Voice shows
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* One line of text after another, '\n' ending each; a line that starts
 * with "## " is a heading. */

/* How to use it. */
const char *voice_help_intro(void);

/* Every command this build can carry out, grouped, from "ovcd --list"
 * (built at the first call and kept), or a line saying there is none. */
const char *voice_help_commands(void);

#ifdef __cplusplus
}
#endif
