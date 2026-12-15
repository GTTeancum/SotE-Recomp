#include "texture_rice_checksum.hpp"
#include "texture.h"

namespace {
uint64_t append(uint64_t hash, char c) {
    return (hash ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
}
uint64_t hex_word(uint64_t hash, uint32_t word) {
    constexpr char digits[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4)
        hash = append(hash, digits[(word >> shift) & 15]);
    return hash;
}
} // namespace
extern "C" void xb_rice_names(const uint8_t *ram, const xb_tile *t, const xb_texture_source *source,
                              unsigned tlut, unsigned palette, uint64_t names[2]) {
    using namespace sote::texture_rice;
    LoadInfo load{source->type != 0, source->address, source->width, source->siz,
                  source->uls,       source->ult,     source->lrs,   source->lrt,
                  source->load_size, source->mask_s,  source->mask_t};
    DrawInfo draw{t->format, t->size,   t->line,   t->left,   t->top,   t->right,
                  t->bottom, t->mask_s, t->mask_t, t->mode_s, t->mode_t};
    Name name;
    names[0] = names[1] = 0;
    if (!compute(ram, load, draw, tlut != 0, {palette}, name))
        return;
    uint64_t h = 14695981039346656037ULL;
    for (char c : "SOTE-rice-v1")
        if (c)
            h = append(h, c);
    h = hex_word(h, name.texels);
    h = append(append(h, '#'), '0' + name.fmt);
    h = append(append(h, '#'), '0' + name.siz);
    names[1] = h ? h : 1;
    if (name.has_palette) {
        h = hex_word(append(h, '#'), name.palette);
        names[0] = h ? h : 1;
    }
}
