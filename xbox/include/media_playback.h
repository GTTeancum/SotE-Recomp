#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Power-of-two stereo frame ring. The producer publishes whole blocks. Only
   the AC97 worker advances read and phase while a voice is playing. */
enum { XB_PCM_FRAMES = 32768 };
typedef struct {
    int16_t (*pcm)[2];
    unsigned capacity;
    unsigned read, write, phase, rate, gain;
    unsigned active, eof, sound, pending_gap;
} xb_pcm_voice;
unsigned xb_pcm_space(const xb_pcm_voice *voice);
void xb_pcm_write(xb_pcm_voice *voice, const int16_t *pcm, unsigned frames);
void xb_media_mix(int16_t *output, unsigned frames);
extern xb_pcm_voice xb_movie_voice, xb_speech_voice;
void xb_speech_draw(uint8_t *ram, uint32_t ptr, unsigned slot);
void xb_speech_hide(unsigned slot);
void xb_speech_tick(uint8_t *ram);
extern volatile unsigned xb_movie_playing;
enum { XB_MOVIE_SKIPPED = 2 };
int xb_movie_play(const char *file);
int xb_movie_available(const char *file);
int xb_any_movies(void);
int xb_movie_skip_button(void);
void xb_movie_dispatch(uint8_t *rdram);
void xb_media_lock(void);
void xb_media_unlock(void);
void xb_media_lock_init(void);
int xb_movie_story_sprite(uint8_t *rdram, uint32_t sprite);
void xb_present_movie(const uint8_t *image, unsigned w, unsigned h, unsigned stride,
                      const uint32_t *palette);
unsigned xb_movie_handoff_buttons(uint8_t *rdram, unsigned buttons);
int xb_movie_cover_native(void);
#ifdef __cplusplus
}
#endif
