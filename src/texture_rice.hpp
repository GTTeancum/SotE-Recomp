#pragma once

// Rice/GLideN64 texture names for runtime lookup of the V1 HD pack (issues
// #43, #47, #48, #49). The pack's art is named by the Rice checksum of the
// texels and palette the game uploaded. Some of those images were bound to
// RT64 hashes predicted offline from ROM palettes, but SOTE relights palettes
// in RDRAM, so the predicted hashes never occur. Computing the Rice name at
// upload time finds the art without depending on a predicted hash.
//
// Only read from RDRAM here; nothing is written to guest memory.

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <json/json.hpp>

namespace sote::texture_rice {

constexpr uint32_t rdram_size = 0x800000;

// Load and draw parameters, mirroring RT64's LoadOperation/LoadTile fields
// that the Rice name depends on.
struct LoadInfo {
    bool block = false;           // true: LoadBlock, false: LoadTile
    uint32_t address = 0;         // source image address in RDRAM
    uint32_t texture_width = 0;   // source image width in texels
    uint32_t texture_siz = 0;
    uint32_t uls = 0, ult = 0, lrs = 0, lrt = 0;  // load tile coordinates
    uint32_t load_siz = 0;
    uint32_t load_masks = 0, load_maskt = 0;
};

struct DrawInfo {
    uint32_t fmt = 0, siz = 0, line = 0;
    uint32_t uls = 0, ult = 0, lrs = 0, lrt = 0;
    uint32_t masks = 0, maskt = 0, cms = 0, cmt = 0;
};

struct PaletteInfo {
    uint32_t address = 0;  // RDRAM address the TLUT load starts at, after its tile offset
};

namespace detail {
inline uint32_t calculate_dxt(uint32_t txl2words) {
    return txl2words == 0 ? 1U : (2048 + txl2words - 1) / txl2words;
}

inline uint32_t txl2_words(uint32_t width, uint32_t siz) {
    static constexpr uint32_t size_bytes[4] = {0, 1, 2, 4};
    if (siz == 0) return std::max(1U, width / 16);
    return std::max(1U, width * size_bytes[siz & 3] / 8);
}

inline uint32_t reverse_dxt(uint32_t value, uint32_t width, uint32_t siz) {
    if (value == 0x800) return 1;
    uint32_t low = 2047 / value;
    if (calculate_dxt(low) > value) ++low;
    const uint32_t high = 2047 / (value - 1);
    if (low == high) return low;
    for (uint32_t i = low; i <= high; ++i) {
        if (txl2_words(width, siz) == i) return i;
    }
    return (low + high) / 2;
}

// RDRAM is stored as native 32-bit words, exactly as RT64's dumps copy it,
// so the checksum reads the same bytes the dump-based tools read.
inline bool readable(uint32_t start, uint64_t count) {
    return start < rdram_size && count <= rdram_size - start;
}

inline uint32_t rice_crc32(const uint8_t* rdram, uint32_t start, int width, int height, int siz, uint32_t stride) {
    uint32_t crc = 0;
    const int bytes_per_line = width << siz >> 1;
    for (int y = height - 1, row = 0; y >= 0; --y, ++row) {
        uint32_t esi = 0;
        const uint8_t* src = rdram + start + uint32_t(row) * stride;
        for (int x = bytes_per_line - 4; x >= 0; x -= 4) {
            uint32_t word;
            std::memcpy(&word, src + x, sizeof(word));
            esi = word ^ uint32_t(x);
            crc = (crc << 4) + ((crc >> 28) & 15);
            crc += esi;
        }
        esi ^= uint32_t(y);
        crc += esi;
    }
    return crc;
}
}  // namespace detail

struct Name {
    uint32_t texels = 0;
    uint32_t fmt = 0, siz = 0;
    bool has_palette = false;
    uint32_t palette = 0;
};

// Returns false when the load cannot be named (e.g. TLUT loads, reads that
// would leave RDRAM, or textures larger than Rice would hash).
inline bool compute(const uint8_t* rdram, const LoadInfo& load, const DrawInfo& draw,
                    bool uses_tlut, const PaletteInfo& palette, Name& out) {
    int width = 0, height = 0;
    uint32_t stride = 0;
    uint32_t start = load.address;
    if (!load.block) {
        uint32_t tile_width = (std::max(int(load.lrs >> 2) - int(load.uls >> 2), 0) + 1) & 0x3FF;
        uint32_t tile_height = (std::max(int(load.lrt >> 2) - int(load.ult >> 2), 0) + 1) & 0x3FF;
        if (load.load_masks != 0) tile_width = std::min(tile_width, 1U << load.load_masks);
        stride = load.texture_width << load.texture_siz >> 1;
        width = int(std::min(tile_width, load.texture_width));
        if (load.load_siz > draw.siz) width <<= load.load_siz - draw.siz;
        height = int(load.load_maskt != 0 ? std::min(tile_height, 1U << load.load_maskt) : tile_height);
        start += ((load.uls >> 2) << load.texture_siz >> 1) + stride * (load.ult >> 2);
    } else {
        const int tile_width = std::max(int(draw.lrs >> 2) - int(draw.uls >> 2), 0) + 1;
        const int tile_height = std::max(int(draw.lrt >> 2) - int(draw.ult >> 2), 0) + 1;
        const int mask_width = draw.masks == 0 ? tile_width : (1 << draw.masks);
        const int mask_height = draw.maskt == 0 ? tile_height : (1 << draw.maskt);
        const bool clamps = draw.masks == 0 || (draw.cms & 2) != 0;
        const bool clampt = draw.maskt == 0 || (draw.cmt & 2) != 0;
        width = (clamps && tile_width <= 256) ? std::min(mask_width, tile_width) : mask_width;
        height = ((clampt && tile_height <= 256) || mask_height > 256) ? std::min(mask_height, tile_height) : mask_height;
        if (draw.siz == 3) {
            stride = draw.line << 4;
        } else if (load.lrt == 0) {
            stride = draw.line << 3;
        } else {
            uint32_t dxt = load.lrt;
            if (dxt > 1) dxt = detail::reverse_dxt(dxt, load.texture_width, load.texture_siz);
            stride = dxt << 3;
        }
        const uint32_t row_bytes = load.texture_width << load.texture_siz >> 1;
        start += ((load.uls >> 2) << load.texture_siz >> 1) + row_bytes * load.ult;
    }
    if (width <= 0 || height <= 0 || width * height > 16384) return false;
    const uint32_t bytes_per_line = uint32_t(width) << draw.siz >> 1;
    if (bytes_per_line == 0 || uint64_t(bytes_per_line) * uint32_t(height) > 65536) return false;
    if (!detail::readable(start, uint64_t(height - 1) * stride + bytes_per_line)) return false;

    out = {};
    out.texels = detail::rice_crc32(rdram, start, width, height, int(draw.siz), stride);
    out.fmt = draw.fmt;
    out.siz = draw.siz;
    if (uses_tlut) {
        if (draw.siz > 1) return false;
        uint32_t maximum = 0;
        for (int y = 0; y < height && maximum < (draw.siz == 0 ? 15U : 255U); ++y) {
            const uint8_t* row = rdram + start + uint32_t(y) * stride;
            const uint32_t count = draw.siz == 0 ? uint32_t(width) >> 1 : uint32_t(width);
            for (uint32_t x = 0; x < count; ++x) {
                const uint8_t v = row[x];
                maximum = std::max(maximum, draw.siz == 0 ? uint32_t(std::max(v >> 4, v & 15)) : uint32_t(v));
            }
        }
        const uint32_t entries = maximum + 1;
        const uint32_t palette_stride = draw.siz == 0 ? 32 : 512;
        // The checksum reads whole words; round up so a partial last word stays inside RDRAM.
        if (!detail::readable(palette.address, (entries * 2 + 3) & ~3U)) return false;
        out.has_palette = true;
        out.palette = detail::rice_crc32(rdram, palette.address, int(entries), 1, 2, palette_stride);
    }
    return true;
}

inline std::string key_text(uint32_t texels, uint32_t fmt, uint32_t siz, bool has_palette, uint32_t palette) {
    char text[40];
    if (has_palette) {
        std::snprintf(text, sizeof(text), "%08x#%u#%u#%08x", texels, fmt, siz, palette);
    } else {
        std::snprintf(text, sizeof(text), "%08x#%u#%u", texels, fmt, siz);
    }
    return text;
}

// The replacement hash bound in rt64.json for a Rice key. FNV-1a, same as
// tools/build_rice_bindings.py.
inline uint64_t alias(std::string_view key) {
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : std::string_view("SOTE-rice-v1")) hash = (hash ^ c) * 1099511628211ULL;
    for (unsigned char c : key) hash = (hash ^ c) * 1099511628211ULL;
    return hash == 0 ? 1 : hash;
}

struct Manifest {
    std::map<std::string, uint64_t, std::less<>> keys;  // Rice key (with or without palette) -> alias
    std::set<uint64_t> bound;  // RT64 content hashes the same packs already bind
};

inline uint64_t parse_hash(const std::string& text) {
    uint64_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (text.size() != 16 || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        throw std::runtime_error("invalid texture hash");
    return value;
}

// Loads <pack>/sote_rice.json and the hashes <pack>/rt64.json binds. A pack
// without the manifest contributes nothing. A malformed manifest is rejected whole.
inline void load(const std::filesystem::path& pack, Manifest& destination) {
    std::ifstream input(pack / "sote_rice.json");
    if (!input) return;
    const auto root = nlohmann::json::parse(input);
    if (root.at("version") != 1 || !root.at("keys").is_array())
        throw std::runtime_error("unsupported Rice manifest");
    Manifest additions;
    for (const auto& item : root.at("keys")) {
        const std::string key = item.at("rice").get<std::string>();
        const uint64_t hash = parse_hash(item.at("hash").get<std::string>());
        if (key.size() < 12 || key.size() > 30 || hash != alias(key))
            throw std::runtime_error("Rice manifest hash does not match key");
        additions.keys.emplace(key, hash);
    }
    std::ifstream database(pack / "rt64.json");
    if (!database) throw std::runtime_error("Rice manifest without rt64.json");
    const auto db = nlohmann::json::parse(database);
    for (const auto& texture : db.at("textures")) {
        const auto& hashes = texture.at("hashes");
        if (hashes.contains("rt64")) additions.bound.insert(parse_hash(hashes.at("rt64").get<std::string>()));
    }
    for (const auto& [key, hash] : additions.keys) {
        if (!additions.bound.count(hash))
            throw std::runtime_error("Rice manifest alias is not bound in rt64.json");
    }
    destination.keys.insert(additions.keys.begin(), additions.keys.end());
    destination.bound.insert(additions.bound.begin(), additions.bound.end());
}

// The alias to use, or 0. A texture whose content hash the pack already binds
// keeps that binding. Otherwise the exact name (texels and palette) is tried,
// then the texels alone, which the manifest lists only when unambiguous.
inline uint64_t find(const Manifest& manifest, uint64_t content_hash, const Name& name) {
    if (manifest.bound.count(content_hash)) return 0;
    if (name.has_palette) {
        const auto exact = manifest.keys.find(key_text(name.texels, name.fmt, name.siz, true, name.palette));
        if (exact != manifest.keys.end()) return exact->second;
    }
    const auto texels = manifest.keys.find(key_text(name.texels, name.fmt, name.siz, false, 0));
    return texels == manifest.keys.end() ? 0 : texels->second;
}

}  // namespace sote::texture_rice
