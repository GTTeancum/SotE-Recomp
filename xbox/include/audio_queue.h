#pragma once
/* SDL fills one block as the others play. The current block is, on
   average, halfway through when a movie begins mixing. */
#define XB_DMA_BLOCKS 3
#define XB_DMA_FRAMES 256
#define XB_MOVIE_LEAD_MS (((2 * XB_DMA_BLOCKS - 3) * XB_DMA_FRAMES + 48) / 96)

/* The retail scheduler uses 48,822 us per batch and half that when
   both AI slots are occupied. Scale both with the synthesis window. */
enum {
    /* One 256-frame callback consumes up to 118 guest frames at 22050 Hz.
       Round up to a whole 16-frame synthesis unit. */
    XB_SOUND_MARGIN = ((XB_DMA_FRAMES * 22050 + 47999) / 48000 + 15) & ~15,
    XB_SOUND_SUBDIVISIONS = 3,
    XB_SOUND_PERIOD_US = 0xBEB6 / XB_SOUND_SUBDIVISIONS,
    XB_SOUND_RETRY_US = XB_SOUND_PERIOD_US / 2
};
static inline unsigned xb_sound_target(unsigned retail_frames) {
    return ((retail_frames / XB_SOUND_SUBDIVISIONS) + 15u) & ~15u;
}
