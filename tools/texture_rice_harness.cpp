// Checks src/texture_rice.hpp against RT64 texture dumps.
//
// For each <hash>.v5.<id>.tile.json with its .rice.json/.rice.rdram (and
// palette files), the dumped RDRAM is placed at its original address in an
// otherwise empty RDRAM image, the Rice name is computed exactly as the game
// computes it, and compared with the name tools/match_hd_texture_dumps.py
// derives from the same dump (passed as a TSV: dump stem, expected key).
// It then reports which dumps the pack's Rice manifest would give art to.
//
// Usage: texture_rice_harness <expected.tsv> <pack directory>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "texture_rice.hpp"

namespace {
std::vector<uint8_t> read_bytes(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

nlohmann::json read_json(const std::string& path) {
    std::ifstream input(path);
    return nlohmann::json::parse(input);
}

bool place(std::vector<uint8_t>& rdram, uint32_t start, const std::vector<uint8_t>& bytes) {
    if (start >= rdram.size() || bytes.size() > rdram.size() - start) return false;
    std::copy(bytes.begin(), bytes.end(), rdram.begin() + start);
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: texture_rice_harness <expected.tsv> <pack directory>\n");
        return 2;
    }
    sote::texture_rice::Manifest manifest;
    sote::texture_rice::load(argv[2], manifest);
    std::ifstream list(argv[1]);
    std::string line;
    int checked = 0, mismatched = 0, unnamed = 0, gains = 0;
    std::vector<uint8_t> rdram(sote::texture_rice::rdram_size);
    while (std::getline(list, line)) {
        std::istringstream fields(line);
        std::string stem, expected;
        if (!(fields >> stem >> expected)) continue;
        const auto tile_info = read_json(stem + ".tile.json");
        const auto load_info = read_json(stem + ".rice.json");
        const auto& tile = tile_info.at("tile");
        const auto& load_tile = load_info.at("tile");
        const auto& texture = load_info.at("texture");
        const std::string type = load_info.at("type").is_string() ? load_info.at("type").get<std::string>()
                                                                  : std::to_string(load_info.at("type").get<int>());
        sote::texture_rice::LoadInfo load;
        load.block = type == "Block" || type == "1";
        load.address = texture.at("address");
        load.texture_width = texture.at("width");
        load.texture_siz = texture.at("siz");
        load.uls = load_tile.at("uls"); load.ult = load_tile.at("ult");
        load.lrs = load_tile.at("lrs"); load.lrt = load_tile.at("lrt");
        load.load_siz = load_tile.at("siz");
        load.load_masks = load_tile.at("masks"); load.load_maskt = load_tile.at("maskt");
        sote::texture_rice::DrawInfo draw;
        draw.fmt = tile.at("fmt"); draw.siz = tile.at("siz"); draw.line = tile.at("line");
        draw.uls = tile.at("uls"); draw.ult = tile.at("ult"); draw.lrs = tile.at("lrs"); draw.lrt = tile.at("lrt");
        draw.masks = tile.at("masks"); draw.maskt = tile.at("maskt"); draw.cms = tile.at("cms"); draw.cmt = tile.at("cmt");

        // Recreate the dump's RDRAM start exactly as rt64_rdp_tmem.cpp chose it.
        std::fill(rdram.begin(), rdram.end(), 0);
        uint32_t start = load.address + ((load.uls >> 2) << load.texture_siz >> 1);
        const uint32_t row_bytes = load.texture_width << load.texture_siz >> 1;
        start += load.block ? row_bytes * load.ult : row_bytes * (load.ult >> 2);
        if (!place(rdram, start, read_bytes(stem + ".rice.rdram"))) { ++unnamed; continue; }

        const bool uses_tlut = tile_info.at("tlut").is_string() ? tile_info.at("tlut") != "None"
                                                                : tile_info.at("tlut").get<int>() != 0;
        sote::texture_rice::PaletteInfo palette;
        if (uses_tlut) {
            const auto palette_info = read_json(stem + ".rice.palette.json");
            const auto& ptex = palette_info.at("texture");
            const auto& ptile = palette_info.at("tile");
            const uint32_t prow = uint32_t(ptex.at("width")) << uint32_t(ptex.at("siz")) >> 1;
            palette.address = uint32_t(ptex.at("address")) +
                ((uint32_t(ptile.at("uls")) >> 2) << uint32_t(ptex.at("siz")) >> 1) + prow * (uint32_t(ptile.at("ult")) >> 2);
            if (!place(rdram, palette.address, read_bytes(stem + ".rice.palette.rdram"))) { ++unnamed; continue; }
        }
        sote::texture_rice::Name name;
        if (!sote::texture_rice::compute(rdram.data(), load, draw, uses_tlut, palette, name)) {
            ++unnamed;
            if (expected != "-") std::printf("UNNAMED %s expected %s\n", stem.c_str(), expected.c_str());
            continue;
        }
        const std::string key = sote::texture_rice::key_text(name.texels, name.fmt, name.siz, name.has_palette, name.palette);
        ++checked;
        if (expected != "-" && key != expected) {
            ++mismatched;
            if (mismatched <= 10) std::printf("MISMATCH %s got %s expected %s\n", stem.c_str(), key.c_str(), expected.c_str());
        }
        const auto slash = stem.find_last_of("/\\");
        const uint64_t content = sote::texture_rice::parse_hash(stem.substr(slash + 1, 16));
        const uint64_t found = sote::texture_rice::find(manifest, content, name);
        if (found) {
            ++gains;
            std::printf("ART %s %s -> %016llx\n", stem.substr(slash + 1, 16).c_str(), key.c_str(), (unsigned long long)found);
        }
    }
    std::printf("checked %d, mismatched %d, unnamed %d, would gain art %d\n", checked, mismatched, unnamed, gains);
    return mismatched == 0 ? 0 : 1;
}
