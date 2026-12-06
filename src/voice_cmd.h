/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - OpenVoiceCommand: spoken commands
 *
 *  The "OpenVoiceCommand" key action listens for a few seconds, recognises
 *  one command from a fixed English list and carries it out: bands,
 *  modes, the digital mode and other windows (by name, "settings", or
 *  "open settings"), audio and DSP, power (0.1 to 10 W, or WSPR's own
 *  100 mW to 2 W in the WSPR window), VFO, display, WiFi and Bluetooth,
 *  frequency (the phrases are in openvoicecommand/src/ovc_commands.c,
 *  what each does in cmds[] in voice_cmd.c). No command keys
 *  the transmitter. By default it is on the HMic F2 key (press).
 *
 *  Recognition is OpenVoiceCommand's ovcd (Vosk), a separate program
 *  (GPL-3.0-or-later) with its own libraries, from
 *  /usr/share/openvoicecommand in the image (or /mnt/openvoicecommand on
 *  the card, which wins). It is started once and keeps the model
 *  loaded; between commands it waits and uses no CPU. The microphone is
 *  open only while listening: the built-in one or the hand microphone,
 *  as set in Settings.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* At start: load the model in the background when a key has the action. */
void voice_cmd_init(void);

/* The key action: listen for one command, or stop listening. */
void voice_cmd_action(void);

/* For Settings > Voice (settings_page_voice.cpp, voice_help.c) */

/* The recogniser in a few words: "ready", "loads at the first press"... */
const char *voice_cmd_status(void);

/* The commands this build can carry out, "token<TAB>phrase" a line, from
 * "ovcd --list" (malloc'ed; NULL when the recogniser is not installed or
 * too old to list them). */
char *voice_cmd_list(void);

#ifdef __cplusplus
}
#endif
