#include "runtime.h"
#include "recomp_hooks.h"
#include "media_playback.h"
#include "effects.h"
#include "rdram_guard.h"
#include <windows.h>
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <stdbool.h>
#include "ogg_stream.h"

typedef struct {
    const char *prefix;
    const char *slot;
    int sound, track, loop;
} cue;
static const cue cues[] = {
#include "music_cues.inc"
    {"", "game_over", 0x21, 15, 0}, {"", "sound_61", 0x61, 16, 0}};
#define CUE_COUNT (sizeof(cues) / sizeof(cues[0]))
static struct {
    char file[44];
    int loop, missing;
} mappings[CUE_COUNT];
static const cue *selected, *ready_background;
static unsigned background_generation;
typedef struct {
    stb_vorbis *decoder;
    const cue *cue;
    char path[80];
    unsigned position, loop_begin, loop_end;
    int loop, failed;
} stream;
static int16_t music_pcm[2][XB_PCM_FRAMES][2];
xb_pcm_voice xb_music_voices[2] = {{.pcm = music_pcm[0], .capacity = XB_PCM_FRAMES},
                                   {.pcm = music_pcm[1], .capacity = XB_PCM_FRAMES}};
static stream streams[2];
static SDL_mutex *producer;
static int initialized, scope, requested, fallback_sound = -1;
static struct {
    int sound, owned;
} native_slots[8];
volatile uint32_t
    sote_music_stream[6]; /* opens, decoded frames, loops, open failures, last sound, errors */
static void close_stream(unsigned id) {
    stream *s = &streams[id];
    xb_pcm_voice *v = &xb_music_voices[id];
    xb_media_lock();
    v->active = 0;
    v->read = v->write = v->phase = 0;
    v->eof = v->pending_gap = 0;
    xb_media_unlock();
    if (s->decoder)
        stb_vorbis_close(s->decoder);
    *s = (stream){0};
}
static void refill(unsigned id) {
    stream *s = &streams[id];
    xb_pcm_voice *v = &xb_music_voices[id];
    if (!s->decoder || v->eof)
        return;
    short samples[2048 * 2];
    unsigned frames = xb_pcm_space(v);
    if (frames < 2048)
        return;
    frames = 2048;
    if (s->loop_end && frames > s->loop_end - s->position)
        frames = s->loop_end - s->position;
    int n = stb_vorbis_get_samples_short_interleaved(s->decoder, 2, samples, frames * 2);
    if (n) {
        xb_pcm_write(v, samples, n);
        s->position += n;
        sote_music_stream[1] += n;
    }
    if ((unsigned)n < frames || (s->loop_end && s->position == s->loop_end)) {
        int error = stb_vorbis_get_error(s->decoder);
        if (s->loop && s->position > s->loop_begin && (!error || s->decoder->eof) &&
            ogg_restart(&s->decoder, s->path, s->loop_begin, v->rate, error)) {
            s->position = s->loop_begin;
            sote_music_stream[2]++;
        } else {
            if (s->loop || error) {
                s->failed = 1;
                sote_music_stream[5]++;
            }
            __atomic_store_n(&v->eof, 1, __ATOMIC_RELEASE);
        }
    }
}
static int open_stream(unsigned id, const cue *c);
static void select_background(const cue *c) {
    xb_media_lock();
    selected = c;
    ready_background = NULL;
    xb_music_voices[0].active = 0;
    background_generation++;
    xb_media_unlock();
}
static int decode_worker(void *unused) {
    (void)unused;
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    unsigned generation = 0;
    for (;;) {
        xb_media_lock();
        unsigned next = background_generation;
        const cue *c = selected;
        xb_media_unlock();
        if (next != generation) {
            generation = next;
            if (c && open_stream(0, c)) {
                for (unsigned i = 0; i < 3; i++)
                    refill(0);
                xb_media_lock();
                if (next == background_generation && !streams[0].failed)
                    ready_background = c;
                xb_media_unlock();
            } else if (!c)
                close_stream(0);
        }
        refill(0);
        if (streams[0].failed) {
            xb_media_lock();
            ready_background = NULL;
            xb_music_voices[0].active = 0;
            xb_media_unlock();
            close_stream(0);
        }
        SDL_LockMutex(producer);
        refill(1);
        SDL_UnlockMutex(producer);
        SDL_Delay(4);
    }
    return 0;
}
static void initialize(void) {
    if (initialized)
        return;
    initialized = 1;
    if (GetFileAttributesA("D:\\Sdata\\MUSIC") == INVALID_FILE_ATTRIBUTES)
        return;
    for (unsigned i = 0; i < CUE_COUNT; i++) {
        if (cues[i].track)
            snprintf(mappings[i].file, sizeof(mappings[i].file), "Track%02d.ogg", cues[i].track);
        else
            strcpy(mappings[i].file, "main_menu.ogg");
        mappings[i].loop = cues[i].loop;
    }
    FILE *map = fopen("D:\\Sdata\\MUSIC\\n64_music_map.tsv", "rb");
    if (map) {
        char line[200], slot[64], file[44], mode[10];
        while (fgets(line, sizeof(line), map)) {
            int fields = sscanf(line, "%63s %43s %9s", slot, file, mode);
            if (fields < 2 || strpbrk(file, "/\\:") || strstr(file, ".."))
                continue;
            for (unsigned i = 0; i < CUE_COUNT; i++)
                if (!strcmp(slot, cues[i].slot)) {
                    strcpy(mappings[i].file, file);
                    if (fields == 3 && (!strcmp(mode, "once") || !strcmp(mode, "loop")))
                        mappings[i].loop = !strcmp(mode, "loop");
                }
        }
        fclose(map);
    }
    producer = SDL_CreateMutex();
    if (producer && !SDL_CreateThread(decode_worker, "OGG decoder", NULL)) {
        SDL_DestroyMutex(producer);
        producer = NULL;
    }
}
static int open_stream(unsigned id, const cue *c) {
    close_stream(id);
    unsigned i = (unsigned)(c - cues);
    if (mappings[i].missing)
        return 0;
    char path[80];
    snprintf(path, sizeof(path), "D:\\Sdata\\MUSIC\\%s", mappings[i].file);
    int error = 0;
    stb_vorbis *d = stb_vorbis_open_filename(path, &error, NULL);
    if (!d) {
        mappings[i].missing = error == VORBIS_file_open_failure;
        sote_music_stream[3]++;
        return 0;
    }
    unsigned rate = stb_vorbis_get_info(d).sample_rate;
    if (!rate || rate > 48000) {
        stb_vorbis_close(d);
        sote_music_stream[3]++;
        return 0;
    }
    stream *s = &streams[id];
    s->decoder = d;
    strcpy(s->path, path);
    s->cue = c;
    s->loop = mappings[i].loop;
    stb_vorbis_comment tags = stb_vorbis_get_comment(d);
    for (int t = 0; t < tags.comment_list_length; t++) {
        const char *tag = tags.comment_list[t];
        if (!strncmp(tag, "LOOPSTART=", 10))
            s->loop_begin = strtoul(tag + 10, NULL, 10);
        if (!strncmp(tag, "LOOPEND=", 8))
            s->loop_end = strtoul(tag + 8, NULL, 10);
    }
    if (!s->loop || s->loop_begin >= s->loop_end)
        s->loop_begin = s->loop_end = 0;
    xb_music_voices[id].rate = rate;
    xb_music_voices[id].sound = c->sound;
    refill(id);
    if (!xb_music_voices[id].write) {
        close_stream(id);
        sote_music_stream[3]++;
        return 0;
    }
    sote_music_stream[0]++;
    return 1;
}
void sote_music_reset(uint8_t *rdram) {
    xb_media_lock();
    xb_effects_clear_locked();
    xb_media_unlock();
    (void)rdram;
    select_background(NULL);
    scope = requested = 0;
    fallback_sound = -1;
    memset(native_slots, 0, sizeof(native_slots));
    if (producer) {
        SDL_LockMutex(producer);
        close_stream(1);
        SDL_UnlockMutex(producer);
    }
}
void sote_music_command(uint8_t *rdram, uint32_t address) {
    if (!rdram || address < 0x80000000u ||
        !xb_rdram_range_valid(address - 0x80000000u, 4, xb_rdram_committed_limit))
        return;
    char prefix[4];
    for (unsigned i = 0; i < 4; i++)
        prefix[i] = MEM_BU(i, (int32_t)address);
    if (!prefix[0])
        return;
    initialize();
    if (!producer)
        return;
    const cue *c = NULL;
    for (unsigned i = 0; i < CUE_COUNT - 2; i++)
        if (!memcmp(prefix, cues[i].prefix, 4)) {
            c = &cues[i];
            break;
        }
    if (c == selected || (c && selected && !strcmp(c->slot, selected->slot)))
        return;
    select_background(c);
}
void sote_music_frame_begin(uint8_t *rdram) {
    (void)rdram;
    scope = 1;
    requested = 0;
    fallback_sound = -1;
}
static void retire_native_music(uint8_t *rdram) {
    for (unsigned i = 0; i < 8; i++) {
        if (!native_slots[i].owned)
            continue;
        int32_t slot = (int32_t)(0x80110FE8 + i * 0x20);
        if (MEM_W(4, slot) == native_slots[i].sound && MEM_W(0x10, slot) == 7 && MEM_W(8, slot) != 0) {
            /* The retail sound manager releases the live handle. */
            MEM_W(0, slot) = -1;
            MEM_W(4, slot) = -1;
            MEM_W(8, slot) = 0;
            MEM_W(0xC, slot) = -1;
            MEM_W(0x18, slot) = 0;
        }
        native_slots[i].owned = 0;
    }
}
uint32_t sote_music_native_request(uint8_t *rdram, int32_t sound, int32_t volume, int32_t continuous) {
    unsigned gain = volume < 0 ? 0 : volume > 32767 ? 32767 : (unsigned)volume;
    if (scope) {
        requested = 1;
        xb_media_lock();
        int ready = ready_background && ready_background->sound == sound;
        if (!ready)
            xb_music_voices[0].active = 0;
        if (ready) {
            xb_music_voices[0].gain = gain;
            xb_music_voices[0].active = 1;
        }
        xb_media_unlock();
        if (ready) {
            retire_native_music(rdram);
            sote_music_stream[4] = sound;
        } else
            fallback_sound = sound;
        return ready;
    }
    const cue *c = sound == 0x21 ? &cues[CUE_COUNT - 2] : sound == 0x61 ? &cues[CUE_COUNT - 1] : NULL;
    if (!c)
        return 0;
    initialize();
    if (!producer)
        return 0;
    SDL_LockMutex(producer);
    xb_pcm_voice *v = &xb_music_voices[1];
    if (!continuous || streams[1].cue != c ||
        (v->eof && __atomic_load_n(&v->read, __ATOMIC_ACQUIRE) == v->write))
        open_stream(1, c);
    int ready = streams[1].decoder && !streams[1].failed;
    if (ready) {
        xb_media_lock();
        v->gain = gain;
        v->active = 1;
        xb_media_unlock();
        sote_music_stream[4] = sound;
    }
    SDL_UnlockMutex(producer);
    return ready;
}
void sote_music_frame_end(uint8_t *rdram) {
    scope = 0;
    if (fallback_sound >= 0) {
        for (unsigned i = 0; i < 8; i++) {
            int32_t slot = (int32_t)(0x80110FE8 + i * 0x20);
            if (MEM_W(4, slot) == fallback_sound && MEM_W(8, slot) != 0 && MEM_W(0x10, slot) == 7) {
                native_slots[i].owned = 1;
                native_slots[i].sound = fallback_sound;
            }
        }
    }
    if (!requested) {
        xb_media_lock();
        int release = xb_music_voices[0].active;
        xb_media_unlock();
        if (release)
            select_background(selected);
    }
}
uint32_t sote_play_hd_sound_request(uint8_t *rdram, int32_t sound) {
    (void)rdram;
    (void)sound;
    return 0;
}
