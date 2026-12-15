#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "effects.h"
#include "audio_queue.h"
#include "media_playback.h"
#include "rom_io.h"

/* All 117 effect IDs share 84 VADPCM waves (646083 bytes). The smallest
   music cue is 32680 bytes. Music has a separate call path in prepare.py. */
enum { SOUNDS = 131, WORLD_VOICES = 12, VOICES = WORLD_VOICES + 2,
       MAX_WAVE = 30000, CAPACITY = 632 * 1024 };
typedef struct {
    const uint8_t *data;
    unsigned bytes;
    int16_t book[4][16];
    /* Saved VADPCM state at the last quiet crossing before the attack. */
    unsigned skip, fraction, max_lead;
    int16_t history[2];
    unsigned loop_begin, loop_end;
    int16_t loop_history[2];
} effect;
typedef struct {
    const effect *sound;
    unsigned pos, phase, step, start;
    int left, right, priority;
    unsigned local, audible, sustained, frame;
    int gain;
    unsigned boundary; /* first source index beyond this frame or loop, Q16 */
    int last[2], release[2];
    int16_t predictor[2]; /* independent of interpolation at loop seams */
    int16_t samples[18]; /* two history samples followed by one frame */
} channel;
static effect bank[SOUNDS];
static channel voices[VOICES];
static uint8_t encoded[CAPACITY];
xb_effect_attacks xb_block_attacks;
/* loaded, bytes, starts, replacements, first blocks mixed, last/max mix
   delay in ms, last ID, local starts, sustained updates, fallbacks, priority drops */
volatile uint32_t sote_effect_status[12];

static unsigned u16(const uint8_t *p) { return p[0]*256u + p[1]; }
static unsigned u32(const uint8_t *p) { return (u16(p)<<16) | u16(p+2); }

static void prepare_wave(effect *e);

void xb_effects_init(void) {
    uint8_t h[16];
    if (xb_rom_raw(0x1f40, h, sizeof(h))) return;
    unsigned base = u32(h), table = u32(h+8), end = u32(h+12);
    if (base >= table || table >= end || end > XB_ROM_BYTES) return;
    unsigned size = table - base;
    if (size < 16 + SOUNDS*4 || size > 65536) return;
    uint8_t *ctl = malloc(size);
    if (!ctl) return;
    if (xb_rom_raw(base, ctl, size) || u32(ctl) != 0x42310001) goto done;
    unsigned b = u32(ctl+4);
    if (b > size-16 || u32(ctl+b+4) != 44100) goto done;
    unsigned inst = u32(ctl+b+12);
    if (inst > size-16-SOUNDS*4 || u16(ctl+inst+14) != SOUNDS) goto done;
    unsigned used = 0, waves[SOUNDS] = {0};
    for (unsigned id=0; id<SOUNDS; ++id) {
        unsigned s = u32(ctl+inst+16+4*id);
        if (s > size-16) continue;
        unsigned t = u32(ctl+s+8), env = u32(ctl+s);
        if (!t || t > size-20 || env > size-14 || ctl[t+8] ||
            u32(ctl+env) || u16(ctl+env+12) != 0x7f7f || u16(ctl+s+12) != 0x407f) continue;
        /* Several IDs reference a single wave table. Store it once so
           aliases cannot exhaust the pool ahead of later effects. */
        unsigned alias = 0;
        while (alias < id && waves[alias] != t) ++alias;
        if (alias < id) {
            bank[id] = bank[alias];
            ++sote_effect_status[0];
            continue;
        }
        unsigned off = u32(ctl+t), bytes = u32(ctl+t+4), book = u32(ctl+t+16);
        if (bytes > MAX_WAVE || bytes > CAPACITY-used || off > end-table ||
            bytes > end-table-off || book > size-136 || u32(ctl+book)!=2 ||
            u32(ctl+book+4)!=4) continue;
        bytes -= bytes%9; /* ignore alignment padding */
        unsigned loop = u32(ctl+t+12);
        if (loop && (loop > size-12 || u32(ctl+loop+8)!=UINT32_MAX ||
                     u32(ctl+loop)>=u32(ctl+loop+4) ||
                     u32(ctl+loop+4)>bytes/9*16)) continue;
        if (!bytes || xb_rom_raw(table+off, encoded+used, bytes)) continue;
        unsigned j;
        for (j=0; j<bytes; j+=9)
            if ((encoded[used+j]&15)>=4 || encoded[used+j]>>4>12) break;
        if (j!=bytes) continue;
        effect *e = &bank[id];
        waves[id] = t;
        e->data = encoded+used;
        e->bytes = bytes;
        for (j=0; j<64; ++j)
            e->book[j/16][j%16] = (int16_t)u16(ctl+book+8+2*j);
        if (loop) {
            e->loop_begin = u32(ctl+loop);
            e->loop_end = u32(ctl+loop+4);
        }
        prepare_wave(e);
        used += bytes;
        ++sote_effect_status[0];
    }
    sote_effect_status[1] = used;
done:
    free(ctl);
}

static int16_t clip(int x) { return x>32767 ? 32767 : x < -32768 ? -32768 : x; }

/* Two order-2 predictions per frame, each using the previous two decoded
   samples and the earlier residuals in its eight-sample group. */
static void decode(channel *v) {
    const uint8_t *p = v->sound->data + v->pos;
    const int16_t *book = v->sound->book[*p & 15];
    int scale = 1 << (*p++ >> 4);
    v->pos += 9;
    v->samples[0] = v->predictor[0];
    v->samples[1] = v->predictor[1];
    for (int g=0; g<2; ++g, p+=4) {
        int16_t *x = v->samples+8*g;
        int r[8];
        for (int k=0; k<8; ++k) {
            int n = (p[k/2] >> ((k&1)?0:4)) & 15;
            r[k] = (n>=8 ? n-16 : n)*scale;
            int64_t sum = (int64_t)book[k]*x[0] + (int64_t)book[8+k]*x[1];
            for (int j=0; j<k; ++j) sum += book[7+k-j]*r[j];
            x[2+k] = clip(r[k]+(int)(sum>>11));
        }
    }
    v->predictor[0] = v->samples[16];
    v->predictor[1] = v->samples[17];
}

/* A device queue is not a bound on padding in the source recording.
   Search up to 64 ms at the usual 11025 Hz. Beyond the short one-shot
   alignment window, only pass very quiet audio (< -40 dBFS after center
   pan, < 1/4096 of the wave energy). Start on a zero crossing. A loop
   returns to its authored sample, never to the initial attack offset. */
enum { QUIET_FRAMES = 48000*64/1000 };
static void prepare_wave(effect *e) {
    enum { SHORT = XB_DMA_BLOCKS * XB_DMA_FRAMES * 11025 / 48000,
           PREFIX = QUIET_FRAMES * 11025 / 48000 };
    int16_t prefix[PREFIX+1];
    channel scan = {.sound=e};
    uint64_t energy = 0;
    unsigned peak = 0, n = 0;
    while (scan.pos < e->bytes) {
        if (e->loop_end && n==(e->loop_begin&~15u)) {
            e->loop_history[0] = scan.predictor[0];
            e->loop_history[1] = scan.predictor[1];
        }
        decode(&scan);
        for (unsigned i=2; i<18; ++i, ++n) {
            int x = scan.samples[i];
            if (n<=PREFIX) prefix[n] = x;
            if ((unsigned)abs(x)>peak) peak = abs(x);
            energy += (unsigned)(x*x);
        }
    }
    if (e->loop_end) n=e->loop_end;
    uint64_t lead = 0;
    unsigned loudest = 0;
    for (unsigned i=0; i<PREFIX && i+1<n; ++i) {
        int a = prefix[i], b = prefix[i+1];
        lead += (unsigned)(a*a);
        if ((unsigned)abs(a)>loudest) loudest=abs(a);
        if (lead*256>=energy || loudest*4>=peak) break;
        int quiet = loudest<464 && lead*4096<energy;
        if (!quiet && (e->loop_end || i>=SHORT || peak<8192)) break;
        if (i<16 || (unsigned)abs(a)*32>peak || a*b>0) continue;
        e->skip = i;
        e->fraction = a ? ((unsigned)abs(a)<<16)/(abs(a)+abs(b)) : 0;
        e->max_lead = quiet ? QUIET_FRAMES : XB_DMA_BLOCKS*XB_DMA_FRAMES;
        unsigned frame = i & ~15u;
        e->history[0] = prefix[frame-2];
        e->history[1] = prefix[frame-1];
    }
}

static void next_frame(channel *v) {
    unsigned first = v->pos/9*16;
    unsigned end = v->sound->loop_end;
    unsigned length = end && end-first < 16 ? end-first : 16;
    v->boundary = length<<16;
    decode(v);
}

static void start_wave(channel *v) {
    const effect *e = v->sound;
    unsigned advance = ((e->skip+1)<<16) + e->fraction;
    if (e->skip && advance<=v->step*e->max_lead) {
        v->predictor[0] = e->history[0];
        v->predictor[1] = e->history[1];
        v->pos = (e->skip/16)*9;
        /* The interpolator indexes from the preceding history sample. */
        v->phase = (((e->skip&15)+1)<<16) + e->fraction;
    }
    next_frame(v);
}

/* Keep the fractional pitch remainder through a wrap. The interpolator's
   left sample at the seam is the last played sample, which is distinct
   from the decoder's predictor history at the start of the loop. */
static int advance_frame(channel *v) {
    const effect *e = v->sound;
    v->phase -= v->boundary;
    if (e->loop_end && v->pos/9*16 >= e->loop_end) {
        if (!v->sustained) return 0;
        int16_t prior = v->samples[1+(v->boundary>>16)];
        v->pos = e->loop_begin/16*9;
        v->phase += (e->loop_begin&15)<<16;
        v->predictor[0] = e->loop_history[0];
        v->predictor[1] = e->loop_history[1];
        next_frame(v);
        v->samples[1+(e->loop_begin&15)] = prior;
    } else {
        if (v->pos == e->bytes) return 0;
        next_frame(v);
    }
    return 1;
}

void xb_effects_clear_locked(void) { memset(voices, 0, sizeof(voices)); }

/* Reserve two slots for local sounds. Prefer the lowest game priority,
   then the oldest voice at that priority. */
static channel *choose_voice(unsigned local, unsigned now) {
    channel *victim = NULL;
    unsigned limit = local ? VOICES : WORLD_VOICES;
    for (unsigned n=0; n<limit; ++n) {
        /* Use reserved slots first, leaving the shared pool available. */
        channel *v = &voices[limit-1-n];
        if (!v->sound) return v;
        if (!local && v->local) continue;
        if (!victim || v->local < victim->local ||
            (v->local == victim->local && (v->priority < victim->priority ||
             (v->priority == victim->priority && now-v->start > now-victim->start))))
            victim = v;
    }
    return victim;
}

/* Match the continuous slot update at 80007168. Multiple emitters with
   the same ID share a voice, with the loudest request winning each frame. */
static channel *sustained_voice(const effect *e) {
    for (unsigned i=0; i<VOICES; ++i)
        if (voices[i].sound==e && voices[i].sustained) return &voices[i];
    return NULL;
}

void xb_effects_tick(uint32_t frame, double decay) {
    if (!(decay>0)) return;
    int drop = decay>=32767 ? 32767 : (int)ceil(decay);
    xb_media_lock();
    for (unsigned i=0; i<VOICES; ++i) {
        channel *v = &voices[i];
        if (!v->sound || !v->sustained || frame-v->frame<=1) continue;
        int gain = v->gain > drop ? v->gain-drop : 0;
        if (gain) {
            v->left = v->left*gain/v->gain;
            v->right = v->right*gain/v->gain;
            v->gain = gain;
        } else {
            v->release[0] = v->last[0];
            v->release[1] = v->last[1];
            v->sound = NULL;
        }
    }
    xb_media_unlock();
}

int xb_effect_request(enum xb_effect_source source, int priority, unsigned id,
                      uint32_t pitch_bits, int gain, unsigned pan, int continuous, uint32_t frame) {
    float pitch;
    memcpy(&pitch, &pitch_bits, sizeof(pitch));
    unsigned local = source == XB_EFFECT_LOCAL;
    if (id>=SOUNDS || !bank[id].data || gain<=0 || gain>32767 ||
        pan>127 || !(pitch>=0.01f && pitch<=2.0f)) {
        ++sote_effect_status[10];
        return 0;
    }
    unsigned start = GetTickCount();
    unsigned step = (unsigned)(pitch*(44100.0f/48000.0f)*65536.0f+0.5f);
    float angle = pan * (1.570796327f/127.0f);
    int left = (int)(gain*cosf(angle)), right = (int)(gain*sinf(angle));
    xb_media_lock();
    if (!xb_movie_playing) {
        channel *v = continuous ? sustained_voice(&bank[id]) : NULL;
        if (v) {
            if (frame!=v->frame || gain>=v->gain) {
                v->step = step;
                v->left = left;
                v->right = right;
                v->priority = priority;
                v->gain = gain;
                v->frame = frame;
            }
            ++sote_effect_status[9];
        } else if ((v=choose_voice(local, start)) && (!v->sound || local || priority>=v->priority)) {
            channel next = {.sound=&bank[id], .step=step, .start=start, .priority=priority,
                            .local=local, .left=left, .right=right, .gain=gain,
                            .sustained=continuous!=0, .frame=frame};
            if (v->sound) {
                ++sote_effect_status[3];
                next.release[0] = v->last[0];
                next.release[1] = v->last[1];
            } else {
                next.release[0] = v->release[0];
                next.release[1] = v->release[1];
            }
            *v = next;
            ++sote_effect_status[2];
            if (local) ++sote_effect_status[8];
        } else {
            /* As in 80007278, reject a lower-priority event when full.
               Retrying via the slower synth can play it out of order. */
            ++sote_effect_status[11];
        }
    }
    xb_media_unlock();
    return 1;
}

static void mark_attack(channel *v) {
    xb_effect_attacks *a = &xb_block_attacks;
    if (!a->count++ || (int32_t)(v->start-a->start)<0) a->start = v->start;
    if (v->local) {
        if (!a->local_count++ || (int32_t)(v->start-a->local_start)<0) a->local_start = v->start;
    }
    v->audible = 1;
}

void xb_effects_mix_locked(int16_t *out, unsigned frames) {
    for (unsigned i=0; i<VOICES; ++i) {
        channel *v = &voices[i];
        if (!frames) continue;
        if (!v->sound) {
            if (v->release[0] || v->release[1]) {
                for (unsigned f=0; f<24 && f<frames; ++f) {
                    out[2*f] = clip(out[2*f]+v->release[0]*(int)(23-f)/24);
                    out[2*f+1] = clip(out[2*f+1]+v->release[1]*(int)(23-f)/24);
                }
                v->release[0] = v->release[1] = 0;
            }
            continue;
        }
        if (!v->pos) {
            unsigned age = GetTickCount()-v->start;
            unsigned id = (unsigned)(v->sound-bank);
            ++sote_effect_status[4];
            sote_effect_status[5] = age;
            if (age>sote_effect_status[6]) sote_effect_status[6] = age;
            sote_effect_status[7] = id;
            start_wave(v);
        }
        for (unsigned f=0; f<frames; ++f) {
            while (v->phase >= v->boundary) {
                if (!advance_frame(v)) { v->sound = NULL; break; }
            }
            if (!v->sound) break;
            unsigned k = 1+(v->phase>>16);
            int frac = v->phase & 65535;
            int sample = (v->samples[k]*(65536-frac)+v->samples[k+1]*frac)>>16;
            int tail_l = 0, tail_r = 0;
            /* Fade a stolen voice over half a millisecond without delaying
               or fading in the new attack. */
            if (f<24) {
                tail_l = v->release[0]*(int)(23-f)/24;
                tail_r = v->release[1]*(int)(23-f)/24;
            }
            int l = tail_l + ((sample*v->left)>>15);
            int r = tail_r + ((sample*v->right)>>15);
            v->last[0] = clip(l);
            v->last[1] = clip(r);
            int mixed_l = clip(out[2*f]+l), mixed_r = clip(out[2*f+1]+r);
            /* Credit only an actual change of at least -40 dBFS. Exclude
               the release of the previous voice from the measurement. */
            if (!v->audible && (abs(mixed_l-clip(out[2*f]+tail_l))>=328 ||
                                abs(mixed_r-clip(out[2*f+1]+tail_r))>=328))
                mark_attack(v);
            out[2*f] = mixed_l;
            out[2*f+1] = mixed_r;
            v->phase += v->step;
        }
        v->release[0] = v->release[1] = 0;
    }
}
