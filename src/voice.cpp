/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Xiegu X6100 LVGL GUI
 *
 *  Copyright (c) 2022-2023 Belousov Oleg aka R1CBU
 */

#include "voice.h"

#include "util.h"
#include "display.h"

extern "C" {
#include <unistd.h>
#include <pthread.h>
#include <aether_radio/x6100_control/control.h>

#include "audio.h"
#include "bt_audio.h"
#include "recorder.h"
#include "msg.h"
}

#include "cfg/cfg_api.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <iostream>
#include <fstream>
#include <iterator>
#include <algorithm>

#include <RHVoice/core/engine.hpp>
#include <RHVoice/core/document.hpp>
#include <RHVoice/core/client.hpp>
#include <RHVoice/audio.hpp>

using namespace RHVoice;

/* OpenVoiceCommand listening (voice_hold()): no speech, the one under way
 * stopped at its next block of samples (play_speech() returns false). */
static std::atomic<bool>            hold{false};
static std::atomic<bool>            stop_req{false};

class audio_player: public client {
public:
    explicit audio_player(const char *device);

    bool play_speech(const short* samples_buf, std::size_t count);
    void finish();

private:
    audio::playback_stream stream;
};

/* device: a Bluetooth sink while listening is on (bt_audio.c), NULL for
 * the default output. */
audio_player::audio_player(const char *device) {
    stream.set_sample_rate(24000);
    stream.set_buffer_size(512);
    if (device) {
        stream.set_device(device);
    }
    stream.open();
}

bool audio_player::play_speech(const short* buf, std::size_t count) {
    if (stop_req) {
        return false;                   /* RHVoice stops the document */
    }
    try {
        stream.write(buf, count);
        return true;
    } catch (...) {
        stream.close();
        return false;
    }
}

void audio_player::finish() {
    if (stream.is_open())
        stream.drain();
}

static std::shared_ptr<engine>      eng(new engine);
static voice_profile                profile;
static char                         buf[512];
static char                         prev[512];
static pthread_t                    thread;
static uint32_t                     delay = 0;
/* A speech thread waits out its delay, then speaks. Which of "started"
 * and "dropped" comes first is decided under start_mux: `run` is set only
 * when the thread was not dropped, and one that has started is never
 * dropped. No thread is ever cancelled (pthread_cancel): one cancelled
 * right after setting `run` left it set, and nothing was said again. */
static std::mutex                   start_mux;
/* One caller at a time: the functions that say something, and voice_hold(),
 * own `thread` and buf while they hold it. Taken before start_mux. */
static std::mutex                   api_mux;
static std::condition_variable      start_cv;
static std::atomic<bool>            run{false};     /* speaking */
static bool                         dropped = false;    /* start_mux */
static uint16_t                     repeated = 0;
static bool                         sure = false;

voice_item_t voice_item[VOICES_NUM] = {
    {.name = "lyubov",      .label = "Lyubov (En)",  .welcome = "Hello. This is voice Lyubov" },
    {.name = "slt",         .label = "SLT (En)",     .welcome = "Hello. This is voice S L T"  },
    {.name = "alan",        .label = "Alan (En)",    .welcome = "Hello. This is voice Alan"   },
    {.name = "evgeniy-eng", .label = "Evgeniy (En)", .welcome = "Hello. This is voice Evgeniy"},
};

/* Synthesize and play `text`; sink: the headphones, NULL for the codec.
 * Opening, writing or draining the stream can throw (headphones that go
 * away just then): nothing is said, and the GUI goes on. */
static void speak(const char *text_in, const char *sink) {
    try {
        audio_player                    player(sink);
        std::istringstream              text{text_in};
        std::istreambuf_iterator<char>  text_start{text};
        std::istreambuf_iterator<char>  text_end;
        std::unique_ptr<document>       doc = document::create_from_plain_text(eng, text_start, text_end, content_text, profile);

        doc->speech_settings.relative.rate = cfg.voice.rate()->get() / 100.0;
        doc->speech_settings.relative.pitch = cfg.voice.pitch()->get() / 100.0;
        doc->speech_settings.relative.volume = cfg.voice.volume()->get() / 100.0;
        doc->set_owner(player);

        doc->synthesize();
        if (!stop_req) {
            player.finish();
        }
    } catch (const std::exception &e) {
        LV_LOG_ERROR("Speech: %s", e.what());
    } catch (...) {
        LV_LOG_ERROR("Speech failed");
    }
}

static void * say_thread(void *arg) {
    {
        std::unique_lock<std::mutex> lock(start_mux);

        if (start_cv.wait_for(lock, std::chrono::microseconds(delay), [] { return dropped; })) {
            return NULL;
        }
        run = true;
    }

    try {
        profile = eng->create_voice_profile(voice_item[cfg.voice.lang()->get()].name);
    } catch (...) {
        LV_LOG_ERROR("Speech: no voice profile");
    }

    char *ptr = strchr(buf, '|');

    if (ptr != NULL) {
        if (strncmp(buf, prev, ptr - buf) == 0) {
            repeated++;

            if (repeated > 4) {
                repeated = 0;
                ptr = buf;
            } else {
                ptr++;
            }
        } else {
            repeated = 0;
            ptr = buf;
        }
    } else {
        repeated = 0;
        ptr = buf;
    }
    strcpy(prev, buf);

    /* Bluetooth listening: speak into the headphones, the radio's
     * speaker is silent. */
    char bt_sink[96];

    if (bt_audio_playback_begin(bt_sink, sizeof(bt_sink))) {
        speak(ptr, bt_sink);
        bt_audio_playback_end();
    } else {
        audio_set_play_mode(AUDIO_PLAY_ON);
        speak(ptr, nullptr);
        audio_set_play_mode(AUDIO_PLAY_OFF);
    }

    sure = false;
    run = false;
    return NULL;
}

void voice_sure() {
    sure = true;
}

void voice_change_mode() {
    voice_sure();

    switch (cfg.voice.mode()->get()) {
        case VOICE_OFF:
            cfg.voice.mode()->set(VOICE_LCD);
            msg_update_text_fmt("Voice mode: LCD");
            voice_say_text("Voice mode|", "is LCD");
            break;

        case VOICE_LCD:
            cfg.voice.mode()->set(VOICE_ALWAYS);
            msg_update_text_fmt("Voice mode: Always");
            voice_say_text("Voice mode|", "is always");
            break;

        case VOICE_ALWAYS:
            cfg.voice.mode()->set(VOICE_OFF);
            msg_update_text_fmt("Voice mode: Off");
            voice_say_text("Voice mode|", "is off");
            break;
    }
}

bool voice_enable() {
    if (run || hold || recorder_is_on()) {
        return false;
    }

    if (sure) {
        return true;
    }

    switch (cfg.voice.mode()->get()) {
        case VOICE_OFF:
            return false;

        case VOICE_ALWAYS:
            return true;

        case VOICE_LCD:
            return !display_is_on();
    }

    return false;
}

/* The previous speech, out of the way: one still in its delay is dropped,
 * one that has finished is joined. False when it is speaking (it started
 * since voice_enable()): then nothing new is said, as voice_enable()
 * would have it. */
static bool end_thread(void) {
    {
        std::lock_guard<std::mutex> lock(start_mux);

        if (run) {
            return false;
        }
        dropped = true;
    }
    start_cv.notify_all();
    if (thread) {
        pthread_join(thread, NULL);
        thread = 0;
    }
    dropped = false;                    /* no thread is left to see it */
    return true;
}

/* Say what is in buf, after `us`. end_thread() went before. */
static void start_thread(uint32_t us) {
    delay = us;
    if (pthread_create(&thread, NULL, say_thread, NULL) != 0) {
        thread = 0;
    }
}

void voice_delay_say_text_fmt(const char * fmt, ...) {
    std::lock_guard<std::mutex> api(api_mux);

    if (!voice_enable()) {
        return;
    }

    va_list args;

    if (!end_thread()) {
        return;
    }

    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    start_thread(1000000);
}

void voice_say_text_fmt(const char * fmt, ...) {
    std::lock_guard<std::mutex> api(api_mux);

    if (!voice_enable()) {
        return;
    }

    va_list args;

    /* A knob's delayed answer (voice_delay_say_text_fmt()) still waiting
     * goes: two threads would speak over each other. */
    if (!end_thread()) {
        return;
    }

    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    start_thread(0);
}

/* What was said last, once more ("repeat", voice_cmd.c): buf still holds it. */
void voice_say_again(void) {
    std::lock_guard<std::mutex> api(api_mux);

    if (!voice_enable() || buf[0] == '\0') {
        return;
    }

    if (!end_thread()) {
        return;
    }

    prev[0] = '\0';    /* all of it, the words before a '|' too */
    start_thread(0);
}

/* OpenVoiceCommand listens (on) or is done (off). On: the speech under
 * way stops at its next block of samples and ends as usual (the audio
 * mode back, the headphones' pause given back), so it can't switch the
 * microphone off under the command; nothing new is said until off. */
void voice_hold(bool on) {
    hold = on;
    if (!on) {
        return;
    }

    std::lock_guard<std::mutex> api(api_mux);

    {
        std::lock_guard<std::mutex> lock(start_mux);

        stop_req = true;                /* speaking */
        dropped = true;                 /* still in its delay */
    }
    start_cv.notify_all();
    if (thread) {
        pthread_join(thread, NULL);
        thread = 0;
    }
    stop_req = false;
    dropped = false;
}

void voice_say_freq(uint64_t freq) {
    std::lock_guard<std::mutex> api(api_mux);

    if (!voice_enable()) {
        return;
    }

    uint16_t    mhz, khz, hz;

    split_freq(freq, &mhz, &khz, &hz);

    if (!end_thread()) {
        return;
    }

    if (hz) {
        snprintf(buf, sizeof(buf), "%i.|%i.%i", mhz, khz, hz);
    } else if (khz) {
        snprintf(buf, sizeof(buf), "%i.|%i", mhz, khz);
    } else {
        snprintf(buf, sizeof(buf), "%i", mhz);
    }

    start_thread(1000000);
}

void voice_say_bool(const char *prompt, bool x) {
    voice_delay_say_text_fmt("%s|%s", prompt, x ? "is on" : "is off");
}

void voice_say_int(const char *prompt, int32_t x) {
    voice_delay_say_text_fmt("%s|%i", prompt, x);
}

void voice_say_float(const char *prompt, float x) {
    voice_delay_say_text_fmt("%s|%.1f", prompt, x);
}

void voice_say_float2(const char *prompt, float x) {
    voice_delay_say_text_fmt("%s|%.2f", prompt, x);
}

void voice_say_text(const char *prompt, const char *x) {
    voice_delay_say_text_fmt("%s|%s", prompt, x);
}

void voice_say_lang() {
    voice_delay_say_text_fmt(voice_item[cfg.voice.lang()->get()].welcome);
}
