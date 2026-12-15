#include "runtime.h"
#include "rdram_guard.h"
#include "media_playback.h"
#include "effects.h"
#include "audio_queue.h"
#include "recomp_hooks.h"
#include "menu_settings.h"
#include "boss_movie_queue.h"
#include "upload_budget.h"
#include "../../third_party/sandec/sandec.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "hardware_test.h"
#include <string.h>

static const char *const movies[] = {
    "L00LOGO.SAN", "LONGTIME.SAN", "L01INTRO.SAN", "L02INTRO.SAN", "L03INTRO.SAN", "L04INTRO.SAN",
    "L04BOSS.SAN", "L05INTRO.SAN", "L05BOSS.SAN",  "L06INTRO.SAN", "L07INTRO.SAN", "L08INTRO.SAN",
    "L09BOSS.SAN", "L10INTRO.SAN", "L11LOSE.SAN",  "L11WIN.SAN",   "GAMEOVER.SAN"};
static unsigned availability, scanned;
static void movie_path(char *path, const char *file) { snprintf(path, 48, "D:\\Sdata\\%s", file); }
int xb_any_movies(void) {
    if (!scanned) {
        for (unsigned i = 0; i < sizeof(movies) / sizeof(movies[0]); i++) {
            char path[48];
            movie_path(path, movies[i]);
            if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
                availability |= 1u << i;
        }
        scanned = 1;
        xb_boss_movies_set_available(((availability >> 8) & 1) | (((availability >> 12) & 1) << 1));
    }
    return availability != 0;
}
int xb_movie_available(const char *file) {
    xb_any_movies();
    for (unsigned i = 0; i < sizeof(movies) / sizeof(movies[0]); i++)
        if (!strcmp(file, movies[i]))
            return !!(availability & (1u << i));
    return 0;
}
enum { MOVIE_SLOTS = 4 };
typedef struct {
    uint8_t *data;
    uint32_t palette[256];
    unsigned capacity, w, h, stride, duration, indexed;
} picture;
typedef struct {
    HANDLE file;
    void *decoder;
    unsigned pos, end, produced, consumed, stop, done;
    int status, failed;
    uint32_t pcm_hash;
    picture frames[MOVIE_SLOTS];
} movie;
static uint8_t file_buffer[65536];
volatile uint32_t sote_movie_stats[10]; /* starts, frames, late frames (>one period), max lateness ms,
   completed, skipped, failures, last file index, actual elapsed ms, frame timeline ms */
static int read_stream(void *user, void *dst, uint32_t bytes) {
    movie *m = user;
    while (bytes) {
        if (m->pos == m->end) {
            DWORD n = 0;
            if (!ReadFile(m->file, file_buffer, sizeof(file_buffer), &n, NULL) || !n)
                return 0;
            m->pos = 0;
            m->end = n;
        }
        unsigned n = m->end - m->pos;
        if (n > bytes)
            n = bytes;
        memcpy(dst, file_buffer + m->pos, n);
        dst = (uint8_t *)dst + n;
        bytes -= n;
        m->pos += n;
    }
    return 1;
}
static void queue_video(void *user, unsigned char *data, uint32_t size, uint16_t w, uint16_t h,
                        uint16_t pitch, uint32_t *pal, uint16_t subtitle, uint32_t duration) {
    movie *m = user;
    (void)subtitle;
    unsigned row = w * (pal ? 1u : 2u);
    if (!w || !h || pitch < row || (uint64_t)h * pitch > size ||
        (uint64_t)((w + 15) & ~15u) * h > XB_LINEAR_UPLOAD_WORDS) {
        m->failed = 1;
        return;
    }
    picture *f = &m->frames[m->produced % MOVIE_SLOTS];
    unsigned bytes = pitch * h;
    if (bytes > f->capacity) {
        uint8_t *next = realloc(f->data, bytes);
        if (!next) {
            m->failed = 1;
            return;
        }
        f->data = next;
        f->capacity = bytes;
    }
    memcpy(f->data, data, bytes);
    if (pal)
        memcpy(f->palette, pal, sizeof(f->palette));
    f->indexed = pal != NULL;
    f->w = w;
    f->h = h;
    f->stride = pitch;
    f->duration = duration ? duration : 66667;
    __atomic_store_n(&m->produced, m->produced + 1, __ATOMIC_RELEASE);
}
static void queue_audio(void *user, unsigned char *data, uint32_t bytes) {
    movie *m = user;
    if ((bytes & 3) || bytes / 4 > xb_pcm_space(&xb_movie_voice)) {
        m->failed = 1;
        return;
    }
    if (xb_hardware_test) {
        const uint32_t *stereo = (const uint32_t *)data;
        for (unsigned i = 0; i < bytes / 4; i++)
            m->pcm_hash = (m->pcm_hash ^ stereo[i]) * 16777619u;
    }
    xb_pcm_write(&xb_movie_voice, (const int16_t *)data, bytes / 4);
}
static DWORD WINAPI movie_decoder(void *context) {
    movie *m = context;
    while (!__atomic_load_n(&m->stop, __ATOMIC_ACQUIRE)) {
        if (m->produced - __atomic_load_n(&m->consumed, __ATOMIC_ACQUIRE) >= MOVIE_SLOTS) {
            Sleep(1);
            continue;
        }
        m->status = sandec_decode_next_frame(m->decoder);
        if (m->status != SANDEC_OK || m->failed)
            break;
    }
    __atomic_store_n(&xb_movie_voice.eof, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&m->done, 1, __ATOMIC_RELEASE);
    return 0;
}
volatile uint32_t sote_movie_results[17][10]; /* frames, timeline ms, elapsed ms, late frames,
     max late ms, source samples decoded/played, PCM fingerprint, status, audio gap frames */
extern volatile uint32_t sote_mix_status[8];
static unsigned swallow_skip, handoff_button, handoff_start, handoff_length;
extern volatile uint32_t sote_vi_count;
static void begin_handoff(unsigned button, unsigned vis) {
    handoff_button = button;
    handoff_length = vis;
    handoff_start = sote_vi_count;
}
int xb_movie_cover_native(void) {
    return handoff_button && sote_vi_count - handoff_start < handoff_length;
}
unsigned xb_movie_handoff_buttons(uint8_t *rdram, unsigned buttons) {
    if (swallow_skip) {
        if (!(buttons & 0x9000u))
            swallow_skip = 0;
        buttons &= ~0x9000u;
    }
    if (!handoff_button)
        return buttons;
    unsigned elapsed = sote_vi_count - handoff_start;
    unsigned event = MEM_HU(0, (int32_t)0x8013CE0E);
    if (elapsed >= handoff_length || (handoff_button == 0x1000 ? event == 2 : event != 31)) {
        handoff_button = 0;
        return buttons;
    }
    return elapsed % 2 ? 0 : handoff_button;
}
int xb_movie_play(const char *file) {
    if (!xb_pc_movies_preferred() || !xb_movie_available(file))
        return 0;
    movie m = {0};
    m.pcm_hash = 2166136261u;
    char path[48];
    movie_path(path, file);
    m.file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                         NULL);
    if (m.file == INVALID_HANDLE_VALUE)
        return 0;
    struct sanio io = {read_stream, queue_video, queue_audio, &m, 0};
    m.status = sandec_init(&m.decoder);
    xb_media_lock();
    xb_movie_voice.read = xb_movie_voice.write = xb_movie_voice.phase = 0;
    xb_movie_voice.rate = 22050;
    xb_movie_voice.gain = 32768;
    xb_movie_voice.eof = xb_movie_voice.pending_gap = 0;
    xb_media_unlock();
    if (m.status == SANDEC_OK)
        m.status = sandec_open(m.decoder, &io);
    HANDLE worker =
        m.status == SANDEC_OK ? CreateThread(NULL, 128 * 1024, movie_decoder, &m, 0, NULL) : NULL;
    unsigned index = 0, start = 0, timeline = 0, late_frames = 0, worst = 0, gaps = sote_mix_status[5];
    while (index + 1 < sizeof(movies) / sizeof(movies[0]) && strcmp(movies[index], file))
        index++;
    int skipped = 0, button_was_down = xb_movie_skip_button();
    if (worker) {
        while (__atomic_load_n(&m.produced, __ATOMIC_ACQUIRE) < MOVIE_SLOTS &&
               !__atomic_load_n(&m.done, __ATOMIC_ACQUIRE))
            Sleep(1);
        if (__atomic_load_n(&m.produced, __ATOMIC_ACQUIRE)) {
            xb_media_lock();
            xb_effects_clear_locked();
            xb_movie_playing = 1;
            xb_movie_voice.active = __atomic_load_n(&xb_movie_voice.write, __ATOMIC_ACQUIRE) != 0;
            xb_media_unlock();
            /* AC97 already owns the preceding SDL blocks. Present the first
               picture as this voice reaches the speakers. */
            start = GetTickCount() + (xb_movie_voice.active ? XB_MOVIE_LEAD_MS : 0);
            sote_movie_stats[0]++;
            sote_movie_stats[7] = index;
        }
        for (;;) {
            if (m.consumed == __atomic_load_n(&m.produced, __ATOMIC_ACQUIRE)) {
                if (__atomic_load_n(&m.done, __ATOMIC_ACQUIRE) &&
                    m.consumed == __atomic_load_n(&m.produced, __ATOMIC_ACQUIRE))
                    break;
                Sleep(1);
                continue;
            }
            picture *f = &m.frames[m.consumed % MOVIE_SLOTS];
            unsigned due = start + timeline / 1000;
            while ((int)(due - GetTickCount()) > 0)
                Sleep(1);
            int down = xb_movie_skip_button();
            if (down && !button_was_down) {
                skipped = 1;
                break;
            }
            button_was_down = down;
            unsigned late = GetTickCount() - due;
            if (late > f->duration / 1000) {
                sote_movie_stats[2]++;
                late_frames++;
            }
            if (late > worst)
                worst = late;
            if (late > sote_movie_stats[3])
                sote_movie_stats[3] = late;
            xb_present_movie(f->data, f->w, f->h, f->stride, f->indexed ? f->palette : NULL);
            if (!xb_movie_voice.active && __atomic_load_n(&xb_movie_voice.write, __ATOMIC_ACQUIRE)) {
                xb_media_lock();
                xb_movie_voice.active = 1;
                xb_media_unlock();
            }
            timeline += f->duration;
            sote_movie_stats[1]++;
            __atomic_store_n(&m.consumed, m.consumed + 1, __ATOMIC_RELEASE);
            sote_movie_stats[8] = GetTickCount() - start;
            sote_movie_stats[9] = timeline / 1000;
        }
        __atomic_store_n(&m.stop, 1, __ATOMIC_RELEASE);
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
    }
    int complete = m.status == SANDEC_DONE && m.consumed && !m.failed;
    if (complete && !skipped) {
        unsigned audio_ms = (uint64_t)xb_movie_voice.write * 1000 / 22050;
        unsigned end = start + (timeline / 1000 > audio_ms ? timeline / 1000 : audio_ms);
        while ((int)(end - GetTickCount()) > 0 ||
               (__atomic_load_n(&xb_movie_voice.read, __ATOMIC_ACQUIRE) != xb_movie_voice.write &&
                (int)(end + 500 - GetTickCount()) > 0)) {
            int down = xb_movie_skip_button();
            if (down && !button_was_down) {
                skipped = 1;
                break;
            }
            button_was_down = down;
            Sleep(2);
        }
    }
    if (skipped) {
        swallow_skip = 1;
        sote_movie_stats[5]++;
    } else if (complete)
        sote_movie_stats[4]++;
    else
        sote_movie_stats[6]++;
    xb_media_lock();
    xb_movie_playing = 0;
    xb_movie_voice.active = 0;
    xb_media_unlock();
    unsigned elapsed = start ? GetTickCount() - start : 0;
    sote_movie_stats[8] = elapsed;
    uint32_t result[] = {m.consumed,
                         timeline / 1000,
                         elapsed,
                         late_frames,
                         worst,
                         xb_movie_voice.write,
                         xb_movie_voice.read,
                         m.pcm_hash,
                         skipped    ? 2u
                         : complete ? 1u
                                    : 0u,
                         sote_mix_status[5] - gaps};
    for (unsigned i = 0; i < 10; i++)
        sote_movie_results[index][i] = result[i];
    if (m.decoder)
        sandec_exit(&m.decoder);
    for (unsigned i = 0; i < MOVIE_SLOTS; i++)
        free(m.frames[i].data);
    CloseHandle(m.file);
    return skipped ? XB_MOVIE_SKIPPED : complete;
}
/* The pre-title comic is deferred only if the installed Hoth film can
   actually produce its first picture. Keep the native panels on open errors. */
static int hoth_playable(void) {
    static int checked, usable;
    if (checked)
        return usable;
    checked = 1;
    if (!xb_movie_available("L01INTRO.SAN"))
        return 0;
    movie m = {0};
    char path[48];
    movie_path(path, "L01INTRO.SAN");
    m.file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                         NULL);
    if (m.file == INVALID_HANDLE_VALUE)
        return 0;
    struct sanio io = {read_stream, queue_video, queue_audio, &m, SANDEC_FLAG_NO_AUDIO};
    int status = sandec_init(&m.decoder);
    if (status == SANDEC_OK)
        status = sandec_open(m.decoder, &io);
    while (status == SANDEC_OK && !m.failed && !m.produced)
        status = sandec_decode_next_frame(m.decoder);
    usable = m.produced && !m.failed && status == SANDEC_OK;
    if (m.decoder)
        sandec_exit(&m.decoder);
    free(m.frames[0].data);
    CloseHandle(m.file);
    return usable;
}
static int pending_skip = -1, previous_event = -1, ord_handoff, game_over, boss_played = -1;
static int destination(int event) {
    switch (event) {
    case 0:
        return 2;
    case 7:
        return 8;
    case 9:
        return 10;
    case 11:
        return 14;
    case 16:
        return 17;
    case 18:
    case 19:
        return 20;
    case 24:
        return 25;
    case 28:
        return 29;
    default:
        return -1;
    }
}
int xb_movie_story_sprite(uint8_t *rdram, uint32_t sprite) {
    int event = MEM_H(0, (int32_t)0x8013CE0E);
    if ((event != 0 && event != 7) || !xb_pc_movies_preferred())
        return 0;
    if (pending_skip == event)
        return 1;
    uint32_t table = MEM_W(0, (int32_t)0x8013CE2C);
    if (sprite < 0x80000000u ||
        !xb_rdram_range_valid(sprite - 0x80000000u, 8, xb_rdram_committed_limit) ||
        table < 0x80000000u ||
        !xb_rdram_range_valid(table - 0x80000000u, 20, xb_rdram_committed_limit) ||
        (event == 0 && sprite != (uint32_t)MEM_W(16, (int32_t)table)) ||
        MEM_HU(4, (int32_t)sprite) != 160 || MEM_HU(6, (int32_t)sprite) != 240)
        return 0;
    if (event == 0 && !hoth_playable())
        return 0;
    if (event == 7 && !xb_movie_play("L04INTRO.SAN"))
        return 0;
    pending_skip = event;
    return 1;
}
void xb_movie_dispatch(uint8_t *rdram) {
    static int started;
    if (!started) {
        started = 1;
        if (xb_hardware_test && xb_movie_test_mask) {
            for (unsigned i = 0; i < sizeof(movies) / sizeof(movies[0]); i++)
                if (xb_movie_test_mask & (1u << i))
                    xb_movie_play(movies[i]);
        } else if (xb_movie_play("L00LOGO.SAN") != XB_MOVIE_SKIPPED)
            xb_movie_play("LONGTIME.SAN");
    }
    int event = MEM_H(0, (int32_t)0x8013CE0E), state = MEM_W(0, (int32_t)0x800DD2B0);
    if (!xb_pc_movies_preferred()) {
        previous_event = event;
        pending_skip = -1;
        return;
    }
    if (pending_skip == event && state == 2 && !MEM_BU(0, (int32_t)0x800D2558)) {
        MEM_W(0, (int32_t)0x8018BBF0) = 0;
        MEM_W(0, (int32_t)0x800DD2C0) = 0;
        MEM_H(0, (int32_t)0x800D255C) = destination(event);
        MEM_B(0, (int32_t)0x800D2558) = 2;
        pending_skip = -1;
        return;
    }
    if (pending_skip != event)
        pending_skip = -1;
    int lost = event >= 3 && event <= 30 && MEM_W(0, (int32_t)0x800E0EB0) < 0;
    if (lost && !game_over && xb_movie_play("GAMEOVER.SAN"))
        begin_handoff(0x1000, 180);
    game_over = lost;
    if (state != 2)
        return;
    xb_boss_movie_cue boss;
    if (boss_played != event && xb_boss_movies_take(event, &boss)) {
        if (xb_movie_play(boss.movie == XB_BOSS_MOVIE_GALL ? "L05BOSS.SAN" : "L09BOSS.SAN"))
            boss_played = event;
    }
    if (boss_played != event)
        boss_played = -1;
    if (event == previous_event)
        return;
    previous_event = event;
    if (event == 10 && ord_handoff) {
        ord_handoff = 0;
        return;
    }
    static const char *const by_event[32] = {
        [9] = "L04BOSS.SAN",   [10] = "L04BOSS.SAN",
        [11] = "L05INTRO.SAN", [16] = "L06INTRO.SAN", [18] = "L07INTRO.SAN",
        [19] = "L07INTRO.SAN", [24] = "L08INTRO.SAN", [28] = "L10INTRO.SAN"};
    if (event == 31) {
        int first = xb_movie_play("L11LOSE.SAN");
        if (first == XB_MOVIE_SKIPPED || xb_movie_play("L11WIN.SAN"))
            begin_handoff(0x8000, 120);
    }
    if ((unsigned)event < 32 && by_event[event] && xb_movie_play(by_event[event]) &&
        destination(event) >= 0) {
        pending_skip = event;
        ord_handoff = event == 9;
    }
}
