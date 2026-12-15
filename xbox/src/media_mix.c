#include "media_playback.h"
#include "hardware_test.h"
#include <string.h>

extern xb_pcm_voice xb_music_voices[2];
static int16_t speech_pcm[XB_PCM_FRAMES][2];
xb_pcm_voice xb_speech_voice = {.pcm = speech_pcm, .capacity = XB_PCM_FRAMES};
/* The longest supplied SAN queues over three seconds of audio ahead of its
   picture. Keep a bounded movie queue independent of the smaller OGG rings. */
static int16_t movie_pcm[131072][2];
xb_pcm_voice xb_movie_voice = {.pcm = movie_pcm, .capacity = 131072};
volatile unsigned xb_movie_playing;
volatile uint32_t sote_mix_status[8]; /* music/stinger/movie frames, then missing frames */
unsigned xb_pcm_space(const xb_pcm_voice *v) {
    return v->capacity - (v->write - __atomic_load_n(&v->read, __ATOMIC_ACQUIRE));
}
void xb_pcm_write(xb_pcm_voice *v, const int16_t *pcm, unsigned frames) {
    unsigned start = v->write & (v->capacity - 1);
    unsigned first = v->capacity - start;
    if (first > frames)
        first = frames;
    memcpy(v->pcm[start], pcm, first * 4);
    memcpy(v->pcm, pcm + first * 2, (frames - first) * 4);
    __atomic_store_n(&v->write, v->write + frames, __ATOMIC_RELEASE);
}
static void mix(xb_pcm_voice *v, int16_t *out, unsigned frames, unsigned id) {
    if (!v->active)
        return;
    unsigned read = v->read, end = __atomic_load_n(&v->write, __ATOMIC_ACQUIRE);
    unsigned i = 0;
    for (; i < frames && read != end; i++) {
        const int16_t *a = v->pcm[read & (v->capacity - 1)];
        const int16_t *b = (end - read > 1) ? v->pcm[(read + 1) & (v->capacity - 1)] : a;
        for (unsigned ch = 0; ch < 2; ch++) {
            int sample = a[ch] + (int)(((b[ch] - a[ch]) * (int)(v->phase >> 1)) / 24000);
            sample = out[2 * i + ch] + ((sample * (int)v->gain) >> 15);
            out[2 * i + ch] = sample > 32767 ? 32767 : sample < -32768 ? -32768 : sample;
        }
        v->phase += v->rate;
        if (v->phase >= 48000) {
            v->phase -= 48000;
            read++;
        }
    }
    /* A SAN may end its soundtrack before the last picture. Count a gap
       only when later PCM proves that silence interrupted this voice. */
    if (i && v->pending_gap) {
        sote_mix_status[id == 6 ? 7 : id + 3] += v->pending_gap;
        v->pending_gap = 0;
    }
    __atomic_store_n(&v->read, read, __ATOMIC_RELEASE);
    sote_mix_status[id] += i;
    if (!__atomic_load_n(&v->eof, __ATOMIC_ACQUIRE))
        v->pending_gap += frames - i;
}
/* Opt-in, single-block pre/post-mix witnesses from actual gameplay. Keep the
   data in RAM for debug-monitor readback, outside the consumer's inner loop. */
typedef struct {
    unsigned ready, sound, source_frame, phase, rate, gain;
    int16_t native[512], output[512];
} audio_witness;
audio_witness sote_audio_witness[4];
static audio_witness *begin_witness(const int16_t *out, unsigned frames) {
    if (!xb_audio_witness || frames < 256)
        return NULL;
    xb_pcm_voice *v = &xb_music_voices[0];
    xb_pcm_voice *stinger = &xb_music_voices[1];
    if (stinger->active && stinger->read != stinger->write)
        v = stinger;
    unsigned index = v->sound == 0x62   ? 0
                     : v->sound == 0x0d ? 1
                     : v->sound == 0x35 ? 2
                     : v->sound == 0x61 ? 3
                                        : 4;
    if (index == 4 || sote_audio_witness[index].ready || !v->active || v->read < v->rate / 2 ||
        !v->gain || v->write - v->read < 256)
        return NULL;
    audio_witness *w = &sote_audio_witness[index];
    w->sound = v->sound;
    w->source_frame = v->read;
    w->phase = v->phase;
    w->rate = v->rate;
    w->gain = v->gain;
    memcpy(w->native, out, sizeof(w->native));
    return w;
}
void xb_media_mix(int16_t *out, unsigned frames) {
    /* Called inside the AC97 descriptor lock. No allocations, filesystem or
       stream refills are permitted here. Control changes take the same lock. */
    if (xb_movie_playing) {
        memset(out, 0, frames * 4);
        mix(&xb_movie_voice, out, frames, 2);
    } else {
        audio_witness *witness = begin_witness(out, frames);
        mix(&xb_music_voices[0], out, frames, 0);
        mix(&xb_music_voices[1], out, frames, 1);
        mix(&xb_speech_voice, out, frames, 6);
        /* Effects join this base mix only at the final DMA handoff. */
        if (witness) {
            memcpy(witness->output, out, sizeof(witness->output));
            __atomic_store_n(&witness->ready, 1, __ATOMIC_RELEASE);
        }
    }
}
