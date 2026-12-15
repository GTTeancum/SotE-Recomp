#pragma once
#include <stdint.h>

void xb_effects_init(void);
enum xb_effect_source { XB_EFFECT_WORLD, XB_EFFECT_LOCAL };
int xb_effect_request(enum xb_effect_source source, int priority, unsigned id,
                      uint32_t pitch_bits, int gain, unsigned pan, int continuous, uint32_t frame);
void xb_effects_tick(uint32_t frame, double decay);

/* First -40 dBFS PCM contribution of each effect, attached to its AC97 descriptor.
   A block may contain several attacks. Keep the earliest request time. */
typedef struct {
    unsigned count, start, local_count, local_start;
} xb_effect_attacks;
extern xb_effect_attacks xb_block_attacks;
void xb_effects_clear_locked(void);
void xb_effects_mix_locked(int16_t *out, unsigned frames);
