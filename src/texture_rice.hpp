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

#include "texture_rice_checksum.hpp"

namespace sote::texture_rice {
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
