#include "cheats.hpp"
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

#include "host_platform.hpp"
#include <ctime>
#ifdef _WIN32
#include <Windows.h>
#include <DbgHelp.h>
#include <TlHelp32.h>
#else
#include <SDL.h>
#include <execinfo.h>
#include <unistd.h>
#endif

#include "librecomp/game.hpp"
#include "librecomp/overlays.hpp"
#include "librecomp/rsp.hpp"
#include "controls_menu.hpp"
#include "control_bindings.hpp"
#include "frontend.hpp"
#include "graphics_menu.hpp"
#include "diagnostic_progress.hpp"
#include "menu_skin.hpp"
#include "menu_renderer.hpp"
#include "first_person_blaster.hpp"
#include "hd_audio.hpp"
#include "hd_music.hpp"
#include "san_movies.hpp"
#include "rt64_renderer.hpp"
#include "recomp_hooks.h"
#include "ultramodern/error_handling.hpp"
#include "ultramodern/events.hpp"
#include "ultramodern/input.hpp"
#include "ultramodern/renderer_context.hpp"
#include "ultramodern/ultramodern.hpp"

extern "C" void recomp_entrypoint(uint8_t* rdram, recomp_context* ctx);
extern "C" void func_80000E64(uint8_t* rdram, recomp_context* ctx);
extern "C" void func_80017B60(uint8_t* rdram, recomp_context* ctx);
extern "C" void osPiReadIo_recomp(uint8_t* rdram, recomp_context* ctx) {
    constexpr uint32_t cart_physical_base = 0x10000000U;
    constexpr uint32_t cart_size = 0x00C00000U;
    const uint32_t device_address = static_cast<uint32_t>(ctx->r4);
    uint32_t physical_address = device_address & 0x1FFFFFFFU;
    if (physical_address < cart_physical_base) {
        // Some of SOTE's helpers carry cartridge-relative offsets while
        // others retain the usual 0xB0000000 KSEG1 cartridge address.
        physical_address += cart_physical_base;
    }
    if (physical_address < cart_physical_base ||
        physical_address >= cart_physical_base + cart_size) {
        std::fprintf(
            stderr,
            "[sote] invalid PI PIO address: device=%08X physical=%08X\n",
            device_address,
            physical_address);
        std::_Exit(EXIT_FAILURE);
    }
    recomp::do_rom_pio(rdram, ctx->r5, physical_address);
    ctx->r2 = 0;
}
void register_overlays();
RspExitReason aspMain(uint8_t* rdram, uint32_t ucode_addr);

std::atomic<int> display_list_count{0};

namespace {

std::atomic<int> vi_count{0};
std::atomic<int> thread_count{0};
std::atomic<uint64_t> game_frame_count{0};
std::atomic<int> bike_controller_last_vi{-10000};
std::atomic<uint32_t> bike_invalid_delta_count{0};
std::atomic<uint32_t> player_invalid_delta_count{0};
std::atomic<uint32_t> motion_loop_guard_count{0};
std::atomic<uint32_t> audio_negative_exponent_count{0};
std::atomic<uint32_t> invalid_frame_delta_count{0};
std::atomic<uint32_t> rapid_life_loss_count{0};
std::atomic<uint32_t> duplicate_life_loss_suppression_count{0};
std::atomic<uint32_t> committed_life_loss_count{0};
std::atomic<uint16_t> current_scripted_buttons{0};
std::atomic<int8_t> current_scripted_stick_x{0};
std::atomic<int8_t> current_scripted_stick_y{0};
std::atomic<uint32_t> gall_dfob_text_pointer{0};
std::mutex droid_candidate_mutex;
std::array<uint32_t, 64> droid_visual_candidate_objects{};
int last_life_loss_vi = -10000;
int16_t last_life_loss_event = -1;
int last_committed_life_loss_vi = -10000;
int16_t last_committed_life_loss_event = -1;
struct LifeLossEpisode {
    bool active = false;
    uint32_t source = 0;
    uint32_t object = 0;
    uint32_t controller = 0;
    uint32_t death_action = 0;
    int16_t event = -1;
    int normal_since_vi = -1;
};
LifeLossEpisode life_loss_episode;
uint8_t* game_rdram = nullptr;
bool smoke_test = false;
bool frontend_smoke_test = false;
bool muted_output = false;
bool portable_layout = false;
bool persistent_logging = false;
bool smoke_refill_lives = false;
bool smoke_expect_natural_game_over = false;
int smoke_vi_limit = 600;
int smoke_observation_start_vi = 0;
int smoke_observation_start_display_lists = 0;
uint64_t smoke_observation_start_game_frames = 0;
int smoke_expected_level_index = -1;
std::string smoke_expected_level_name;
std::filesystem::path runtime_directory;
std::filesystem::path selected_rom_path;
bool graphics_fullscreen = false;
#ifdef _WIN32
HWND graphics_window = nullptr;
WINDOWPLACEMENT windowed_placement{sizeof(WINDOWPLACEMENT)};
#else
SDL_Window* graphics_window = nullptr;
#endif
std::once_flag symbol_engine_once;
std::atomic<bool> stall_stack_dumped{false};
int last_display_activity_vi = 0;
int last_observed_display_lists = 0;
std::mutex game_frame_mutex;
std::condition_variable game_frame_cv;
int last_game_frame_vi = -1;

struct ScriptedInputPulse {
    int start_vi;
    int duration;
    uint16_t buttons;
    int8_t x;
    int8_t y;
    bool game_frame_timed;
    bool activated;
    char position_axis = 0;
    float position_threshold = 0.0f;
    int trigger_after_vi = 0;
    int triggered_at_vi = -1;
};

std::vector<ScriptedInputPulse> scripted_input;

std::filesystem::path get_executable_directory() {
    return sote::host::executable_directory();
}

uint32_t read_u32_be(const std::vector<uint8_t>& bytes, size_t offset) {
    if (offset + 4 > bytes.size()) {
        std::fprintf(stderr, "[sote] ROM read past end at 0x%zX\n", offset);
        std::_Exit(EXIT_FAILURE);
    }
    return (static_cast<uint32_t>(bytes[offset]) << 24) |
        (static_cast<uint32_t>(bytes[offset + 1]) << 16) |
        (static_cast<uint32_t>(bytes[offset + 2]) << 8) |
        static_cast<uint32_t>(bytes[offset + 3]);
}

std::vector<uint8_t> read_file_bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::fprintf(
            stderr,
            "[sote] failed to open %s\n",
            path.string().c_str());
        std::_Exit(EXIT_FAILURE);
    }

    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    input.seekg(0, std::ios::beg);
    if (size <= 0) {
        std::fprintf(
            stderr,
            "[sote] empty file: %s\n",
            path.string().c_str());
        std::_Exit(EXIT_FAILURE);
    }

    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    input.read(
        reinterpret_cast<char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    if (input.gcount() != static_cast<std::streamsize>(bytes.size())) {
        std::fprintf(
            stderr,
            "[sote] short read: %s\n",
            path.string().c_str());
        std::_Exit(EXIT_FAILURE);
    }
    return bytes;
}

void load_retail_image_from_rom(uint8_t* rdram, recomp_context* ctx) {
    constexpr size_t ogre_header_offset = 0x1F30;
    constexpr size_t compressed_staging_offset = 0x00300000;
    constexpr uint32_t compressed_staging_address = 0x80300000U;
    constexpr uint32_t decompressed_address = 0x80001EC0U;
    constexpr uint32_t stack_address = 0x807FF000U;
    constexpr size_t rdram_size = 0x00800000;

    const std::vector<uint8_t> rom = read_file_bytes(selected_rom_path);
    if (rom.size() <= ogre_header_offset + 16 ||
        std::memcmp(rom.data() + ogre_header_offset, "Ogre", 4) != 0) {
        std::fprintf(
            stderr,
            "[sote] Ogre executable header missing in %s\n",
            selected_rom_path.string().c_str());
        std::_Exit(EXIT_FAILURE);
    }

    const uint32_t compressed_start =
        read_u32_be(rom, ogre_header_offset + 8);
    const uint32_t compressed_end =
        read_u32_be(rom, ogre_header_offset + 12);
    if (compressed_start <= ogre_header_offset ||
        compressed_end <= compressed_start ||
        compressed_end > rom.size()) {
        std::fprintf(
            stderr,
            "[sote] invalid Ogre compressed range %08X-%08X\n",
            compressed_start,
            compressed_end);
        std::_Exit(EXIT_FAILURE);
    }

    const size_t compressed_size = compressed_end - compressed_start;
    if (compressed_staging_offset + compressed_size > rdram_size) {
        std::fprintf(stderr, "[sote] compressed executable is too large\n");
        std::_Exit(EXIT_FAILURE);
    }

    for (size_t i = 0; i < compressed_size; ++i) {
        MEM_B(i, static_cast<int32_t>(compressed_staging_address)) =
            rom[compressed_start + i];
    }
    ctx->r4 = static_cast<int32_t>(compressed_staging_address);
    ctx->r5 = static_cast<int32_t>(decompressed_address);
    ctx->r29 = static_cast<int32_t>(stack_address);
    func_80000E64(rdram, ctx);
    if (static_cast<uint32_t>(ctx->r2) != decompressed_address + 0xEC880U) {
        std::fprintf(
            stderr,
            "[sote] ROM decompressor returned %08X\n",
            static_cast<uint32_t>(ctx->r2));
        std::_Exit(EXIT_FAILURE);
    }
    std::printf(
        "[sote] retail executable decompressed from ROM: %zu bytes\n",
        compressed_size);
    std::fflush(stdout);
}

void initialize_persistent_logging() {
    const std::filesystem::path log_directory =
        runtime_directory / "logs";
    std::error_code error;
    std::filesystem::create_directories(log_directory, error);
    if (error) {
        return;
    }

    for (const auto& name : {"sote-latest.log", "sote-latest-errors.log"}) {
        auto previous = log_directory / (std::string{name} + ".previous");
        std::filesystem::copy_file(log_directory / name, previous,
            std::filesystem::copy_options::overwrite_existing, error);
        error.clear();
    }

    FILE* stdout_file = nullptr;
    FILE* stderr_file = nullptr;
    const std::string stdout_path =
        (log_directory / "sote-latest.log").string();
    const std::string stderr_path =
        (log_directory / "sote-latest-errors.log").string();
    stdout_file = std::freopen(stdout_path.c_str(), "w", stdout);
    stderr_file = std::freopen(stderr_path.c_str(), "w", stderr);
    if (!stdout_file || !stderr_file) return;

    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    persistent_logging = true;

    const auto now = std::time(nullptr);
    const auto* local_time = std::localtime(&now);
    char timestamp[32]{};
    if (local_time) std::strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", local_time);
#ifdef _WIN32
    const auto process_id = GetCurrentProcessId();
#else
    const auto process_id = getpid();
#endif
    std::printf("[sote] session started %s pid=%lu\n", timestamp,
        static_cast<unsigned long>(process_id));
}

uint32_t read_guest_word(uint8_t* rdram, uint32_t address) {
    const gpr guest_address = static_cast<gpr>(
        static_cast<int32_t>(address));
    return static_cast<uint32_t>(MEM_W(0, guest_address));
}

void write_guest_word(
    uint8_t* rdram,
    uint32_t address,
    uint32_t value) {
    const gpr guest_address = static_cast<gpr>(
        static_cast<int32_t>(address));
    MEM_W(0, guest_address) = value;
}

uint16_t read_guest_half(uint8_t* rdram, uint32_t address) {
    const gpr guest_address = static_cast<gpr>(
        static_cast<int32_t>(address));
    return static_cast<uint16_t>(MEM_H(0, guest_address));
}

void write_guest_half(
    uint8_t* rdram,
    uint32_t address,
    uint16_t value) {
    const gpr guest_address = static_cast<gpr>(
        static_cast<int32_t>(address));
    MEM_H(0, guest_address) = value;
}

void write_guest_byte(
    uint8_t* rdram,
    uint32_t address,
    uint8_t value) {
    const gpr guest_address = static_cast<gpr>(
        static_cast<int32_t>(address));
    MEM_B(0, guest_address) = value;
}

uint8_t read_guest_byte(uint8_t* rdram, uint32_t address) {
    const gpr guest_address = static_cast<gpr>(
        static_cast<int32_t>(address));
    return static_cast<uint8_t>(MEM_BU(0, guest_address));
}

float read_guest_float(uint8_t* rdram, uint32_t address) {
    const uint32_t bits = read_guest_word(rdram, address);
    float value = 0.0F;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

double read_guest_double(uint8_t* rdram, uint32_t address) {
    const uint64_t bits =
        (static_cast<uint64_t>(read_guest_word(rdram, address)) << 32) |
        read_guest_word(rdram, address + sizeof(uint32_t));
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

struct BikeTelemetry {
    bool valid = false;
    int32_t stage = 0;
    int32_t result = 0;
    int32_t lives = 0;
    int32_t failure_condition = 0;
    int16_t event = 0;
};

BikeTelemetry previous_bike_telemetry;
struct GeneralFailureTelemetry {
    bool valid = false;
    int32_t lives = 0;
    int32_t result = 0;
    int32_t stage = 0;
    int32_t failure_condition = 0;
    int16_t event = 0;
};

GeneralFailureTelemetry previous_general_telemetry;
bool san_logo_started = false;
std::atomic<int> san_intro_story_pending{-1};
std::atomic<bool> san_intro_story_attempted{false};
// Accessed only by the guest story-load and sprite hooks.
bool hoth_boot_comic_deferred = false;
int16_t san_last_movie_event = INT16_MIN;
bool san_game_over_started = false;
uint64_t san_game_over_movie_token = 0;
int san_game_over_handoff_start_vi = -1;
std::atomic<bool> san_game_over_handoff_active{false};
int16_t san_pending_story_skip_event = INT16_MIN;
bool san_ending_sequence_pending = false;
uint64_t san_ending_first_token = 0;
int san_ending_advance_start_vi = -1;
std::atomic<bool> san_ending_handoff_active{false};
bool san_ord_boss_story_handoff_pending = false;
std::atomic<bool> san_gall_boss_cue_pending{false};
bool san_gall_boss_started = false;
std::atomic<bool> san_palace_boss_cue_pending{false};
bool san_palace_boss_started = false;

int read_current_level_index(uint8_t* rdram) {
    constexpr uint32_t profile_table = 0x8018BBF8U;
    constexpr uint32_t profile_size = 0x7AU;
    constexpr uint32_t current_profile_offset = 0x5U;
    constexpr uint32_t current_level_offset = 0x8U;
    const uint8_t profile =
        read_guest_byte(rdram, profile_table + current_profile_offset);
    if (profile >= 4) {
        return -1;
    }
    return read_guest_byte(
        rdram,
        profile_table + profile * profile_size + current_level_offset);
}

bool event_matches_level(int level_index, int16_t event) {
    switch (level_index) {
        case 0: return event == 2 || event == 3;
        case 1: return event == 4;
        case 2: return event == 6;
        // Ord Mantell's active route advances through four event records.
        // The passive smoke only reached 7; synthesized actions exposed the
        // legitimate 7 -> 8 transition, and 11 begins Gall Spaceport.
        case 3:
            return event >= 7 && event <= 10;
        case 4:
            return event == 11 || event == 12 ||
                event == 13 || event == 14 || event == 15;
        case 5: return event == 16 || event == 17;
        case 6: return event >= 18 && event <= 20;
        case 7: return event == 24 || event == 25;
        case 8: return event == 26 || event == 27;
        case 9: return event == 28 || event == 29 || event == 30;
        default: return false;
    }
}

int level_index_for_event(int16_t event) {
    for (int level_index = 0; level_index < 10; ++level_index) {
        if (event_matches_level(level_index, event)) {
            return level_index;
        }
    }
    return -1;
}

const char* level_name_for_index(int level_index) {
    static constexpr const char* names[] = {
        "battle_of_hoth",
        "escape_from_echo_base",
        "asteroid_field",
        "ord_mantell_junkyard",
        "gall_spaceport",
        "mos_eisley_beggars_canyon",
        "imperial_freighter",
        "sewers_of_imperial_city",
        "xizors_palace",
        "skyhook_battle",
    };
    if (level_index < 0 ||
        level_index >= static_cast<int>(std::size(names))) {
        return "unknown";
    }
    return names[level_index];
}

const char* san_intro_for_event(int16_t event) {
    // Chapter openings and the Ord IG-88 story play their matching PC film.
    // Later checkpoints must not replay a chapter introduction.
    switch (event) {
        // Event 2 is the title/menu, not the opening comic sequence.
        case 4: return "L02INTRO.SAN";
        // Asteroid entry is handled before loading event 6 (no gameplay flash).
        // Event 7 must finish its Part II crawl before replacing its comic.
        case 9: return "L04BOSS.SAN";
        case 11: return "L05INTRO.SAN";
        case 16: return "L06INTRO.SAN";
        case 18: return "L07INTRO.SAN";
        case 19: return "L07INTRO.SAN"; // Direct level selection enters here.
        case 24: return "L08INTRO.SAN";
        case 28: return "L10INTRO.SAN";
        default: return nullptr;
    }
}

int16_t san_story_skip_destination(int16_t event) {
    // Verified native Start-skip transitions for story sequences whose PC
    // movie narrates the same material. Keep later mission objectives intact.
    switch (event) {
        case 0: return 2;  // Pre-title comic sequence -> title/menu.
        case 9: return 10; // IG-88 comic panels -> native arena reveal.
        case 7: return 8;   // Ord Mantell story -> playable hover train.
        case 11: return 14; // Gall story -> ship-side "find Boba Fett" briefing.
        case 16: return 17; // Mos Eisley story -> playable speeder bike.
        case 18: return 20; // Freighter story -> playable ship interior.
        case 19: return 20; // Selected Freighter closing story -> gameplay.
        case 24: return 25; // Sewers story -> playable sewer objective.
        case 28: return 29; // Skyhook story -> playable turret battle.
        default: return INT16_MIN;
    }
}

const char* san_movie_for_event(int16_t event) {
    switch (event) {
        case 10:
            return "L04BOSS.SAN";
        case 14:
            // This event opens with "find Boba Fett"; it is not the boss
            // encounter. Keep the movie off this entry transition.
            return nullptr;
        case 27:
            // The Gladiator Droid's reveal is later than event-27 entry.
            return nullptr;
        default:
            return nullptr;
    }
}

void trace_gall_boss_objects(uint8_t* rdram, int vi) {
    if (rdram == nullptr || std::getenv("SOTE_TRACE_GALL_BOSS") == nullptr)
        return;
    struct BossState {
        uint32_t object = 0;
        uint16_t record_flags = 0;
        uint16_t object_flags = 0;
        float health = 0.0f;
        uint32_t actor_tag = 0;
        uint32_t command = 0;
        uint32_t phase = 0;
    };
    static std::array<BossState, 8> previous{};
    static uint32_t last_base = 0;
    static int32_t previous_stage = INT32_MIN;
    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    if (event != 15) {
        previous_stage = INT32_MIN;
        previous.fill({});
        last_base = 0;
        return;
    }

    const int32_t stage = static_cast<int32_t>(
        read_guest_word(rdram, 0x800DD340U));
    if (stage != previous_stage) {
        std::printf("[sote][gall-boss] VI=%d stage=%d previous_stage=%d "
                    "result=%d transition=%d->%d\n",
                    vi, stage, previous_stage,
                    static_cast<int32_t>(read_guest_word(rdram, 0x800DD2B0U)),
                    read_guest_byte(rdram, 0x800D2558U),
                    static_cast<int16_t>(
                        read_guest_half(rdram, 0x800D255CU)));
        std::fflush(stdout);
        previous_stage = stage;
    }

    constexpr uint32_t pool = 0x80112838U;
    const int32_t count = static_cast<int32_t>(read_guest_word(rdram, pool + 8));
    const int32_t stride = static_cast<int32_t>(read_guest_word(rdram, pool + 12));
    const uint32_t base = read_guest_word(rdram, pool + 16);
    if (count < 0 || count > 4096 || stride < 0x9C || stride > 4096 ||
        base < 0x80000000U ||
        static_cast<uint64_t>(base) +
            static_cast<uint64_t>(count) * stride > 0x80800000ULL)
        return;

    if (base != last_base) {
        previous.fill({});
        last_base = base;
    }
    for (int32_t index = 0; index < count; ++index) {
        const uint32_t record = base + index * stride;
        const uint32_t object = read_guest_word(rdram, record + 0x98U);
        if (object < 0x80000000U || object > 0x80800000U - 0x5D0U ||
            read_guest_word(rdram, object) != 0x426F7373U)
            continue;
        const BossState current{
            object,
            read_guest_half(rdram, record + 0x68U),
            read_guest_half(rdram, object + 6U),
            read_guest_float(rdram, object + 0x60U),
            read_guest_word(rdram, object + 0x78U),
            read_guest_word(rdram, object + 0x584U),
            read_guest_word(rdram, object + 0x588U),
        };
        BossState* prior = nullptr;
        for (auto& slot : previous) {
            if (slot.object == object) { prior = &slot; break; }
        }
        if (prior == nullptr) {
            for (auto& slot : previous) {
                if (slot.object == 0) { prior = &slot; break; }
            }
        }
        if (prior == nullptr) continue;
        if (prior->object != current.object ||
            prior->record_flags != current.record_flags ||
            prior->object_flags != current.object_flags ||
            prior->actor_tag != current.actor_tag ||
            prior->command != current.command ||
            prior->phase != current.phase ||
            std::fabs(prior->health - current.health) > 0.001f) {
            std::printf(
                "[sote][gall-boss] VI=%d record=%d object=%08X "
                "actor=%08X command=%08X phase=%08X timer=%08X "
                "record_flags=%04X object_flags=%04X health=%.3f "
                "pos=%.1f,%.1f,%.1f result=%d stage=%d "
                "transition=%d->%d\n",
                vi, index, object, current.actor_tag, current.command,
                current.phase,
                read_guest_word(rdram, object + 0x58CU),
                current.record_flags,
                current.object_flags, current.health,
                read_guest_float(rdram, object + 0x50U),
                read_guest_float(rdram, object + 0x54U),
                read_guest_float(rdram, object + 0x58U),
                static_cast<int32_t>(read_guest_word(rdram, 0x800DD2B0U)),
                static_cast<int32_t>(read_guest_word(rdram, 0x800DD340U)),
                read_guest_byte(rdram, 0x800D2558U),
                static_cast<int16_t>(
                    read_guest_half(rdram, 0x800D255CU)));
            std::fflush(stdout);
            *prior = current;
        }
    }
}

void trace_palace_boss_object(uint8_t* rdram, int vi) {
    if (rdram == nullptr || std::getenv("SOTE_TRACE_PALACE_BOSS") == nullptr)
        return;
    static uint32_t previous_object = 0;
    static uint32_t previous_command = UINT32_MAX;
    static uint32_t previous_phase = UINT32_MAX;
    static uint16_t previous_record_flags = UINT16_MAX;
    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    if (event != 27) {
        previous_object = 0;
        previous_command = UINT32_MAX;
        previous_phase = UINT32_MAX;
        previous_record_flags = UINT16_MAX;
        return;
    }
    constexpr uint32_t pool = 0x80112838U;
    const int32_t count = static_cast<int32_t>(read_guest_word(rdram, pool + 8));
    const int32_t stride = static_cast<int32_t>(read_guest_word(rdram, pool + 12));
    const uint32_t base = read_guest_word(rdram, pool + 16);
    if (count < 0 || count > 4096 || stride < 0x9C || stride > 4096 ||
        base < 0x80000000U ||
        static_cast<uint64_t>(base) + static_cast<uint64_t>(count) * stride >
            0x80800000ULL)
        return;
    for (int32_t index = 0; index < count; ++index) {
        const uint32_t record = base + index * stride;
        const uint32_t object = read_guest_word(rdram, record + 0x98U);
        if (object < 0x80000000U || object > 0x80800000U - 0x58CU ||
            read_guest_word(rdram, object) != 0x426F7373U ||
            read_guest_word(rdram, object + 0x78U) != 0x676C6164U)
            continue;
        const uint32_t command = read_guest_word(rdram, object + 0x584U);
        const uint32_t phase = read_guest_word(rdram, object + 0x588U);
        const uint16_t flags = read_guest_half(rdram, record + 0x68U);
        if (object != previous_object || command != previous_command ||
            phase != previous_phase || flags != previous_record_flags) {
            std::printf("[sote][palace-boss] VI=%d record=%d actor=%08X "
                        "command=%u phase=%u flags=%04X stage=%d result=%d "
                        "pos=%.1f,%.1f,%.1f\n",
                vi, index, object, command, phase, flags,
                static_cast<int32_t>(read_guest_word(rdram, 0x800DD340U)),
                static_cast<int32_t>(read_guest_word(rdram, 0x800DD2B0U)),
                read_guest_float(rdram, object + 0x50U),
                read_guest_float(rdram, object + 0x54U),
                read_guest_float(rdram, object + 0x58U));
            std::fflush(stdout);
            previous_object = object;
            previous_command = command;
            previous_phase = phase;
            previous_record_flags = flags;
        }
        return;
    }
}

void inject_gall_boss_cue_for_test(uint8_t* rdram, int vi) {
    const char* requested = std::getenv("SOTE_DIAGNOSTIC_GALL_BOSS_CUE_VI");
    const char* native_requested =
        std::getenv("SOTE_DIAGNOSTIC_GALL_BOSS_NATIVE_COMMAND_VI");
    if ((requested == nullptr && native_requested == nullptr) || rdram == nullptr)
        return;
    const auto vi_selected = [vi](const char* list) {
        for (const char* entry = list; entry != nullptr && *entry != '\0';) {
            if (std::atoi(entry) == vi) return true;
            const char* comma = std::strchr(entry, ',');
            entry = comma != nullptr ? comma + 1 : nullptr;
        }
        return false;
    };
    const bool direct_cue = vi_selected(requested);
    const bool native_command = vi_selected(native_requested);
    if (!direct_cue && !native_command) return;
    std::printf("[sote][san] diagnostic Gall %s requested VI=%d event=%u\n",
        native_command ? "native command" : "cue", vi,
        read_guest_half(rdram, 0x8013CE0EU));
    if (read_guest_half(rdram, 0x8013CE0EU) != 15U)
        return;
    constexpr uint32_t pool = 0x80112838U;
    const int32_t count = static_cast<int32_t>(read_guest_word(rdram, pool + 8));
    const int32_t stride = static_cast<int32_t>(read_guest_word(rdram, pool + 12));
    const uint32_t base = read_guest_word(rdram, pool + 16);
    std::printf("[sote][san] diagnostic Gall pool count=%d stride=%d base=%08X\n",
        count, stride, base);
    if (count < 0 || count > 4096 || stride < 0x9C || stride > 4096 ||
        base < 0x80000000U ||
        static_cast<uint64_t>(base) + static_cast<uint64_t>(count) * stride >
            0x80800000ULL)
        return;
    for (int32_t index = 0; index < count; ++index) {
        const uint32_t object =
            read_guest_word(rdram, base + index * stride + 0x98U);
        if (object < 0x80000000U || object > 0x80800000U - 0x58CU ||
            read_guest_word(rdram, object) != 0x426F7373U ||
            read_guest_word(rdram, object + 0x78U) != 0x626F6261U)
            continue;
        const uint32_t original = read_guest_word(rdram, object + 0x584U);
        write_guest_word(rdram, object + 0x584U, 10U);
        std::printf("[sote][san] diagnostic synthetic Gall command 10 VI=%d mode=%s\n",
            vi, native_command ? "native" : "direct cue");
        if (!native_command) {
            sote_gall_boss_movie_cue(rdram, object);
            write_guest_word(rdram, object + 0x584U, original);
        }
        return;
    }
}

void inject_palace_boss_cue_for_test(uint8_t* rdram, int vi) {
    const char* requested =
        std::getenv("SOTE_DIAGNOSTIC_PALACE_BOSS_CUE_VI");
    const char* native_requested =
        std::getenv("SOTE_DIAGNOSTIC_PALACE_BOSS_NATIVE_COMMAND_VI");
    const bool direct_cue = requested != nullptr && std::atoi(requested) == vi;
    const bool native_command = native_requested != nullptr &&
        std::atoi(native_requested) == vi;
    if ((!direct_cue && !native_command) || rdram == nullptr ||
        read_guest_half(rdram, 0x8013CE0EU) != 27U)
        return;
    constexpr uint32_t pool = 0x80112838U;
    const int32_t count = static_cast<int32_t>(read_guest_word(rdram, pool + 8));
    const int32_t stride = static_cast<int32_t>(read_guest_word(rdram, pool + 12));
    const uint32_t base = read_guest_word(rdram, pool + 16);
    if (count < 0 || count > 4096 || stride < 0x9C || stride > 4096 ||
        base < 0x80000000U ||
        static_cast<uint64_t>(base) + static_cast<uint64_t>(count) * stride >
            0x80800000ULL)
        return;
    for (int32_t index = 0; index < count; ++index) {
        const uint32_t object =
            read_guest_word(rdram, base + index * stride + 0x98U);
        if (object < 0x80000000U || object > 0x80800000U - 0x58CU ||
            read_guest_word(rdram, object) != 0x426F7373U ||
            read_guest_word(rdram, object + 0x78U) != 0x676C6164U)
            continue;
        const uint32_t original = read_guest_word(rdram, object + 0x584U);
        write_guest_word(rdram, object + 0x584U, 10U);
        std::printf("[sote][san] diagnostic synthetic Palace command 10 VI=%d mode=%s\n",
            vi, native_command ? "native" : "direct cue");
        if (!native_command) {
            sote_palace_boss_movie_cue(rdram, object);
            write_guest_word(rdram, object + 0x584U, original);
        }
        return;
    }
}

void update_san_movie_triggers(uint8_t* rdram) {
    if (rdram == nullptr ||
        display_list_count.load(std::memory_order_relaxed) == 0) {
        return;
    }
    if (!sote::graphics_menu::pc_cutscenes_enabled()) {
        san_logo_started = true;
        san_pending_story_skip_event = INT16_MIN;
        san_ending_sequence_pending = false;
        san_ending_advance_start_vi = -1;
        san_ending_handoff_active.store(false, std::memory_order_relaxed);
        san_game_over_movie_token = 0;
        san_game_over_handoff_start_vi = -1;
        san_game_over_handoff_active.store(false, std::memory_order_relaxed);
        san_ord_boss_story_handoff_pending = false;
        san_gall_boss_cue_pending.store(false, std::memory_order_relaxed);
        san_gall_boss_started = false;
        san_palace_boss_cue_pending.store(false, std::memory_order_relaxed);
        san_palace_boss_started = false;
        sote::san_movies::stop_playback();
        const int16_t current_event = static_cast<int16_t>(
            read_guest_half(rdram, 0x8013CE0EU));
        san_last_movie_event = current_event;
        return;
    }
    if (const char* preview = std::getenv("SOTE_SAN_PREVIEW")) {
        if (!san_logo_started && preview[0] != '\0') {
            san_logo_started = true;
            sote::san_movies::play_movie(preview);
        }
        return;
    }
    if (!san_logo_started) {
        san_logo_started = true;
        // A process-local route can bypass only the logo/long-time movies to
        // inspect level trigger timing without sending host input.
        if (std::getenv("SOTE_DIAGNOSTIC_SKIP_SAN_STARTUP") == nullptr)
            sote::san_movies::play_startup_sequence();
    }
    const int story_ready = san_intro_story_pending.exchange(-1, std::memory_order_relaxed);
    if (story_ready >= 0) san_pending_story_skip_event = static_cast<int16_t>(story_ready);
    if (sote::san_movies::playback_active()) {
        return;
    }
    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    if (event != 0 && event != 7) san_intro_story_attempted.store(false, std::memory_order_relaxed);
    if (event != 15) {
        san_gall_boss_cue_pending.store(false, std::memory_order_relaxed);
        san_gall_boss_started = false;
    }
    if (event != 27) {
        san_palace_boss_cue_pending.store(false, std::memory_order_relaxed);
        san_palace_boss_started = false;
    }
    const int32_t result = static_cast<int32_t>(
        read_guest_word(rdram, 0x800DD2B0U));
    if (san_pending_story_skip_event != INT16_MIN) {
        const int16_t from_event = san_pending_story_skip_event;
        const int16_t destination = san_story_skip_destination(from_event);
        if (event != from_event || destination == INT16_MIN) {
            san_pending_story_skip_event = INT16_MIN;
        } else if (result == 2 && read_guest_byte(rdram, 0x800D2558U) == 0) {
            san_pending_story_skip_event = INT16_MIN;
            // Match the native comic exit at 8003CD54/8003CD68. Jumping
            // past its remaining panels must release its pause prohibition;
            // otherwise func_80026010 forces every later Pause request off.
            write_guest_word(rdram, 0x8018BBF0U, 0);
            write_guest_word(rdram, 0x800DD2C0U, 0);
            write_guest_half(rdram, 0x800D255CU,
                static_cast<uint16_t>(destination));
            write_guest_byte(rdram, 0x800D2558U, 2);
            if (from_event == 0) san_last_movie_event = 2;
            std::printf("[sote][san] PC story complete; native skip %d -> %d\n",
                from_event, destination);
            std::fflush(stdout);
            return;
        }
    }
    // Native story screens can request the main-menu music cue while a
    // chapter event is active (the Freighter's event 19 does). The event and
    // result gates below, not the current music cue, decide movie placement.
    const int event_level = level_index_for_event(event);
    if (event_level >= 0) {
        const int32_t lives = static_cast<int32_t>(
            read_guest_word(rdram, 0x800E0EB0U));
        if (lives < 0) {
            if (!san_game_over_started) {
                san_game_over_started = true;
                if (sote::san_movies::play_movie("GAMEOVER.SAN"))
                    san_game_over_movie_token = sote::san_movies::playback_token();
            }
            return;
        }
        san_game_over_started = false;
    }
    // Echo Base's opening belongs before the loaded mission is exposed.
    // State 1 is level entry; waiting for active state 2 lets its opening
    // gameplay render before the PC movie starts. Keep other event gates.
    if (result != 2 && !(event == 4 && result == 1)) {
        return;
    }
    if (event == 15 && !san_gall_boss_started &&
        san_gall_boss_cue_pending.exchange(false, std::memory_order_relaxed)) {
        san_gall_boss_started =
            sote::san_movies::play_movie("L05BOSS.SAN");
        // Use ordinary movie playback: freeze the guest until the film
        // ends or is skipped, then resume its untouched native reveal.
        std::printf("[sote][san] Gall Boba encounter cue: %s\n",
            san_gall_boss_started ? "L05BOSS.SAN started" : "movie unavailable");
        std::fflush(stdout);
        return;
    }
    if (event == 27 && !san_palace_boss_started &&
        san_palace_boss_cue_pending.exchange(false, std::memory_order_relaxed)) {
        san_palace_boss_started =
            sote::san_movies::play_movie("L09BOSS.SAN");
        std::printf("[sote][san] Palace Gladiator encounter cue: %s\n",
            san_palace_boss_started ? "L09BOSS.SAN started" : "movie unavailable");
        std::fflush(stdout);
        return;
    }
    if (event != san_last_movie_event) {
        san_last_movie_event = event;
        if (event == 10 && san_ord_boss_story_handoff_pending) {
            san_ord_boss_story_handoff_pending = false;
            return; // Event 9 already played the same IG-88 PC film.
        }
        if (event == 31) {
            // The N64 epilogue shows the memorial and Dash's survival in
            // sequence, then rolls credits without changing the event id.
            if (sote::san_movies::play_sequence(
                    {"L11LOSE.SAN", "L11WIN.SAN"})) {
                san_ending_sequence_pending = true;
                san_ending_first_token = sote::san_movies::playback_token();
                san_ending_advance_start_vi = -1;
            }
            return;
        }
        if (const char* movie = san_movie_for_event(event)) {
            (void)sote::san_movies::play_movie(movie);
            return;
        }
        if (const char* movie = san_intro_for_event(event)) {
            const bool playing = sote::san_movies::play_movie(movie);
            std::printf("[sote][san] chapter intro event=%d result=%d VI=%d movie=%s started=%d\n",
                event, result, vi_count.load(std::memory_order_relaxed), movie, playing);
            std::fflush(stdout);
            if (playing && event == 9)
                san_ord_boss_story_handoff_pending = true;
            if (playing && san_story_skip_destination(event) != INT16_MIN)
                san_pending_story_skip_event = event;
        }
    }
}

void note_life_loss_cadence(
    int vi,
    int16_t event,
    int32_t previous_lives,
    int32_t current_lives,
    const char* level_name) {
    // Human Hoth telemetry captured duplicate deductions 190 and 330 VIs
    // after the preceding real death. Active fingerprint runs then exposed
    // callback storms through 658 VIs on the same player object, while the
    // next plausible independently playable death was 1,884 VIs later.
    // Treat the first thirty seconds as one death/respawn episode.
    constexpr int minimum_plausible_respawn_vis = 1800;
    const int elapsed_vis = vi - last_life_loss_vi;
    if (event == last_life_loss_event &&
        elapsed_vis >= 0 &&
        elapsed_vis < minimum_plausible_respawn_vis) {
        const uint32_t occurrence =
            rapid_life_loss_count.fetch_add(
                1, std::memory_order_relaxed) + 1;
        std::printf(
            "[sote][anomaly] RAPID LIFE LOSS level=%s VI=%d "
            "elapsed_vis=%d lives=%d->%d event=%d occurrence=%u\n",
            level_name,
            vi,
            elapsed_vis,
            previous_lives,
            current_lives,
            event,
            occurrence);
    }
    last_life_loss_vi = vi;
    last_life_loss_event = event;
}

void log_general_failure_telemetry(int vi) {
    if (game_rdram == nullptr) {
        return;
    }

    const int16_t early_event = static_cast<int16_t>(
        read_guest_half(game_rdram, 0x8013CE0EU));
    if (smoke_refill_lives &&
        event_matches_level(smoke_expected_level_index, early_event)) {
        const int32_t early_lives = static_cast<int32_t>(
            read_guest_word(game_rdram, 0x800E0EB0U));
        if (early_lives <= 0) {
            constexpr int32_t diagnostic_lives = 3;
            write_guest_word(
                game_rdram,
                0x800E0EB0U,
                static_cast<uint32_t>(diagnostic_lives));
            std::printf(
                "[sote][smoke] REFILLED PRE-OBSERVATION LIVES "
                "expected_level=%s VI=%d lives=%d event=%d\n",
                smoke_expected_level_name.c_str(),
                vi,
                diagnostic_lives,
                early_event);
        }
    }
    if (vi < smoke_observation_start_vi) {
        return;
    }

    GeneralFailureTelemetry current{};
    current.valid = true;
    current.lives = static_cast<int32_t>(
        read_guest_word(game_rdram, 0x800E0EB0U));
    current.result = static_cast<int32_t>(
        read_guest_word(game_rdram, 0x800DD2B0U));
    current.stage = static_cast<int32_t>(
        read_guest_word(game_rdram, 0x800DD340U));
    current.failure_condition = static_cast<int32_t>(
        read_guest_word(game_rdram, 0x800DD364U));
    current.event = static_cast<int16_t>(
        read_guest_half(game_rdram, 0x8013CE0EU));
    const int actual_level_index = read_current_level_index(game_rdram);
    const int event_level_index = level_index_for_event(current.event);
    const bool diagnostic_smoke = smoke_expected_level_index >= 0;

    // Human sessions use the same persistent diagnostics as headless smoke.
    // Previously only the bike controller produced level-specific output, so
    // a later Gall failure disappeared into generic VI heartbeats.
    if (!diagnostic_smoke) {
        if (event_level_index < 0) {
            return;
        }
        const char* level_name = level_name_for_index(event_level_index);
        const bool level_changed =
            !previous_general_telemetry.valid ||
            current.event != previous_general_telemetry.event;
        if (level_changed &&
            current.lives < 0 &&
            current.result != 4) {
            // The retail game stores extra lives, so 3 represents the four
            // lives shown to the player. A game-over path can leave -1 in
            // this global while returning to the level menu; carrying it
            // into the next selected level causes an immediate game over.
            constexpr int32_t restored_extra_lives = 3;
            std::printf(
                "[sote][lives] restored new-level stock level=%s VI=%d "
                "lives=%d->%d result=%d event=%d\n",
                level_name,
                vi,
                current.lives,
                restored_extra_lives,
                current.result,
                current.event);
            write_guest_word(
                game_rdram,
                0x800E0EB0U,
                static_cast<uint32_t>(restored_extra_lives));
            current.lives = restored_extra_lives;
        }
        if (level_changed) {
            std::printf(
                "[sote][gameplay] LEVEL STATE level=%s level_index=%d "
                "profile_index=%d VI=%d lives=%d result=%d stage=%d "
                "failure_condition=%d event=%d frame_delta=%.6f\n",
                level_name,
                event_level_index,
                actual_level_index,
                vi,
                current.lives,
                current.result,
                current.stage,
                current.failure_condition,
                current.event,
                read_guest_double(game_rdram, 0x8018E998U));
        } else {
            if (current.lives < previous_general_telemetry.lives) {
                note_life_loss_cadence(
                    vi,
                    current.event,
                    previous_general_telemetry.lives,
                    current.lives,
                    level_name);
                std::printf(
                    "[sote][failure] LIFE LOST level=%s VI=%d "
                    "lives=%d->%d result=%d stage=%d "
                    "failure_condition=%d event=%d frame_delta=%.6f\n",
                    level_name,
                    vi,
                    previous_general_telemetry.lives,
                    current.lives,
                    current.result,
                    current.stage,
                    current.failure_condition,
                    current.event,
                    read_guest_double(game_rdram, 0x8018E998U));
                if (std::getenv("SOTE_DIAGNOSTIC_STOP_ON_LIFE_LOSS") != nullptr) {
                    std::printf("[sote][diagnostic] stopped on life loss at VI=%d\n", vi);
                    std::fflush(nullptr);
                    std::_Exit(42);
                }
            }
            if (current.lives < 0 &&
                previous_general_telemetry.lives >= 0) {
                std::printf(
                    "[sote][failure] GAME OVER CONDITION level=%s VI=%d "
                    "lives=%d result=%d stage=%d failure_condition=%d "
                    "event=%d\n",
                    level_name,
                    vi,
                    current.lives,
                    current.result,
                    current.stage,
                    current.failure_condition,
                    current.event);
            }
            if (current.result != previous_general_telemetry.result) {
                std::printf(
                    "[sote][failure] RESULT TRANSITION level=%s VI=%d "
                    "result=%d->%d lives=%d stage=%d "
                    "failure_condition=%d event=%d\n",
                    level_name,
                    vi,
                    previous_general_telemetry.result,
                    current.result,
                    current.lives,
                    current.stage,
                    current.failure_condition,
                    current.event);
            }
        }
        if (vi % 600 == 0) {
            std::printf(
                "[sote][gameplay] LEVEL HEARTBEAT level=%s VI=%d "
                "lives=%d result=%d stage=%d failure_condition=%d "
                "event=%d frame_delta=%.6f display_lists=%d\n",
                level_name,
                vi,
                current.lives,
                current.result,
                current.stage,
                current.failure_condition,
                current.event,
                read_guest_double(game_rdram, 0x8018E998U),
                display_list_count.load(std::memory_order_relaxed));
        }
        std::fflush(stdout);
        previous_general_telemetry = current;
        return;
    }

    // The event identifies the actively executing sub-level. Some routes do
    // not commit the profile's current-level byte until a later transition,
    // so that save field is diagnostic context rather than route authority.
    const bool route_matches =
        event_matches_level(smoke_expected_level_index, current.event);
    const bool profile_still_matches = route_matches;

    if (!previous_general_telemetry.valid) {
        smoke_observation_start_display_lists =
            display_list_count.load(std::memory_order_relaxed);
        smoke_observation_start_game_frames =
            game_frame_count.load(std::memory_order_relaxed);
        std::printf(
            "[sote][smoke] LEVEL OBSERVATION START expected_index=%d "
            "actual_index=%d route_ok=%d expected_name=%s VI=%d "
            "lives=%d result=%d stage=%d "
            "failure_condition=%d event=%d\n",
            smoke_expected_level_index,
            actual_level_index,
            route_matches ? 1 : 0,
            smoke_expected_level_name.c_str(),
            vi,
            current.lives,
            current.result,
            current.stage,
            current.failure_condition,
            current.event);
        if (!route_matches) {
            std::fprintf(
                stderr,
                "[sote][smoke] LEVEL ROUTE MISMATCH expected_index=%d "
                "actual_index=%d expected_name=%s VI=%d\n",
                smoke_expected_level_index,
                actual_level_index,
                smoke_expected_level_name.c_str(),
                vi);
            std::fflush(nullptr);
            std::_Exit(EXIT_FAILURE);
        }
    } else {
        // Diagnostic event jumps leave the starting level on purpose.
        if (!profile_still_matches &&
            std::getenv("SOTE_DIAGNOSTIC_EVENT_JUMPS") == nullptr) {
            if (smoke_expect_natural_game_over &&
                previous_general_telemetry.lives == -1 &&
                previous_general_telemetry.result == 4) {
                if (sote::san_movies::playback_active()) {
                    return;
                }
                std::printf(
                    "[sote][smoke] NATURAL GAME OVER COMPLETE "
                    "expected_index=%d expected_name=%s VI=%d "
                    "lives=%d result=%d event=%d\n",
                    smoke_expected_level_index,
                    smoke_expected_level_name.c_str(),
                    vi,
                    previous_general_telemetry.lives,
                    previous_general_telemetry.result,
                    previous_general_telemetry.event);
                std::fflush(nullptr);
                std::_Exit(EXIT_SUCCESS);
            }
            std::fprintf(
                stderr,
                "[sote][smoke] LEVEL EXITED expected_index=%d "
                "actual_index=%d expected_name=%s VI=%d event=%d\n",
                smoke_expected_level_index,
                actual_level_index,
                smoke_expected_level_name.c_str(),
                vi,
                current.event);
            std::fflush(nullptr);
            std::_Exit(EXIT_FAILURE);
        }
        if (current.lives < previous_general_telemetry.lives) {
            note_life_loss_cadence(
                vi,
                current.event,
                previous_general_telemetry.lives,
                current.lives,
                smoke_expected_level_name.c_str());
            std::printf(
                "[sote][failure] LIFE LOST expected_level=%s VI=%d "
                "actual_index=%d lives=%d->%d result=%d stage=%d "
                "failure_condition=%d event=%d\n",
                smoke_expected_level_name.c_str(),
                vi,
                actual_level_index,
                previous_general_telemetry.lives,
                current.lives,
                current.result,
                current.stage,
                current.failure_condition,
                current.event);
        }
        if (current.lives < 0 && previous_general_telemetry.lives >= 0) {
            std::printf(
                "[sote][failure] GAME OVER CONDITION expected_level=%s VI=%d "
                "actual_index=%d lives=%d result=%d stage=%d "
                "failure_condition=%d event=%d\n",
                smoke_expected_level_name.c_str(),
                vi,
                actual_level_index,
                current.lives,
                current.result,
                current.stage,
                current.failure_condition,
                current.event);
            if (smoke_refill_lives) {
                constexpr int32_t diagnostic_lives = 3;
                write_guest_word(
                    game_rdram,
                    0x800E0EB0U,
                    static_cast<uint32_t>(diagnostic_lives));
                current.lives = diagnostic_lives;
                std::printf(
                    "[sote][smoke] REFILLED LIVES expected_level=%s "
                    "VI=%d lives=%d\n",
                    smoke_expected_level_name.c_str(),
                    vi,
                    diagnostic_lives);
            }
        }
        if (current.result != previous_general_telemetry.result) {
            std::printf(
                "[sote][failure] RESULT TRANSITION expected_level=%s "
                "VI=%d actual_index=%d result=%d->%d lives=%d stage=%d "
                "failure_condition=%d event=%d\n",
                smoke_expected_level_name.c_str(),
                vi,
                actual_level_index,
                previous_general_telemetry.result,
                current.result,
                current.lives,
                current.stage,
                current.failure_condition,
                current.event);
        }
    }
    if (vi % 600 == 0) {
        std::printf(
            "[sote][smoke] LEVEL HEARTBEAT expected_level=%s VI=%d "
            "observed_vis=%d actual_index=%d lives=%d result=%d stage=%d "
            "failure_condition=%d event=%d display_lists=%d\n",
            smoke_expected_level_name.c_str(),
            vi,
            vi - smoke_observation_start_vi,
            actual_level_index,
            current.lives,
            current.result,
            current.stage,
            current.failure_condition,
            current.event,
            display_list_count.load(std::memory_order_relaxed));
    }
    std::fflush(stdout);
    previous_general_telemetry = current;
}

void log_bike_telemetry(int vi) {
    if (game_rdram == nullptr) {
        return;
    }

    uint8_t* rdram = game_rdram;
    if (vi - bike_controller_last_vi.load(std::memory_order_relaxed) > 2) {
        previous_bike_telemetry.valid = false;
        return;
    }

    BikeTelemetry current{};
    current.valid = true;
    current.stage = static_cast<int32_t>(
        read_guest_word(rdram, 0x800DD340U));
    current.result = static_cast<int32_t>(
        read_guest_word(rdram, 0x800DD2B0U));
    current.lives = static_cast<int32_t>(
        read_guest_word(rdram, 0x800E0EB0U));
    current.failure_condition = static_cast<int32_t>(
        read_guest_word(rdram, 0x800DD364U));
    current.event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    const float stage_timer =
        read_guest_float(rdram, 0x800DD344U);
    const float failure_timer =
        read_guest_float(rdram, 0x800DEB78U);
    const double frame_delta =
        read_guest_double(rdram, 0x8018E998U);

    const bool changed =
        !previous_bike_telemetry.valid ||
        current.stage != previous_bike_telemetry.stage ||
        current.result != previous_bike_telemetry.result ||
        current.lives != previous_bike_telemetry.lives ||
        current.failure_condition !=
            previous_bike_telemetry.failure_condition ||
        current.event != previous_bike_telemetry.event;
    if (changed || vi % 60 == 0) {
        std::printf(
            "[sote][bike] VI=%d stage=%d stage_timer=%.3f "
            "result=%d lives=%d failure_timer=%.3f "
            "failure_condition=%d event=%d frame_delta=%.6f\n",
            vi,
            current.stage,
            stage_timer,
            current.result,
            current.lives,
            failure_timer,
            current.failure_condition,
            current.event,
            frame_delta);
    }

    if (previous_bike_telemetry.valid &&
        current.lives < previous_bike_telemetry.lives) {
        std::printf(
            "[sote][bike] LIFE LOST at VI=%d: %d -> %d "
            "(stage=%d timer=%.3f result=%d)\n",
            vi,
            previous_bike_telemetry.lives,
            current.lives,
            current.stage,
            stage_timer,
            current.result);
    }
    if (previous_bike_telemetry.valid &&
        current.result != previous_bike_telemetry.result &&
        (current.result == 3 ||
         current.result == 4 ||
         current.result == 6)) {
        const char* reason =
            current.result == 4
                ? "GAME OVER / lives exhausted"
                : current.result == 6
                    ? "stage retry / mission failure"
                    : "bike failure timer expired";
        std::printf(
            "[sote][bike] FAILURE TRANSITION at VI=%d: result %d -> %d "
            "(%s, lives=%d stage=%d stage_timer=%.3f "
            "failure_timer=%.3f condition=%d event=%d)\n",
            vi,
            previous_bike_telemetry.result,
            current.result,
            reason,
            current.lives,
            current.stage,
            stage_timer,
            failure_timer,
            current.failure_condition,
            current.event);
    }
    std::fflush(stdout);
    previous_bike_telemetry = current;
}

RspExitReason run_sote_audio_rsp(uint8_t* rdram, uint32_t ucode_addr) {
    const auto start = std::chrono::steady_clock::now();
    const RspExitReason result = aspMain(rdram, ucode_addr);
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start);
    static std::atomic<uint64_t> task_count{0};
    const uint64_t count = ++task_count;
    if (std::getenv("SOTE_TRACE_AUDIO_RSP") != nullptr &&
        (count <= 10 || count % 30 == 0)) {
        std::printf(
            "[sote] audio RSP=%llu duration=%lld us\n",
            static_cast<unsigned long long>(count),
            static_cast<long long>(elapsed.count()));
        std::fflush(stdout);
    }
    return result;
}

bool parse_scripted_button(
    std::string_view name,
    uint16_t& buttons,
    int8_t& x,
    int8_t& y) {
    if (name == "a") buttons |= 0x8000;
    else if (name == "b") buttons |= 0x4000;
    else if (name == "z") buttons |= 0x2000;
    else if (name == "start") buttons |= 0x1000;
    else if (name == "up") buttons |= 0x0800;
    else if (name == "down") buttons |= 0x0400;
    else if (name == "left") buttons |= 0x0200;
    else if (name == "right") buttons |= 0x0100;
    else if (name == "l") buttons |= 0x0020;
    else if (name == "r") buttons |= 0x0010;
    else if (name == "cu") buttons |= 0x0008;
    else if (name == "cd") buttons |= 0x0004;
    else if (name == "cl") buttons |= 0x0002;
    else if (name == "cr") buttons |= 0x0001;
    else if (name == "stick_up") y = 80;
    else if (name == "stick_down") y = -80;
    else if (name == "stick_left") x = -80;
    else if (name == "stick_right") x = 80;
    // Explicit magnitudes, e.g. stick_y=40. The four named directions above
    // only ever produce full deflection, which cannot distinguish a control
    // path that scales with stick travel from one that merely tests a
    // threshold.
    else if (name.substr(0, 8) == "stick_x=" ||
             name.substr(0, 8) == "stick_y=") {
        const std::string magnitude{name.substr(8)};
        if (magnitude.empty()) return false;
        const int value = std::clamp(std::atoi(magnitude.c_str()), -80, 80);
        if (name[6] == 'x') {
            x = static_cast<int8_t>(value);
        } else {
            y = static_cast<int8_t>(value);
        }
    }
    else return false;
    return true;
}

void parse_scripted_input(const char* specification) {
    std::string script = specification;
    size_t cursor = 0;
    while (cursor < script.size()) {
        const size_t entry_end = script.find(',', cursor);
        const std::string_view entry{
            script.data() + cursor,
            (entry_end == std::string::npos ? script.size() : entry_end) -
                cursor};
        const size_t first_colon = entry.find(':');
        const size_t second_colon =
            first_colon == std::string_view::npos
                ? std::string_view::npos
                : entry.find(':', first_colon + 1);
        if (first_colon == std::string_view::npos ||
            second_colon == std::string_view::npos) {
            std::fprintf(
                stderr,
                "[sote] invalid scripted input entry: %.*s\n",
                static_cast<int>(entry.size()),
                entry.data());
            std::_Exit(EXIT_FAILURE);
        }
        // Prefix a start with 'g' to count rendered game frames instead of
        // video interrupts. This keeps contained gameplay probes aligned when
        // capture scheduling changes the VI-to-game-frame ratio.
        const std::string_view start_spec = entry.substr(0, first_colon);
        const bool game_frame_timed =
            !start_spec.empty() && start_spec.front() == 'g';
        // A world-position trigger keeps a narrow obstacle input tied to
        // the train's actual position when VI and game-frame clocks drift.
        // Syntax: y>-322.5@1200:8:b (axis, threshold, earliest VI).
        const bool position_triggered = start_spec.size() > 3 &&
            (start_spec.front() == 'x' || start_spec.front() == 'y' ||
             start_spec.front() == 'z') && start_spec[1] == '>';
        const size_t position_at = position_triggered
            ? start_spec.find('@') : std::string_view::npos;
        if (position_triggered && position_at == std::string_view::npos) {
            std::fprintf(stderr, "[sote] position input needs @earliestVI\n");
            std::_Exit(EXIT_FAILURE);
        }
        const int start_vi = position_triggered
            ? std::atoi(std::string(start_spec.substr(position_at + 1)).c_str())
            : std::atoi(std::string(start_spec.substr(
                game_frame_timed ? 1 : 0)).c_str());
        ScriptedInputPulse pulse{
            start_vi,
            std::atoi(std::string(entry.substr(
                first_colon + 1,
                second_colon - first_colon - 1)).c_str()),
            0,
            0,
            0,
            game_frame_timed,
            false};
        if (position_triggered) {
            pulse.position_axis = start_spec.front();
            pulse.position_threshold = std::strtof(
                std::string(start_spec.substr(2, position_at - 2)).c_str(),
                nullptr);
            pulse.trigger_after_vi = start_vi;
        }
        std::string_view names = entry.substr(second_colon + 1);
        size_t name_cursor = 0;
        while (name_cursor < names.size()) {
            const size_t name_end = names.find('+', name_cursor);
            const std::string_view name = names.substr(
                name_cursor,
                (name_end == std::string_view::npos ? names.size() : name_end) -
                    name_cursor);
            if (!parse_scripted_button(
                    name, pulse.buttons, pulse.x, pulse.y)) {
                std::fprintf(
                    stderr,
                    "[sote] unknown scripted input: %.*s\n",
                    static_cast<int>(name.size()),
                    name.data());
                std::_Exit(EXIT_FAILURE);
            }
            if (name_end == std::string_view::npos) break;
            name_cursor = name_end + 1;
        }
        if (pulse.start_vi <= 0 || pulse.duration <= 0) {
            std::fprintf(stderr, "[sote] scripted start and duration must be positive\n");
            std::_Exit(EXIT_FAILURE);
        }
        scripted_input.push_back(pulse);
        if (entry_end == std::string::npos) break;
        cursor = entry_end + 1;
    }
    std::printf(
        "[sote] loaded %zu scripted input pulse(s)\n",
        scripted_input.size());
}

#ifdef _WIN32
LONG WINAPI report_unhandled_exception(EXCEPTION_POINTERS* exception) {
    const DWORD code = exception->ExceptionRecord->ExceptionCode;
    std::fprintf(stderr, "[sote] fault context: quit_requested=%d vi=%d\n",
        ultramodern::is_quitting(), vi_count.load());
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) &&
        exception->ExceptionRecord->NumberParameters >= 2) {
        const auto* info = exception->ExceptionRecord->ExceptionInformation;
        const auto* target = reinterpret_cast<const void*>(info[1]);
        std::fprintf(stderr, "[sote] access=%s address=%p\n",
            info[0] == 0 ? "read" : info[0] == 1 ? "write" :
            info[0] == 8 ? "execute" : "unknown", target);
        MEMORY_BASIC_INFORMATION page{};
        if (VirtualQuery(target, &page, sizeof(page)) == sizeof(page)) {
            const char* state = page.State == MEM_FREE ? "free" :
                page.State == MEM_RESERVE ? "reserved" : "committed";
            std::fprintf(stderr, "[sote] fault page: state=%s", state);
            if (page.State == MEM_COMMIT)
                std::fprintf(stderr, " protection=0x%lX", page.Protect);
            std::fputc('\n', stderr);
        }
    }
    std::fflush(stderr);
    const DWORD64 address =
        static_cast<DWORD64>(exception->ContextRecord->Rip);
    HANDLE process = GetCurrentProcess();
    SymInitialize(process, nullptr, TRUE);

    alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + MAX_SYM_NAME] = {};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = MAX_SYM_NAME;
    DWORD64 displacement = 0;
    DWORD line_displacement = 0;
    IMAGEHLP_LINE64 source_line{};
    source_line.SizeOfStruct = sizeof(source_line);
    if (SymFromAddr(process, address, &displacement, symbol)) {
        std::fprintf(
            stderr,
            "[sote] native exception %08lX at %s+0x%llX (%p)\n",
            code,
            symbol->Name,
            static_cast<unsigned long long>(displacement),
            reinterpret_cast<void*>(address));
    } else {
        std::fprintf(
            stderr,
            "[sote] native exception %08lX at %p\n",
            code,
            reinterpret_cast<void*>(address));
    }
    if (SymGetLineFromAddr64(
            process, address, &line_displacement, &source_line)) {
        std::fprintf(
            stderr,
            "[sote] source: %s:%lu\n",
            source_line.FileName,
            source_line.LineNumber);
    }
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = exception->ContextRecord->Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrStack.Offset = exception->ContextRecord->Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = exception->ContextRecord->Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    for (int depth = 0; depth < 16; ++depth) {
        if (!StackWalk64(
                IMAGE_FILE_MACHINE_AMD64,
                process,
                GetCurrentThread(),
                &frame,
                exception->ContextRecord,
                nullptr,
                SymFunctionTableAccess64,
                SymGetModuleBase64,
                nullptr) ||
            frame.AddrPC.Offset == 0) {
            break;
        }
        displacement = 0;
        if (SymFromAddr(process, frame.AddrPC.Offset, &displacement, symbol)) {
            std::fprintf(
                stderr,
                "[sote]   #%d %s+0x%llX\n",
                depth,
                symbol->Name,
                static_cast<unsigned long long>(displacement));
        } else {
            std::fprintf(
                stderr,
                "[sote]   #%d %p\n",
                depth,
                reinterpret_cast<void*>(frame.AddrPC.Offset));
        }
        if (SymGetLineFromAddr64(
                process,
                frame.AddrPC.Offset,
                &line_displacement,
                &source_line)) {
            std::fprintf(
                stderr,
                "[sote]      %s:%lu\n",
                source_line.FileName,
                source_line.LineNumber);
        }
    }
    std::fflush(nullptr);
    return EXCEPTION_EXECUTE_HANDLER;
}

void dump_process_thread_stacks(const char* reason) {
    std::call_once(symbol_engine_once, [] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES);
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    });

    const DWORD process_id = GetCurrentProcessId();
    const DWORD current_thread_id = GetCurrentThreadId();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return;
    }
    std::fprintf(
        stderr,
        "[sote][stall] thread stacks: %s VI=%d display_lists=%d\n",
        reason,
        vi_count.load(std::memory_order_relaxed),
        display_list_count.load(std::memory_order_relaxed));

    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != process_id ||
                entry.th32ThreadID == current_thread_id) {
                continue;
            }
            HANDLE thread = OpenThread(
                THREAD_SUSPEND_RESUME |
                    THREAD_GET_CONTEXT |
                    THREAD_QUERY_INFORMATION,
                FALSE,
                entry.th32ThreadID);
            if (thread == nullptr || SuspendThread(thread) == DWORD(-1)) {
                if (thread != nullptr) CloseHandle(thread);
                continue;
            }

            CONTEXT context{};
            context.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(thread, &context)) {
                STACKFRAME64 frame{};
                frame.AddrPC.Offset = context.Rip;
                frame.AddrPC.Mode = AddrModeFlat;
                frame.AddrStack.Offset = context.Rsp;
                frame.AddrStack.Mode = AddrModeFlat;
                frame.AddrFrame.Offset = context.Rbp;
                frame.AddrFrame.Mode = AddrModeFlat;
                std::fprintf(
                    stderr,
                    "[sote][stall] thread=%lu\n",
                    static_cast<unsigned long>(entry.th32ThreadID));
                for (int depth = 0; depth < 20; ++depth) {
                    if (depth != 0 &&
                        (!StackWalk64(
                             IMAGE_FILE_MACHINE_AMD64,
                             GetCurrentProcess(),
                             thread,
                             &frame,
                             &context,
                             nullptr,
                             SymFunctionTableAccess64,
                             SymGetModuleBase64,
                             nullptr) ||
                         frame.AddrPC.Offset == 0)) {
                        break;
                    }
                    alignas(SYMBOL_INFO) char storage[
                        sizeof(SYMBOL_INFO) + MAX_SYM_NAME] = {};
                    auto* symbol =
                        reinterpret_cast<SYMBOL_INFO*>(storage);
                    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
                    symbol->MaxNameLen = MAX_SYM_NAME;
                    DWORD64 displacement = 0;
                    if (SymFromAddr(
                            GetCurrentProcess(),
                            frame.AddrPC.Offset,
                            &displacement,
                            symbol)) {
                        std::fprintf(
                            stderr,
                            "[sote][stall]   #%d %s+0x%llX\n",
                            depth,
                            symbol->Name,
                            static_cast<unsigned long long>(displacement));
                    } else {
                        std::fprintf(
                            stderr,
                            "[sote][stall]   #%d %p\n",
                            depth,
                            reinterpret_cast<void*>(frame.AddrPC.Offset));
                    }
                }
            }
            ResumeThread(thread);
            CloseHandle(thread);
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    std::fflush(stderr);
}

#else
void dump_process_thread_stacks(const char* reason) {
    // POSIX cannot safely suspend arbitrary threads as the Windows debugger does.
    // Emit the calling diagnostic thread's stack without stopping the game.
    std::fprintf(stderr,"[sote][stall] %s (calling thread only)\n",reason);
    void* frames[64]{};
    const int count=backtrace(frames,64);
    backtrace_symbols_fd(frames,count,fileno(stderr));
}
#endif

void retail_entrypoint(uint8_t* rdram, recomp_context* ctx) {
    constexpr size_t main_offset = 0x1EC0;
    constexpr size_t main_size = 0xEC880;
    const std::filesystem::path image_path =
        portable_layout
            ? runtime_directory / "main.bin"
            : std::filesystem::current_path() / "generated" / "main.bin";
    constexpr gpr main_address = static_cast<gpr>(
        static_cast<int32_t>(0x80001EC0U));
    if (std::filesystem::is_regular_file(image_path)) {
        std::ifstream image(image_path, std::ios::binary);
        std::vector<uint8_t> executable(main_size);
        image.read(
            reinterpret_cast<char*>(executable.data()),
            static_cast<std::streamsize>(executable.size()));
        if (image.gcount() != static_cast<std::streamsize>(main_size)) {
            std::fprintf(
                stderr,
                "[sote] generated/main.bin has the wrong size\n");
            std::_Exit(EXIT_FAILURE);
        }
        for (size_t i = 0; i < executable.size(); ++i) {
            MEM_B(i, main_address) = executable[i];
        }
    } else {
        load_retail_image_from_rom(rdram, ctx);
    }

    ctx->r29 = static_cast<int32_t>(0x80113440U);

    // The retail Ogre loader leaves the entire region between the decompressed
    // image and its bootstrap stack zeroed. Explicitly clear it: the runtime's
    // backing allocation is not required to return zero-filled memory, and
    // SOTE keeps object-registry globals near 0x80112830 in this upper BSS.
    constexpr size_t retail_stack_top = 0x113440;
    const size_t main_end = main_offset + main_size;
    std::memset(rdram + main_end, 0, retail_stack_top - main_end);

    // SOTE's libultra osInitialize scales osClockRate from the 62.5 MHz
    // system clock to the 46.875 MHz CPU counter used by osGetTime. The
    // runtime replacement performs host initialization but intentionally
    // skips the guest implementation and its data write. Leaving the ROM's
    // 62.5 MHz initializer in place makes every osGetTime conversion run at
    // three quarters of real time; in particular, the 48.8 ms audio
    // scheduler fires roughly every 65 ms and repeatedly underruns a 54 ms
    // audio block.
    constexpr gpr os_clock_rate_address = static_cast<gpr>(
        static_cast<int32_t>(0x800E7C70U));
    MEM_W(0, os_clock_rate_address) = 0;
    MEM_W(4, os_clock_rate_address) = 46'875'000;

    // The cartridge bootstrap establishes this stack before decompressing the
    // retail executable. RDRAM is zero-filled by N64ModernRuntime, so loading
    // the recovered image here has the same observable state as the boot
    // decompressor while avoiding direct VI/PI MMIO.
    ctx->r29 = static_cast<int32_t>(0x80113440U);
    load_overlays(
        0x00C00000U,
        static_cast<int32_t>(0x80001EC0U),
        static_cast<uint32_t>(main_size));
    std::printf("[sote] retail executable loaded; entering 0x80017B60\n");
    std::fflush(stdout);
    func_80017B60(rdram, ctx);
}

class HeadlessRenderer final : public ultramodern::renderer::RendererContext {
public:
    HeadlessRenderer() {
        setup_result = ultramodern::renderer::SetupResult::Success;
        chosen_api = ultramodern::renderer::GraphicsApi::Auto;
    }

    bool valid() override { return true; }
    bool update_config(
        const ultramodern::renderer::GraphicsConfig&,
        const ultramodern::renderer::GraphicsConfig&) override {
        return true;
    }
    void enable_instant_present() override {}
    void send_dl(const OSTask* task) override {
        const int count = ++display_list_count;
        if (count <= 8) {
            std::printf(
                "[sote] display list %d: ucode=%08X data=%08X dl=%08X size=%u\n",
                count,
                task->t.ucode,
                task->t.ucode_data,
                task->t.data_ptr,
                task->t.data_size);
            std::fflush(stdout);
        }
    }
    void update_screen() override {}
    void shutdown() override {}
    uint32_t get_display_framerate() const override { return 60; }
    float get_resolution_scale() const override { return 1.0f; }
};

std::unique_ptr<ultramodern::renderer::RendererContext> create_renderer(
    uint8_t* rdram,
    ultramodern::renderer::WindowHandle window_handle,
    bool developer_mode) {
    if (smoke_test) {
        return std::make_unique<HeadlessRenderer>();
    }
    return create_rt64_renderer(
        rdram,
        window_handle,
        developer_mode,
        runtime_directory);
}

#ifdef _WIN32
void toggle_graphics_fullscreen(HWND window) {
    if (window == nullptr) {
        return;
    }
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    if (!graphics_fullscreen) {
        windowed_placement.length = sizeof(windowed_placement);
        if (!GetWindowPlacement(window, &windowed_placement)) {
            return;
        }
        MONITORINFO monitor_info{sizeof(monitor_info)};
        if (!GetMonitorInfoW(
                MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST),
                &monitor_info)) {
            return;
        }
        SetWindowLongPtrW(
            window,
            GWL_STYLE,
            (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        const RECT& monitor = monitor_info.rcMonitor;
        SetWindowPos(
            window,
            HWND_TOP,
            monitor.left,
            monitor.top,
            monitor.right - monitor.left,
            monitor.bottom - monitor.top,
            SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
        graphics_fullscreen = true;
    } else {
        SetWindowLongPtrW(
            window,
            GWL_STYLE,
            (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(window, &windowed_placement);
        SetWindowPos(
            window,
            nullptr,
            0,
            0,
            0,
            0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE |
                SWP_NOZORDER | SWP_NOOWNERZORDER);
        graphics_fullscreen = false;
    }
    sote::graphics_menu::sync_window_mode(graphics_fullscreen);
}

void resize_graphics_window(
    HWND window,
    int client_width,
    int client_height,
    bool center_on_monitor = true) {
    if (window == nullptr || graphics_fullscreen ||
        client_width <= 0 || client_height <= 0) {
        return;
    }
    const DWORD style =
        static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
    const DWORD extended_style =
        static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE));
    RECT bounds{0, 0, client_width, client_height};
    if (!AdjustWindowRectEx(&bounds, style, FALSE, extended_style)) {
        return;
    }
    const int window_width = bounds.right - bounds.left;
    const int window_height = bounds.bottom - bounds.top;
    int x = 0;
    int y = 0;
    UINT position_flags =
        SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER;
    if (center_on_monitor) {
        MONITORINFO monitor_info{sizeof(monitor_info)};
        if (!GetMonitorInfoW(
                MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST),
                &monitor_info)) {
            return;
        }
        const RECT& work = monitor_info.rcWork;
        x = work.left +
            ((work.right - work.left) - window_width) / 2;
        y = work.top +
            ((work.bottom - work.top) - window_height) / 2;
    } else {
        position_flags |= SWP_NOMOVE;
    }
    SetWindowPos(
        window,
        nullptr,
        x,
        y,
        window_width,
        window_height,
        position_flags);
    std::printf(
        "[sote] output resolution applied: %dx%d\n",
        client_width,
        client_height);
    std::fflush(stdout);
}

// The game owns capture only while its own foreground client is playable.
// Offscreen diagnostics never call ClipCursor or change cursor visibility.
bool mouse_captured = false;
void release_game_mouse() {
    if (!mouse_captured) return;
    ClipCursor(nullptr);
    mouse_captured = false;
    SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
    std::printf("[sote][mouse] capture released\n");
    std::fflush(stdout);
}
void update_game_mouse(HWND window) {
    const bool requested = sote::frontend::mouse_capture_requested();
    if (window == nullptr || GetForegroundWindow() != window || IsIconic(window) || !requested) {
        release_game_mouse();
        return;
    }
    RECT bounds{};
    if (!GetClientRect(window, &bounds) || bounds.right <= 0 || bounds.bottom <= 0) {
        release_game_mouse();
        return;
    }
    MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&bounds), 2);
    if (!mouse_captured) {
        // Raw-input registrations are process-wide; libraries may replace one
        // after window creation. Reassert our target when gameplay takes focus.
        RAWINPUTDEVICE mouse{0x01, 0x02, 0, window};
        if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse))) {
            std::fprintf(stderr, "[sote][mouse] registration failed error=%lu\n", GetLastError());
            return;
        }
    }
    if (ClipCursor(&bounds)) {
        if (!mouse_captured) {
            std::printf("[sote][mouse] captured client=%ld,%ld-%ld,%ld\n", bounds.left, bounds.top, bounds.right, bounds.bottom);
            std::fflush(stdout);
        }
        mouse_captured = true;
        SetCursor(nullptr);
    } else {
        static DWORD reported = 0;
        const DWORD error = GetLastError();
        if (error != reported) std::fprintf(stderr, "[sote][mouse] capture failed error=%lu\n", error);
        reported = error;
    }
}

LRESULT CALLBACK window_proc(
    HWND window,
    UINT message,
    WPARAM wparam,
    LPARAM lparam) {
    switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(window, &paint);
            if (display_list_count.load(std::memory_order_relaxed) == 0)
                FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            EndPaint(window, &paint);
            return 0;
        }
        case WM_ERASEBKGND:
            if (display_list_count.load(std::memory_order_relaxed) == 0) {
                RECT client{};
                GetClientRect(window, &client);
                FillRect(reinterpret_cast<HDC>(wparam), &client,
                    static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            }
            // RT64 owns every pixel in the client area. Letting DefWindowProc
            // paint the class brush between swap-chain presents causes visible
            // black flashes, especially on the game's static intro screens.
            return 1;
        case WM_MOUSEWHEEL:
            if (sote::menu_skin::controls_visible()) {
                const int delta = static_cast<short>(HIWORD(wparam));
                sote::menu_skin::scroll_controls(-delta / WHEEL_DELTA * 3);
                return 0;
            }
            break;
        case WM_ACTIVATEAPP:
            if (!wparam) release_game_mouse();
            break;
        case WM_KILLFOCUS:
        case WM_ENTERSIZEMOVE:
            release_game_mouse();
            break;
        case WM_SETCURSOR:
            if (mouse_captured && LOWORD(lparam) == HTCLIENT) {
                SetCursor(nullptr);
                return TRUE;
            }
            break;
        case WM_INPUT: {
            if (!mouse_captured) break;
            RAWINPUT input{};
            UINT bytes = sizeof(input);
            const UINT received = GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam),
                    RID_INPUT, &input, &bytes, sizeof(RAWINPUTHEADER));
            if (received != UINT(-1) && received >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) &&
                    input.header.dwType == RIM_TYPEMOUSE &&
                    !(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                sote::frontend::add_mouse_delta(
                    input.data.mouse.lLastX, input.data.mouse.lLastY);
                static ULONGLONG next_report = 0;
                if (GetTickCount64() >= next_report) {
                    std::printf("[sote][mouse] relative dx=%ld dy=%ld\n", input.data.mouse.lLastX, input.data.mouse.lLastY);
                    std::fflush(stdout);
                    next_report = GetTickCount64() + 5000;
                }
            }
            break;
        }
        case WM_KEYDOWN:
            // Key navigation is sampled once by the binding editor, not also
            // handled here. In particular PgUp/Down must not move twice.
            if (sote::control_bindings::capturing() && wparam == VK_F11) return 0;
            if (wparam == VK_F11) {
                toggle_graphics_fullscreen(window);
                return 0;
            }
            break;
        case WM_SYSKEYDOWN:
            if (sote::control_bindings::capturing()) return 0;
            if (wparam == VK_RETURN &&
                (lparam & (1LL << 29)) != 0) {
                toggle_graphics_fullscreen(window);
                return 0;
            }
            break;
        case WM_CLOSE:
            std::fprintf(stderr, "[sote] window close requested at vi=%d\n", vi_count.load());
            release_game_mouse();
            ultramodern::quit();
            return 0;
        case WM_DESTROY:
            release_game_mouse();
            if (window == graphics_window) {
                graphics_window = nullptr;
            }
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

ultramodern::renderer::WindowHandle create_window(void*) {
    if (smoke_test) {
        HWND window = CreateWindowExW(
            0,
            L"STATIC",
            L"Shadows of the Empire Recompiled (headless)",
            0,
            0,
            0,
            1,
            1,
            HWND_MESSAGE,
            nullptr,
            GetModuleHandleW(nullptr),
            nullptr);
        return {window, GetCurrentThreadId()};
    }

    constexpr wchar_t class_name[] = L"SOTERecompWindow";
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    window_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    window_class.lpszClassName = class_name;
    if (RegisterClassExW(&window_class) == 0 &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return {};
    }

    const bool diagnostic_offscreen =
        std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") != nullptr;
    // Start at a true 16:9 client size. RT64's WindowIntegerScale mode then
    // renders this at 1280x720 internally, and resizing/maximizing selects the
    // next suitable N64 integer scale automatically.
    RECT bounds{0, 0, 1280, 720};
    AdjustWindowRect(&bounds, WS_OVERLAPPEDWINDOW, FALSE);
    HWND window = CreateWindowExW(
        diagnostic_offscreen ? WS_EX_NOACTIVATE : 0,
        class_name,
        L"Shadows of the Empire Recompiled",
        WS_OVERLAPPEDWINDOW,
        diagnostic_offscreen ? -30000 : CW_USEDEFAULT,
        diagnostic_offscreen ? -30000 : CW_USEDEFAULT,
        bounds.right - bounds.left,
        bounds.bottom - bounds.top,
        nullptr,
        nullptr,
        instance,
        nullptr);
    if (window != nullptr) {
        graphics_window = window;
        RAWINPUTDEVICE mouse{};
        mouse.usUsagePage = 0x01;
        mouse.usUsage = 0x02;
        mouse.hwndTarget = window;
        if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse))) {
            std::fprintf(stderr,
                "[sote] raw mouse input unavailable (Windows error %lu)\n",
                GetLastError());
        }
        MONITORINFO monitor_info{sizeof(monitor_info)};
        if (GetMonitorInfoW(
                MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST),
                &monitor_info)) {
            sote::graphics_menu::sync_display_resolution(
                monitor_info.rcMonitor.right -
                    monitor_info.rcMonitor.left,
                monitor_info.rcMonitor.bottom -
                    monitor_info.rcMonitor.top);
        }
        ShowWindow(
            window,
            diagnostic_offscreen ? SW_SHOWNOACTIVATE : SW_SHOW);
        UpdateWindow(window);
    }
    return {window, GetCurrentThreadId()};
}

#else
void toggle_graphics_fullscreen(SDL_Window* window) {
    if (!window) return;
    const bool next = !graphics_fullscreen;
    if (SDL_SetWindowFullscreen(window,next ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0)==0)
        graphics_fullscreen=next;
    else std::fprintf(stderr,"[sote] fullscreen failed: %s\n",SDL_GetError());
}
void resize_graphics_window(SDL_Window* window,int width,int height,bool = true) {
    if (window && width>0 && height>0) SDL_SetWindowSize(window,width,height);
}
void update_game_mouse(SDL_Window* window) {
    const bool requested=window &&
        (SDL_GetWindowFlags(window)&SDL_WINDOW_INPUT_FOCUS) &&
        sote::frontend::mouse_capture_requested();
    const bool active=SDL_GetRelativeMouseMode()==SDL_TRUE;
    if(active!=requested && SDL_SetRelativeMouseMode(requested?SDL_TRUE:SDL_FALSE)!=0)
        std::fprintf(stderr,"[sote] mouse capture failed: %s\n",SDL_GetError());
}
ultramodern::renderer::WindowHandle create_window(void*) {
    if(smoke_test) return nullptr;
    SDL_SetMainReady();
    if(SDL_InitSubSystem(SDL_INIT_VIDEO)!=0) {
        std::fprintf(stderr,"[sote] SDL video failed: %s\n",SDL_GetError());
        return nullptr;
    }
    const bool offscreen=std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN")!=nullptr;
    graphics_window=SDL_CreateWindow("Shadows of the Empire Recompiled",
        SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED,1280,720,
        SDL_WINDOW_VULKAN|SDL_WINDOW_RESIZABLE|(offscreen?SDL_WINDOW_HIDDEN:SDL_WINDOW_SHOWN));
    if(!graphics_window) {
        std::fprintf(stderr,"[sote] SDL window failed: %s\n",SDL_GetError());
        return nullptr;
    }
    SDL_DisplayMode display{};
    if(SDL_GetCurrentDisplayMode(SDL_GetWindowDisplayIndex(graphics_window),&display)==0)
        sote::graphics_menu::sync_display_resolution(display.w,display.h);
    return graphics_window;
}
#endif

void log_diagnostic_progress() {
    // Runs independently of the VI, menu, renderer and window message pump.
    static uint64_t next_diagnostic = 0;
    static int last_vi = -1;
    const auto now = sote::host::clock_ms();
    if (now >= next_diagnostic) {
        using namespace sote::diagnostics;
        const int vi = vi_count.load();
        std::fprintf(stderr, "[sote][progress] ms=%llu vi=%d delta=%d game=%llu dl=%d input=%llu/%d capture=%llu/%d present=%llu/%d vi_phase=%d frame_phase=%d\n",
            static_cast<unsigned long long>(now), vi, last_vi < 0 ? 0 : vi-last_vi,
            static_cast<unsigned long long>(game_frame_count.load()), display_list_count.load(),
            inputs.load(),input_phase.load(),captures.load(),capture_phase.load(),
            presents.load(),present_phase.load(),vi_phase.load(),frame_phase.load());
        std::fflush(stderr);
        if (frontend_smoke_test && ultramodern::is_quitting() && last_vi == vi &&
            !stall_stack_dumped.exchange(true))
            dump_process_thread_stacks("waiting for shutdown");
        last_vi=vi; next_diagnostic=now+2000;
    }
}

void update_gfx(void*) {
    if (sote::graphics_menu::take_exit_request()) {
        ultramodern::quit();
        return;
    }
    if (smoke_test) {
        return;
    }
    // Process-local close event for shutdown regression tests.
    static const char* close_setting = std::getenv("SOTE_DIAGNOSTIC_WINDOW_CLOSE_VI");
    static const int close_vi = frontend_smoke_test && close_setting && std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN")
        ? std::atoi(close_setting) : -1;
    if (close_vi >= 0 && vi_count.load() >= close_vi && !ultramodern::is_quitting()) {
#ifdef _WIN32
        window_proc(graphics_window, WM_CLOSE, 0, 0);
#else
        SDL_Event close{};
        close.type = SDL_WINDOWEVENT;
        close.window.event = SDL_WINDOWEVENT_CLOSE;
        SDL_PushEvent(&close);
#endif
    }
    sote::graphics_menu::Settings requested_window{};
    if (sote::graphics_menu::take_window_request(requested_window)) {
        // This callback owns the Win32 message pump, so size and style changes
        // requested by the emulated menu are applied on the correct thread.
        const bool diagnostic_offscreen =
            std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") != nullptr;
        if (diagnostic_offscreen) {
            // Keep capture windows offscreen, but exercise the real client
            // resize path so output-resolution proofs are meaningful.
            if (!requested_window.borderless) {
                resize_graphics_window(
                    graphics_window,
                    requested_window.output_width,
                    requested_window.output_height,
                    false);
            }
        } else if (requested_window.borderless) {
            if (!graphics_fullscreen) {
                resize_graphics_window(
                    graphics_window,
                    requested_window.output_width,
                    requested_window.output_height);
                toggle_graphics_fullscreen(graphics_window);
            }
        } else {
            if (graphics_fullscreen) {
                toggle_graphics_fullscreen(graphics_window);
            }
            resize_graphics_window(
                graphics_window,
                requested_window.output_width,
                requested_window.output_height);
        }
    }
    update_game_mouse(graphics_window);
#ifdef _WIN32
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
#else
    SDL_Event event{};
    while(SDL_PollEvent(&event)) {
        if(event.type==SDL_QUIT || (event.type==SDL_WINDOWEVENT && event.window.event==SDL_WINDOWEVENT_CLOSE)) {
            SDL_SetRelativeMouseMode(SDL_FALSE);
            ultramodern::quit();
        } else if(event.type==SDL_WINDOWEVENT && event.window.event==SDL_WINDOWEVENT_FOCUS_LOST) {
            SDL_SetRelativeMouseMode(SDL_FALSE);
        } else if(event.type==SDL_MOUSEMOTION && SDL_GetRelativeMouseMode()) {
            sote::frontend::add_mouse_delta(event.motion.xrel,event.motion.yrel);
        } else if(event.type==SDL_KEYDOWN && !event.key.repeat && !sote::control_bindings::capturing() &&
            (event.key.keysym.sym==SDLK_F11 || (event.key.keysym.sym==SDLK_RETURN && (event.key.keysym.mod&KMOD_ALT)))) {
            toggle_graphics_fullscreen(graphics_window);
        }
    }
#endif
    update_game_mouse(graphics_window);
}

RspUcodeFunc* get_rsp_microcode(const OSTask* task) {
    if (task->t.type == M_AUDTASK) {
        static bool reported = false;
        if (!reported) {
            std::printf(
                "[sote] audio ucode observed: text=%08X/%u data=%08X/%u\n",
                task->t.ucode,
                task->t.ucode_size,
                task->t.ucode_data,
                task->t.ucode_data_size);
            std::fflush(stdout);
            reported = true;
        }
        return run_sote_audio_rsp;
    }
    std::fprintf(stderr, "[sote] unsupported RSP task type %u\n", task->t.type);
    return nullptr;
}

void message_box(const char* message) {
    std::fprintf(stderr, "[sote] runtime error: %s\n", message);
}

void on_init(uint8_t* rdram, recomp_context*) {
    game_rdram = rdram;
    std::printf("[sote] runtime initialized; entering 0x80000400\n");
    std::fflush(stdout);
}

void on_thread_create(uint8_t*, recomp_context*) {
    const int count = ++thread_count;
    std::printf("[sote] game thread %d created\n", count);
    std::fflush(stdout);
}

void on_vi() {
    sote::diagnostics::Phase phase(sote::diagnostics::vi_phase);
    const int count = ++vi_count;
    game_frame_cv.notify_all();
    log_bike_telemetry(count);
    // Resume the native train script at a captured late state, then place
    // Dash at its physical trigger without replaying the level. Diagnostic
    // only: the source is an 8 MiB RDRAM image from this same build/ROM.
    if (const char* load = std::getenv("SOTE_DIAGNOSTIC_LOAD_RDRAM");
        load != nullptr && game_rdram != nullptr) {
        const int load_vi = std::atoi(load);
        const char* separator = std::strchr(load, ':');
        if (count == load_vi && separator != nullptr && separator[1] != '\0') {
            constexpr size_t rdram_bytes = 0x800000U;
            std::vector<uint8_t> bytes(rdram_bytes);
            FILE* file = std::fopen(separator + 1, "rb");
            const size_t read = file != nullptr
                ? std::fread(bytes.data(), 1, bytes.size(), file) : 0;
            if (file != nullptr) std::fclose(file);
            if (read != bytes.size()) {
                std::fprintf(stderr,
                    "[sote][diagnostic] cannot load complete RDRAM snapshot\n");
                std::_Exit(EXIT_FAILURE);
            }
            std::memcpy(game_rdram, bytes.data(), bytes.size());
            std::printf("[sote][diagnostic] loaded RDRAM snapshot at VI=%d "
                "event=%d\n", count,
                static_cast<int16_t>(read_guest_half(
                    game_rdram, 0x8013CE0EU)));
            std::fflush(stdout);
        }
    }
    // Keep a direct trigger probe alive while the train script reaches its
    // active phase. No movement or story event is injected by this aid.
    if (count == 1200 && game_rdram != nullptr &&
        std::getenv("SOTE_DIAGNOSTIC_TRIGGER_LIVES") != nullptr &&
        read_guest_half(game_rdram, 0x8013CE0EU) == 8U) {
        write_guest_word(game_rdram, 0x800E0EB0U, 99U);
        std::printf("[sote][diagnostic] event-8 trigger probe lives=99\n");
        std::fflush(stdout);
    }
    // Within one run: snapshot every float at viA, compare at viB, and
    // report those that moved. Held input starts between the two, so a
    // speed-like value shows up as a large sustained change without the
    // cross-run nondeterminism that makes whole-RDRAM diffing useless.
    // SOTE_SCAN_FLOAT="<viA>:<viB>"
    // Three-phase float scan: idle, then accelerating, then coasting after
    // release. A speed value is one that rises while accelerating and falls
    // once released, which almost nothing else in RDRAM does.
    // SOTE_SCAN_FLOAT="<idleVI>:<acceleratingVI>:<releasedVI>"
    if (const char* scan = std::getenv("SOTE_SCAN_FLOAT")) {
        static std::vector<float> idle;
        static std::vector<float> accelerating;
        static int vi1 = -1, vi2 = -1, vi3 = -1;
        if (vi1 < 0) {
            vi1 = std::atoi(scan);
            const char* c1 = std::strchr(scan, ':');
            vi2 = c1 != nullptr ? std::atoi(c1 + 1) : -1;
            const char* c2 = c1 != nullptr ? std::strchr(c1 + 1, ':')
                                           : nullptr;
            vi3 = c2 != nullptr ? std::atoi(c2 + 1) : -1;
        }
        constexpr uint32_t scan_bytes = 0x800000U;
        auto capture = [&](std::vector<float>& into) {
            into.resize(scan_bytes / 4);
            for (uint32_t off = 0; off < scan_bytes; off += 4) {
                into[off / 4] =
                    read_guest_float(game_rdram, 0x80000000U + off);
            }
        };
        if (game_rdram != nullptr && count == vi1) {
            capture(idle);
            std::printf("[sote][fscan] idle snapshot VI=%d\n", count);
            std::fflush(stdout);
        } else if (game_rdram != nullptr && count == vi2) {
            capture(accelerating);
            std::printf("[sote][fscan] accel snapshot VI=%d\n", count);
            std::fflush(stdout);
        } else if (game_rdram != nullptr && count == vi3 &&
                   !idle.empty() && !accelerating.empty()) {
            int reported = 0;
            for (uint32_t off = 0; off < scan_bytes; off += 4) {
                const float a = idle[off / 4];
                const float b = accelerating[off / 4];
                const float c =
                    read_guest_float(game_rdram, 0x80000000U + off);
                if (!std::isfinite(a) || !std::isfinite(b) ||
                    !std::isfinite(c)) {
                    continue;
                }
                if (std::fabs(b) > 5000.0f) continue;
                // Rose while accelerating, then fell after release.
                const float rise = b - a;
                const float fall = b - c;
                if (rise < 0.25f || fall < 0.25f) continue;
                if (reported++ >= 60) break;
                std::printf(
                    "[sote][fscan] 0x%08X idle=%.3f accel=%.3f freed=%.3f\n",
                    0x80000000U + off, a, b, c);
            }
            std::printf("[sote][fscan] %d speed-shaped candidates\n",
                        reported);
            std::fflush(stdout);
        }
    }
    // Write all of RDRAM to a file at one VI. Two runs that differ only in
    // held input can then be diffed offline to locate the variables that
    // input actually drives. SOTE_DUMP_RDRAM="<vi>:<path>"
    if (const char* dump = std::getenv("SOTE_DUMP_RDRAM")) {
        const char* colon = std::strchr(dump, ':');
        if (colon != nullptr && game_rdram != nullptr &&
            count == std::atoi(dump)) {
            std::FILE* file = std::fopen(colon + 1, "wb");
            if (file != nullptr) {
                std::fwrite(game_rdram, 1, 0x800000U, file);
                std::fclose(file);
                std::printf(
                    "[sote][dump] wrote RDRAM at VI=%d to %s\n",
                    count, colon + 1);
                std::fflush(stdout);
            }
        }
    }
    // Periodic RDRAM snapshots tagged with the current event, for offline
    // texture searches. SOTE_DUMP_RDRAM_EVERY="<startVI>:<periodVIs>:<dir>"
    if (const char* every = std::getenv("SOTE_DUMP_RDRAM_EVERY");
        every != nullptr && game_rdram != nullptr) {
        static int start = -1, period = 0;
        static std::string directory;
        if (start < 0) {
            start = std::atoi(every);
            const char* c1 = std::strchr(every, ':');
            const char* c2 = c1 != nullptr ? std::strchr(c1 + 1, ':') : nullptr;
            period = c1 != nullptr ? std::atoi(c1 + 1) : 0;
            directory = c2 != nullptr ? std::string(c2 + 1) : std::string(".");
            if (period < 1) period = 600;
        }
        if (count >= start && (count - start) % period == 0) {
            const int event = static_cast<int16_t>(
                read_guest_half(game_rdram, 0x8013CE0EU));
            char name[64];
            std::snprintf(name, sizeof(name), "/rdram_%07d_ev%02d.bin",
                          count, event);
            if (std::FILE* file = std::fopen((directory + name).c_str(), "wb")) {
                std::fwrite(game_rdram, 1, 0x800000U, file);
                std::fclose(file);
            }
        }
    }
    // Snapshot RDRAM at one VI and report every halfword that changed by a
    // small amount by another VI. Used to locate menu selection variables
    // whose owning function cannot be identified statically.
    // SOTE_SCAN_SELECTION="<snapshotVI>:<compareVI>"
    if (const char* scan = std::getenv("SOTE_SCAN_SELECTION")) {
        static std::vector<uint16_t> snapshot;
        static int snapshot_vi = -1;
        static int compare_vi = -1;
        if (snapshot_vi < 0) {
            snapshot_vi = std::atoi(scan);
            const char* colon = std::strchr(scan, ':');
            compare_vi = colon != nullptr ? std::atoi(colon + 1) : -1;
        }
        constexpr uint32_t scan_bytes = 0x800000U;
        if (game_rdram != nullptr && count == snapshot_vi) {
            snapshot.resize(scan_bytes / 2);
            for (uint32_t offset = 0; offset < scan_bytes; offset += 2) {
                snapshot[offset / 2] =
                    read_guest_half(game_rdram, 0x80000000U + offset);
            }
            std::printf("[sote][scan] snapshot at VI=%d\n", count);
            std::fflush(stdout);
        } else if (game_rdram != nullptr && count == compare_vi &&
                   !snapshot.empty()) {
            int reported = 0;
            for (uint32_t offset = 0; offset < scan_bytes && reported < 200;
                 offset += 2) {
                const int16_t before =
                    static_cast<int16_t>(snapshot[offset / 2]);
                const int16_t after = static_cast<int16_t>(
                    read_guest_half(game_rdram, 0x80000000U + offset));
                if (before == after) {
                    continue;
                }
                if (before < -1 || before > 15 || after < -1 || after > 15) {
                    continue;
                }
                ++reported;
                std::printf(
                    "[sote][scan] 0x%08X %d -> %d\n",
                    0x80000000U + offset, before, after);
            }
            std::printf("[sote][scan] %d candidates at VI=%d\n",
                        reported, count);
            std::fflush(stdout);
        }
    }
    // Profile-screen selection state, from func_8003B480: 0x800DD750 holds
    // -1 for save rows, 0/1/2 for Options/Rename/Clear and 3 for clear
    // confirmation; 0x800DD754 enables difficulty adjustment.
    if (std::getenv("SOTE_TRACE_PROFILE") != nullptr &&
        game_rdram != nullptr && count % 15 == 0) {
        // Per-entry focus flags, stride 4, located by RDRAM diffing across
        // single D-pad presses: 0x800D08E2 is the first player slot.
        // Entries past the four slots should cover Options/Rename/Clear.
        constexpr uint32_t focus_flags = 0x800D08E2U;
        constexpr int flag_count = 8;
        static int last[flag_count] = {-999};
        int now[flag_count];
        bool changed = false;
        for (int i = 0; i < flag_count; ++i) {
            now[i] = static_cast<int16_t>(read_guest_half(
                game_rdram, focus_flags + static_cast<uint32_t>(i * 4)));
            if (now[i] != last[i]) {
                changed = true;
            }
        }
        if (changed) {
            for (int i = 0; i < flag_count; ++i) {
                last[i] = now[i];
            }
            std::printf(
                "[sote][profile] VI=%d flags=[%d %d %d %d %d %d %d %d] "
                "buttons=%04X\n",
                count, now[0], now[1], now[2], now[3], now[4], now[5],
                now[6], now[7],
                current_scripted_buttons.load(std::memory_order_relaxed));
            std::fflush(stdout);
        }
    }
    // The game copies the controller pad into its own input struct at
    // 0x80113098: stick_x and stick_y as signed halfwords at +0x00/+0x02,
    // buttons at +0x14 (func_800130B4). Logging it here shows what the
    // guest actually has to work with, independent of which controller
    // ends up consuming it.
    if (std::getenv("SOTE_TRACE_GUEST_INPUT") != nullptr &&
        game_rdram != nullptr && count % 15 == 0) {
        constexpr uint32_t guest_input_struct = 0x80113098U;
        std::printf(
            "[sote][guest-input] VI=%d host_stick=%d,%d "
            "guest_stick=%d,%d guest_buttons=%04X\n",
            count,
            static_cast<int>(
                current_scripted_stick_x.load(std::memory_order_relaxed)),
            static_cast<int>(
                current_scripted_stick_y.load(std::memory_order_relaxed)),
            static_cast<int>(static_cast<int16_t>(
                read_guest_half(game_rdram, guest_input_struct))),
            static_cast<int>(static_cast<int16_t>(
                read_guest_half(game_rdram, guest_input_struct + 2U))),
            static_cast<uint32_t>(
                read_guest_word(game_rdram, guest_input_struct + 0x14U)));
        std::fflush(stdout);
    }
    log_general_failure_telemetry(count);
    trace_gall_boss_objects(game_rdram, count);
    trace_palace_boss_object(game_rdram, count);
    inject_gall_boss_cue_for_test(game_rdram, count);
    inject_palace_boss_cue_for_test(game_rdram, count);
    // Audit only: reproduce native HUD selections, without claiming the
    // corresponding battle completion or projectile collision occurred.
    if (const char* radio = std::getenv("SOTE_DIAGNOSTIC_HOTH_RADIO");
        radio != nullptr &&
        std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") != nullptr &&
        game_rdram != nullptr &&
        read_guest_half(game_rdram, 0x8013CE0EU) == 3) {
        const bool stages = std::strcmp(radio, "stages") == 0;
        const int start = (stages || std::strcmp(radio, "cable-loss") == 0 ||
            std::strcmp(radio, "fire-cable") == 0) ? 1500 : 1200;
        const int step = stages ? 600 : 300;
        if (count >= start && count <= start + 2 * step &&
            (count - start) % step == 0) {
            constexpr uint32_t warnings[] = {7, 38, 39};
            const int index = (count - start) / step;
            const uint32_t id = std::strcmp(radio, "boundary") == 0 ? 18 :
                (std::strcmp(radio, "cable-loss") == 0 ? 14 :
                (std::strcmp(radio, "fire-cable") == 0 ? 15 :
                (stages ? 10 + index : warnings[index])));
            if (std::strcmp(radio, "cable-loss") == 0) {
                write_guest_word(game_rdram, 0x800E1894U, 14);
                write_guest_word(game_rdram, 0x800E1890U, 0x40000000U);
            } else {
                write_guest_word(game_rdram, 0x800E185CU, id);
                write_guest_word(game_rdram, 0x800E1858U,
                    stages ? 0x41000000U : 0x40000000U);
            }
            std::printf("[sote][voice] diagnostic Hoth radio id=%u VI=%d\n", id, count);
            std::fflush(stdout);
        }
    }
    // The xJet collision branch at 0x8007AB98 sets this exact 10-second
    // status timer. Reproduce only its presentation state in an offscreen
    // process-local run so the visible text/voice pairing can be inspected.
    if (const char* probe = std::getenv("SOTE_DIAGNOSTIC_JETPACK_STATUS_VI");
        probe != nullptr &&
        std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") != nullptr &&
        game_rdram != nullptr && count == std::atoi(probe) &&
        read_guest_half(game_rdram, 0x8013CE0EU) == 25) {
        write_guest_word(game_rdram, 0x800E0E34U, 0x41200000U);
        std::printf("[sote][voice] diagnostic xJet status timer set VI=%d\n",
            count);
        std::fflush(stdout);
    }
    // Diagnostic only: this countdown also suppresses player input. Zeroing it
    // exposes combat early, so it must never be used for the PC movie handoff.
    if (const char* probe = std::getenv("SOTE_DIAGNOSTIC_ORD_BOSS_TIMER_ZERO_VI");
        probe != nullptr && game_rdram != nullptr && count == std::atoi(probe) &&
        read_guest_half(game_rdram, 0x8013CE0EU) == 10) {
        const float before = read_guest_float(game_rdram, 0x800DEB78U);
        write_guest_word(game_rdram, 0x800DEB78U, 0);
        std::printf("[sote][san] diagnostic Ord event-10 timer %.3f -> 0 at VI=%d\n",
            before, count);
        std::fflush(stdout);
    }
    if (const char* probe = std::getenv("SOTE_DIAGNOSTIC_ORD_BOSS_WORD_POKE");
        probe != nullptr && game_rdram != nullptr) {
        int poke_vi = 0;
        unsigned int address = 0;
        unsigned int value = 0;
        if (std::sscanf(probe, "%d:%x:%x", &poke_vi, &address, &value) == 3 &&
            count == poke_vi && address >= 0x80000000U &&
            address <= 0x807FFFFCU && (address & 3U) == 0 &&
            read_guest_half(game_rdram, 0x8013CE0EU) == 10) {
            const uint32_t before = read_guest_word(game_rdram, address);
            write_guest_word(game_rdram, address, value);
            std::printf("[sote][san] diagnostic Ord event-10 word 0x%08X: "
                        "0x%08X -> 0x%08X at VI=%d\n",
                        address, before, value, count);
            std::fflush(stdout);
        }
    }
    update_san_movie_triggers(game_rdram);
    if (san_game_over_movie_token != 0 &&
        sote::san_movies::playback_token() == san_game_over_movie_token)
        sote::san_movies::set_hold_last_frame(true);
    (void)sote::san_movies::latest_frame();
    uint64_t movie_token = sote::san_movies::playback_token();
    if (movie_token != 0 &&
        sote::frontend::movie_skip_pressed(movie_token, count)) {
        if (san_ending_sequence_pending && game_rdram != nullptr &&
            read_guest_half(game_rdram, 0x8013CE0EU) == 31U &&
            sote::san_movies::play_movie("L11WIN.SAN") &&
            sote::san_movies::finish_playback()) {
            // The final frame is black. Keep it over the native memorial and
            // survival scenes while their ordinary A-advance reaches credits.
            movie_token = sote::san_movies::playback_token();
            std::printf("[sote][san] ending films skipped to credits handoff\n");
            std::fflush(stdout);
        } else if (movie_token == san_game_over_movie_token &&
            sote::san_movies::finish_playback()) {
            std::printf("[sote][san] game-over film skipped to title handoff\n");
            std::fflush(stdout);
        } else {
            std::printf("[sote][san] cutscene skipped\n");
            std::fflush(stdout);
            sote::san_movies::stop_playback();
            san_ending_sequence_pending = false;
            movie_token = 0;
        }
    }
    sote::frontend::set_movie_playback(movie_token);
    bool game_over_advance = false;
    if (san_game_over_movie_token != 0 &&
        movie_token == san_game_over_movie_token && game_rdram != nullptr) {
        if (san_game_over_handoff_start_vi < 0 &&
            sote::san_movies::playback_remaining_seconds() <= 0.0) {
            san_game_over_handoff_start_vi = count;
            san_game_over_handoff_active.store(true, std::memory_order_relaxed);
            std::printf("[sote][san] game-over native title advance begins at VI=%d\n",
                count);
            std::fflush(stdout);
        }
        if (san_game_over_handoff_start_vi >= 0) {
            const int elapsed = count - san_game_over_handoff_start_vi;
            const int16_t event = static_cast<int16_t>(
                read_guest_half(game_rdram, 0x8013CE0EU));
            if (event == 2 || elapsed >= 180) {
                sote::san_movies::stop_playback();
                sote::frontend::set_movie_playback(0);
                movie_token = 0;
                san_game_over_movie_token = 0;
                san_game_over_handoff_start_vi = -1;
                san_game_over_handoff_active.store(false,
                    std::memory_order_relaxed);
                if (event == 2) san_last_movie_event = 2;
                std::printf("[sote][san] game-over title handoff event=%d VI=%d\n",
                    event, count);
                std::fflush(stdout);
            } else {
                game_over_advance = elapsed % 2 == 0;
            }
        }
    } else if (san_game_over_movie_token != 0 && movie_token == 0) {
        san_game_over_movie_token = 0;
        san_game_over_handoff_start_vi = -1;
        san_game_over_handoff_active.store(false, std::memory_order_relaxed);
    }
    bool ending_advance = false;
    if (san_ending_sequence_pending && movie_token != 0 &&
        movie_token != san_ending_first_token && game_rdram != nullptr &&
        static_cast<int16_t>(read_guest_half(game_rdram, 0x8013CE0EU)) == 31) {
        sote::san_movies::set_hold_last_frame(true);
        if (san_ending_advance_start_vi < 0 &&
            sote::san_movies::playback_remaining_seconds() <= 0.0) {
            san_ending_advance_start_vi = count;
            san_ending_handoff_active.store(true, std::memory_order_relaxed);
            std::printf("[sote][san] ending native story advance begins at VI=%d\n", count);
            std::fflush(stdout);
        }
        if (san_ending_advance_start_vi >= 0) {
            const int elapsed = count - san_ending_advance_start_vi;
            if (elapsed < 120) {
                ending_advance = elapsed % 2 == 0;
            } else {
                sote::san_movies::stop_playback();
                sote::frontend::set_movie_playback(0);
                movie_token = 0;
                san_ending_handoff_active.store(false,
                    std::memory_order_relaxed);
                std::printf("[sote][san] ending credits handoff at VI=%d\n", count);
                std::fflush(stdout);
            }
        }
    }
    if (san_ending_sequence_pending && movie_token == 0) {
        san_ending_sequence_pending = false;
        san_ending_handoff_active.store(false, std::memory_order_relaxed);
    }
    sote::frontend::set_movie_guest_advance(ending_advance);
    sote::frontend::set_movie_guest_start(game_over_advance);
    if (movie_token != 0) {
        const auto audio = sote::san_movies::next_audio();
        sote::frontend::queue_movie_audio(audio.data(), audio.size());
    }
    const int current_display_lists =
        display_list_count.load(std::memory_order_relaxed);
    if (current_display_lists != last_observed_display_lists) {
        last_observed_display_lists = current_display_lists;
        last_display_activity_vi = count;
    } else if (std::getenv("SOTE_TRACE_STALLS") != nullptr &&
               count - last_display_activity_vi >= 120 &&
               !stall_stack_dumped.exchange(
                   true, std::memory_order_relaxed)) {
        dump_process_thread_stacks(
            "no display-list submission for 120 VIs");
    }
    if (count == 700 && game_rdram != nullptr &&
        std::getenv("SOTE_DIAGNOSTIC_UNLOCK_LEVELS") != nullptr) {
        uint8_t* rdram = game_rdram;
        constexpr gpr profile_table = static_cast<gpr>(
            static_cast<int32_t>(0x8018BBF8U));
        constexpr gpr profile_size = 0x7A;
        constexpr gpr current_level_offset = 0x8;
        constexpr gpr completion_offset = 0x60;
        constexpr int level_count = 10;
        for (int profile = 0; profile < 4; ++profile) {
            const gpr profile_address =
                profile_table + profile * profile_size;
            // Every isolated smoke run starts its Change Level cursor at the
            // first entry. This makes N scripted Down presses select level N
            // regardless of the last level stored in the portable save.
            write_guest_byte(
                rdram,
                static_cast<uint32_t>(
                    profile_address + current_level_offset),
                0);
            for (int level = 0; level < level_count; ++level) {
                MEM_H(
                    completion_offset + level * sizeof(uint16_t),
                    profile_address) = 1;
            }
        }
        std::printf("[sote] diagnostic level selection unlocked\n");
        std::fflush(stdout);
    }
    // Jump straight to an event record (level section or story sequence).
    // The main loop (func_80017CC8) switches events when the byte at
    // 0x800D2558 is 2, loading the halfword event at 0x800D255C. Used to
    // reach sections the scripted smoke routes cannot play to.
    // SOTE_DIAGNOSTIC_EVENT_JUMPS="<vi>:<event>[,<vi>:<event>...]"
    if (const char* jumps = std::getenv("SOTE_DIAGNOSTIC_EVENT_JUMPS");
        jumps != nullptr && game_rdram != nullptr) {
        for (const char* entry = jumps; entry != nullptr && *entry != '\0';) {
            const char* colon = std::strchr(entry, ':');
            if (colon == nullptr) {
                break;
            }
            if (std::atoi(entry) == count) {
                const int event = std::atoi(colon + 1);
                write_guest_half(
                    game_rdram, 0x800D255CU, static_cast<uint16_t>(event));
                write_guest_byte(game_rdram, 0x800D2558U, 2);
                std::printf(
                    "[sote] diagnostic event jump to %d at VI=%d\n",
                    event, count);
                std::fflush(stdout);
            }
            const char* comma = std::strchr(colon, ',');
            entry = comma != nullptr ? comma + 1 : nullptr;
        }
    }
    if (std::getenv("SOTE_TRACE_FINAL_EVENT") != nullptr &&
        game_rdram != nullptr && count % 60 == 0) {
        std::printf("[sote][final-event] VI=%d event=%d result=%d transition=%u destination=%d\n",
            count,
            static_cast<int16_t>(read_guest_half(game_rdram, 0x8013CE0EU)),
            static_cast<int32_t>(read_guest_word(game_rdram, 0x800DD2B0U)),
            read_guest_byte(game_rdram, 0x800D2558U),
            static_cast<int16_t>(read_guest_half(game_rdram, 0x800D255CU)));
        std::fflush(stdout);
    }
    if (std::getenv("SOTE_TRACE_MENU_NAVIGATION") && game_rdram && count % 10 == 0) {
        const auto menu = sote::menu_skin::latest();
        const auto editor = sote::control_bindings::editor_view();
        const int mode_override = static_cast<int16_t>(read_guest_half(game_rdram, 0x800DD744));
        const uint32_t profile = 0x8018BBF8U + read_guest_byte(game_rdram, 0x8018BBFD) * 0x7AU;
        std::printf("[sote][navigation] vi=%d frame=%llu event=%d mode=%d save=%d action=%d difficulty=%d name=%u pause=%u quit=%u options=%u focus=%d screen=%s adjusting=%d title=%d editing=%d phase=%d group=%d row=%d column=%d level=%u profile_difficulty=%u occupied=%d packed=%08X native_focus=%d cached=%s paused=%u pause_lock=%u header=%s\n",
            count, static_cast<unsigned long long>(game_frame_count.load()), read_guest_half(game_rdram, 0x8013CE0E),
            mode_override >= 0 ? mode_override : static_cast<int16_t>(read_guest_half(game_rdram, 0x800DD748)),
            read_guest_byte(game_rdram, 0x8018BBFD),
            static_cast<int16_t>(read_guest_half(game_rdram, 0x800DD750)),
            read_guest_half(game_rdram, 0x800DD754), read_guest_word(game_rdram, 0x800DD758),
            read_guest_word(game_rdram, 0x800D0948), read_guest_word(game_rdram, 0x800D094C), read_guest_word(game_rdram, 0x800DD5E4),
            menu ? menu->focused_setting : -1, menu ? sote::menu_skin::screen_name(menu->screen) : "native",
            menu && menu->adjusting, menu && menu->title_options,
            editor.editing, int(editor.phase), editor.group, editor.row, editor.column,
            read_guest_word(game_rdram, 0x800DD728), read_guest_byte(game_rdram, profile + 7),
            (read_guest_byte(game_rdram, profile + 9) & 0x10) != 0,
            (read_guest_byte(game_rdram, profile + 0x1A) << 24) |
                (read_guest_byte(game_rdram, profile + 0x1B) << 16) |
                (read_guest_byte(game_rdram, profile + 0x1C) << 8) |
                read_guest_byte(game_rdram, profile + 0x1D),
            static_cast<int16_t>(read_guest_half(game_rdram, 0x800D0944)),
            sote::menu_skin::screen_name(sote::menu_skin::read_guest(game_rdram, 0x800000).screen),
            read_guest_word(game_rdram, 0x800DD2BC), read_guest_word(game_rdram, 0x800DD2C0),
            menu ? menu->rows[52].text.c_str() : "");
        std::fflush(stdout);
    }
    uint16_t scripted_buttons = 0;
    int8_t scripted_x = 0;
    int8_t scripted_y = 0;
    const uint64_t current_game_frame =
        game_frame_count.load(std::memory_order_relaxed);
    for (ScriptedInputPulse& pulse : scripted_input) {
        const uint64_t clock = pulse.game_frame_timed
            ? current_game_frame : static_cast<uint64_t>(count);
        if (pulse.position_axis != 0 && pulse.triggered_at_vi < 0 &&
            count >= pulse.trigger_after_vi && game_rdram != nullptr &&
            read_guest_half(game_rdram, 0x8013CE0EU) == 8U) {
            const uint32_t offset = pulse.position_axis == 'x' ? 0x50U :
                pulse.position_axis == 'y' ? 0x54U : 0x58U;
            const float position = read_guest_float(
                game_rdram, 0x801A7AF4U + offset);
            if (std::isfinite(position) && position > pulse.position_threshold)
                pulse.triggered_at_vi = count;
        }
        const bool active = pulse.position_axis != 0
            ? pulse.triggered_at_vi >= 0 &&
                count < pulse.triggered_at_vi + pulse.duration
            : clock >= static_cast<uint64_t>(pulse.start_vi) &&
                clock < static_cast<uint64_t>(pulse.start_vi + pulse.duration);
        if (active) {
            scripted_buttons |= pulse.buttons;
            if (pulse.x != 0) scripted_x = pulse.x;
            if (pulse.y != 0) scripted_y = pulse.y;
            if (!pulse.activated) {
                std::printf(
                    "[sote] scripted input at VI=%d game_frame=%llu: "
                    "buttons=%04X stick=%d,%d\n",
                    count,
                    static_cast<unsigned long long>(current_game_frame),
                    pulse.buttons,
                    pulse.x,
                    pulse.y);
                pulse.activated = true;
            }
        }
    }
    // Repeat the reported pause/options path entirely inside this process.
    if (std::getenv("SOTE_DIAGNOSTIC_OPTIONS_RETURN_ROUTE") &&
        std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") && count>=3100) {
        const bool stress=std::strcmp(std::getenv("SOTE_DIAGNOSTIC_OPTIONS_RETURN_ROUTE"),"stress")==0;
        static int next_vi=3100, pulse_end=0, phase=0, toggles=0, cycles=0;
        static uint16_t buttons=0;static int8_t stick=0;
        if(count>=pulse_end) { buttons=0;stick=0; }
        if(count>=next_vi && cycles<3) {
            const auto view=sote::menu_skin::latest();
            const auto screen=view ? view->screen : sote::menu_skin::Screen::Native;
            if(screen==sote::menu_skin::Screen::Pause) {
                if(phase==(stress?5:2)) {
                    ++cycles;phase=0;toggles=0;
                    std::printf("[sote][options-return-test] returned-to-pause cycle=%d VI=%d\n",cycles,count);
                }
                if(cycles<3) {
                    if(view->focused_setting==1) buttons=0x8000;
                    else stick=-80;
                }
            } else if(screen==sote::menu_skin::Screen::Options) {
                if(stress && phase==0) {buttons=0x0010;phase=1;}
                else if(phase==(stress?5:2)) { /* wait for native return */ }
                else if(view->focused_setting!=1) stick=-80;
                else if(toggles++<(stress?12:6)) { buttons=0x8000;phase=stress?4:1; }
                else { buttons=0x0020;phase=stress?5:2; }
            } else if(stress && screen==sote::menu_skin::Screen::Graphics) {
                if(phase==1) {
                    if(view->rows[65].color==0xC8FFC8FFU) {buttons=0x8000;phase=2;}
                    else stick=-80;
                } else if(phase==2) {
                    if(view->rows[67].color==0xC8FFC8FFU) {buttons=0x8000;phase=3;}
                    else stick=-80;
                } else if(phase==3) buttons=0x0020;
            } else if(screen==sote::menu_skin::Screen::Native) buttons=0x1000;
            std::printf("[sote][options-return-test] VI=%d screen=%s phase=%d focus=%d buttons=%04X stick=%d\n",
                count,sote::menu_skin::screen_name(screen),phase,view?view->focused_setting:-1,buttons,stick);
            std::fflush(stdout);pulse_end=count+12;next_vi=count+(stress?45:90);
        }
        scripted_buttons=buttons;scripted_x=0;scripted_y=stick;
    }
    // Switch packs through the actual paused Graphics menu, then resume so
    // captures can compare newly drawn world textures in the same process.
    if (std::getenv("SOTE_DIAGNOSTIC_TEXTURE_ROUTE") &&
        std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") && count >= 3100) {
        static int next_vi=3100, pulse_end=0, phase=0, cycles=0;
        static uint16_t buttons=0;
        static int8_t stick=0;
        if(count>=pulse_end) { buttons=0;stick=0; }
        if(count>=next_vi && cycles<2) {
            const auto view=sote::menu_skin::latest();
            const auto screen=view?view->screen:sote::menu_skin::Screen::Native;
            int focus=view?view->focused_setting:-1;
            if(view && screen==sote::menu_skin::Screen::Graphics) {
                constexpr int rows[]={64,53,55,57,59,61,63,69,71,73,67,68};
                for(int i=0;i<12;++i)
                    if(view->rows[rows[i]].color==0xC8FFC8FFU) focus=i;
            }
            int delay=60;
            if(screen==sote::menu_skin::Screen::Native) {
                if(phase==7) {
                    ++cycles;phase=0;delay=360;
                    std::printf("[sote][texture-route] resumed cycle=%d VI=%d\n",cycles,count);
                } else if(phase<=1) { buttons=0x1000;phase=1; }
            } else if(screen==sote::menu_skin::Screen::Pause) {
                if(phase>=5) {
                    if(focus==0) {buttons=0x8000;phase=7;}
                    else stick=80;
                } else if(focus==1) buttons=0x8000;
                else stick=-80;
            } else if(screen==sote::menu_skin::Screen::Options) {
                if(phase>=5) {buttons=0x4000;phase=6;}
                else {buttons=0x0010;phase=2;}
            } else if(screen==sote::menu_skin::Screen::Graphics) {
                if(phase==2) {
                    if(focus==9) {buttons=0x8000;phase=3;}
                    else stick=-80;
                } else if(phase==3) {
                    if(focus==10) {buttons=0x8000;phase=4;delay=180;}
                    else stick=-80;
                } else if(phase==4 || phase==5) {buttons=0x4000;phase=5;}
            }
            std::printf("[sote][texture-route] VI=%d screen=%s focus=%d phase=%d cycles=%d buttons=%04X stick=%d\n",
                count,sote::menu_skin::screen_name(screen),focus,phase,cycles,buttons,stick);
            std::fflush(stdout);pulse_end=count+12;next_vi=count+delay;
        }
        scripted_buttons=buttons;scripted_x=0;scripted_y=stick;
    }
    // Process-local route for checking the live binding editor. It follows
    // observed menu state instead of guessing fixed VI timings, and never
    // sends input to a host window or device.
    if (std::getenv("SOTE_DIAGNOSTIC_BINDING_ROUTE") != nullptr &&
        count >= 3100) {
        static int next_route_vi = 3100;
        static int route_pulse_end_vi = 0;
        static uint16_t route_buttons = 0;
        static int8_t route_y = 0;
        static bool route_saw_controls = false;
        static bool route_resumed = false;
        const bool verify_resume =
            std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") != nullptr &&
            std::getenv("SOTE_DIAGNOSTIC_BINDING_RESUME") != nullptr;
        if (count >= route_pulse_end_vi) {
            route_buttons = 0;
            route_y = 0;
        }
        if (count >= next_route_vi && route_pulse_end_vi <= count) {
            const auto menu = sote::menu_skin::latest();
            const auto screen = menu ? menu->screen :
                sote::menu_skin::Screen::Native;
            if (verify_resume && route_resumed) {
                // Stop driving menus after the native Resume action so the
                // remaining physical-input pulses can verify player response.
            } else if (verify_resume && route_saw_controls &&
                       screen == sote::menu_skin::Screen::Native) {
                route_resumed = true;
                std::printf("[sote][binding-route] resumed-after-controls VI=%d\n", count);
                std::fflush(stdout);
            } else if (verify_resume && route_saw_controls &&
                       screen == sote::menu_skin::Screen::Pause) {
                if (menu->focused_setting == 0) route_buttons = 0x8000;
                else route_y = 80;
            } else if (screen == sote::menu_skin::Screen::Pause) {
                if (menu->focused_setting == 0) route_y = -80;
                else if (menu->focused_setting == 1) route_buttons = 0x8000;
            } else if (screen == sote::menu_skin::Screen::Options) {
                if (menu->focused_setting < 6) route_y = -80;
            } else if (screen == sote::menu_skin::Screen::Controls) {
                route_saw_controls = true;
                if (menu->rebinding && !menu->binding_editing &&
                    std::getenv("SOTE_DIAGNOSTIC_BINDING_BROWSE_ONLY") == nullptr)
                    route_buttons = 0x8000;
            } else if (screen == sote::menu_skin::Screen::Native) {
                route_buttons = 0x1000;
            }
            if (route_buttons != 0 || route_y != 0) {
                route_pulse_end_vi = count + 8;
                std::printf(
                    "[sote][binding-route] VI=%d screen=%s focus=%d "
                    "buttons=%04X stick_y=%d\n",
                    count,
                    sote::menu_skin::screen_name(screen),
                    menu ? menu->focused_setting : -1,
                    route_buttons,
                    route_y);
                std::fflush(stdout);
            }
            next_route_vi = count + 90;
        }
        scripted_buttons = route_buttons;
        scripted_x = 0;
        scripted_y = route_y;
    }
    sote::frontend::set_scripted_input(
        count, scripted_buttons, scripted_x, scripted_y, current_game_frame);
    current_scripted_buttons.store(
        scripted_buttons, std::memory_order_relaxed);
    current_scripted_stick_x.store(
        scripted_x, std::memory_order_relaxed);
    current_scripted_stick_y.store(
        scripted_y, std::memory_order_relaxed);
    if (count == 1 || count % 30 == 0 ||
        std::getenv("SOTE_TRACE_EVERY_VI") != nullptr) {
        std::printf(
            "[sote] VI=%d threads=%d display_lists=%d game_frames=%llu\n",
            count,
            thread_count.load(),
            display_list_count.load(),
            static_cast<unsigned long long>(
                game_frame_count.load(std::memory_order_relaxed)));
        std::fflush(stdout);
    }
    const char* smoke_frame_limit = std::getenv("SOTE_SMOKE_GAME_FRAMES");
    if ((smoke_test || frontend_smoke_test) &&
        (count >= smoke_vi_limit || (smoke_frame_limit &&
            current_game_frame >= std::strtoull(smoke_frame_limit, nullptr, 10)))) {
        if (smoke_expected_level_index >= 0) {
            const int observation_display_lists =
                display_list_count.load(std::memory_order_relaxed) -
                smoke_observation_start_display_lists;
            const uint64_t observation_game_frames =
                game_frame_count.load(std::memory_order_relaxed) -
                smoke_observation_start_game_frames;
            const int display_stall_vis =
                count - last_display_activity_vi;
            std::printf(
                "[sote][smoke] LEVEL OBSERVATION COMPLETE "
                "expected_index=%d expected_name=%s observed_vis=%d "
                "display_lists_delta=%d game_frames_delta=%llu "
                "display_stall_vis=%d "
                "motion_guards=%u rapid_life_losses=%u "
                "player_delta_leaks=%u bike_delta_leaks=%u\n",
                smoke_expected_level_index,
                smoke_expected_level_name.c_str(),
                count - smoke_observation_start_vi,
                observation_display_lists,
                static_cast<unsigned long long>(observation_game_frames),
                display_stall_vis,
                motion_loop_guard_count.load(std::memory_order_relaxed),
                rapid_life_loss_count.load(std::memory_order_relaxed),
                player_invalid_delta_count.load(std::memory_order_relaxed),
                bike_invalid_delta_count.load(std::memory_order_relaxed));
        }
        std::printf(
            "[sote] smoke complete: VI=%d threads=%d display_lists=%d\n",
            count,
            thread_count.load(),
            display_list_count.load());
        std::fflush(nullptr);
        std::_Exit(display_list_count.load() > 0 ? EXIT_SUCCESS : EXIT_FAILURE);
    }
}

// ---------------------------------------------------------------------------
// Cheats. Toggled in SOTE_CHEATS.INI beside the executable; the file is
// created with everything off on first launch and re-read when it changes.
// Addresses verified against the USA Rev 1.2 recompiled code:
//   player+0xB4 float   on-foot health (100 = full)
//   0x800E0EA0  float   death countdown (not touched)
//   0x800E0EB0  int32   extra lives (3 = four shown)
//   0x800E1B54  int16   vehicle missiles
//   0x80112B30  ptr     on-foot player object; float ammo[6] at +0xC0
// ---------------------------------------------------------------------------
// Outrider ship object, reported each frame by the func_80097A40 hook
// (asteroid field and Skyhook). Its health is an int32 at +0x240: 500 when
// full, refilled to 500 on respawn, and the ship is destroyed at <= 0.
std::atomic<uint32_t> outrider_object{0};
std::atomic<int> outrider_object_vi{-100000};

using CheatSettings = sote::cheats::Settings;
CheatSettings cheat_settings;
sote::cheats::State cheat_state;
std::filesystem::file_time_type cheat_ini_time{};
bool cheat_ini_seen = false;
uint32_t cheat_on_foot_actor = 0;
int cheat_on_foot_vi = -100000;
int cheat_last_check_vi = -100000;

bool cheat_parse_bool(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value == "1" || value == "true" || value == "on" || value == "yes";
}

std::string cheat_trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

void cheat_reload_settings() {
    const std::filesystem::path path = runtime_directory / "SOTE_CHEATS.INI";
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        std::ofstream output{path};
        output <<
            "; Shadows of the Empire: Recompiled - cheats\n"
            "; 1 = on, 0 = off. Saved changes apply within a second;\n"
            "; no restart needed.\n"
            "\n"
            "; Keeps on-foot health topped up after every hit.\n"
            "infinite_health = 0\n"
            "; Deaths never cost a life (all modes, including bikes).\n"
            "infinite_lives = 0\n"
            "; Weapon ammo never drops below its highest value this level.\n"
            "infinite_ammo = 0\n"
            "; Vehicle missiles never run out.\n"
            "infinite_missiles = 0\n"
            "; Ship health: Hoth snowspeeder, Asteroid Field / Skyhook Outrider, Ord Mantell.\n"
            "infinite_vehicle_health = 0\n"
            "; Hold Fire to shoot continuously (Modern on foot). Shots per second 1-10, 4 = default.\n"
            "rapid_fire = 0\n"
            "rapid_fire_rate = 4\n";
        cheat_ini_seen = false;
        cheat_settings = {};
        return;
    }
    const auto time = std::filesystem::last_write_time(path, error);
    if (error || (cheat_ini_seen && time == cheat_ini_time)) {
        return;
    }
    CheatSettings settings{};
    std::ifstream input{path};
    if (!input) return;
    std::string line;
    while (std::getline(input, line)) {
        line = cheat_trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') {
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        std::string key = cheat_trim(line.substr(0, equals));
        for (char& c : key) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        const size_t comment = line.find_first_of(";#", equals + 1);
        const bool value = cheat_parse_bool(cheat_trim(line.substr(equals + 1, comment - (equals + 1))));
        if (key == "infinite_health") settings.infinite_health = value;
        else if (key == "infinite_lives") settings.infinite_lives = value;
        else if (key == "infinite_ammo") settings.infinite_ammo = value;
        else if (key == "infinite_missiles") settings.infinite_missiles = value;
        else if (key == "infinite_vehicle_health") settings.infinite_vehicle_health = value;
    }
    if (input.bad()) return;
    cheat_ini_seen = true;
    cheat_ini_time = time;
    cheat_settings = settings;
    std::printf(
        "[sote][cheats] loaded SOTE_CHEATS.INI (health=%d lives=%d ammo=%d "
        "missiles=%d vehicle=%d)\n",
        settings.infinite_health ? 1 : 0,
        settings.infinite_lives ? 1 : 0,
        settings.infinite_ammo ? 1 : 0,
        settings.infinite_missiles ? 1 : 0,
        settings.infinite_vehicle_health ? 1 : 0);
    std::fflush(stdout);
}


void sote_cheats_frame(uint8_t* rdram) {
    if (!rdram) return;
    const int vi = vi_count.load(std::memory_order_relaxed);
    // Offscreen texture audit: select real HUD weapon variants on the game
    // thread, without restoring scheduler memory or generating desktop input.
    if (const char* audit = std::getenv("SOTE_DIAGNOSTIC_HUD_WEAPONS");
        audit && std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") &&
        read_guest_half(rdram, 0x8013CE0EU) == 4) {
        const int start = std::atoi(audit);
        const uint32_t player = read_guest_word(rdram, 0x80112B30U);
        if (start > 0 && vi >= start && player >= 0x80000000U &&
            player <= 0x807FFF00U) {
            const char* fixed = std::strchr(audit, ':');
            const int weapon = fixed ? std::clamp(std::atoi(fixed + 1), 0, 5)
                                     : std::min((vi - start) / 240, 5);
            write_guest_half(rdram, player + 0xB8U, uint16_t(weapon));
            for (unsigned i = 0; i < 6; ++i) {
                write_guest_word(rdram, player + 0xC0U + i * 4, 0x42C80000U);
                // The native weapon-change action normally hides the old HUD
                // slot. Direct selection must do that too, or sprites stack.
                if (i != unsigned(weapon)) {
                    write_guest_half(rdram, 0x80111110U + i * 4, uint16_t(-1000));
                    write_guest_half(rdram, 0x80111112U + i * 4, 0);
                }
            }
        }
    }
    if (vi - cheat_last_check_vi >= 60 || vi < cheat_last_check_vi) {
        cheat_last_check_vi = vi;
        cheat_reload_settings();
    }
    const int16_t event = static_cast<int16_t>(read_guest_half(rdram,0x8013CE0EU));
    cheat_state.apply(rdram,cheat_settings,level_index_for_event(event),
        cheat_on_foot_actor == read_guest_word(rdram, sote::cheats::State::cheat_player_address) &&
            vi - cheat_on_foot_vi <= 4,
        outrider_object.load(std::memory_order_relaxed),
        vi - outrider_object_vi.load(std::memory_order_relaxed) < 30);
}


} // namespace

extern "C" void sote_gall_boss_movie_cue(uint8_t* rdram, uint32_t actor) {
    if (rdram == nullptr || actor < 0x80000000U ||
        actor > 0x80800000U - 0x58CU)
        return;
    if (read_guest_half(rdram, 0x8013CE0EU) != 15U ||
        read_guest_word(rdram, actor) != 0x426F7373U ||
        read_guest_word(rdram, actor + 0x78U) != 0x626F6261U ||
        read_guest_word(rdram, actor + 0x584U) != 10U)
        return;
    san_gall_boss_cue_pending.store(true, std::memory_order_relaxed);
    std::printf("[sote][san] Gall Boba native command 10 actor=%08X VI=%d\n",
        actor, vi_count.load(std::memory_order_relaxed));
    std::fflush(stdout);
}

extern "C" void sote_palace_boss_movie_cue(uint8_t* rdram, uint32_t actor) {
    if (rdram == nullptr || actor < 0x80000000U ||
        actor > 0x80800000U - 0x58CU)
        return;
    if (read_guest_half(rdram, 0x8013CE0EU) != 27U ||
        read_guest_word(rdram, actor) != 0x426F7373U ||
        read_guest_word(rdram, actor + 0x78U) != 0x676C6164U ||
        read_guest_word(rdram, actor + 0x584U) != 10U)
        return;
    san_palace_boss_cue_pending.store(true, std::memory_order_relaxed);
    std::printf("[sote][san] Palace Gladiator native command 10 actor=%08X VI=%d\n",
        actor, vi_count.load(std::memory_order_relaxed));
    std::fflush(stdout);
}


extern "C" uint32_t sote_use_elapsed_game_time() { return 1; }

extern "C" void sote_follow_descending_floor(uint8_t* rdram, uint32_t player,
    uint32_t previous_sector, float floor_z, const float previous_xy[2]) {
    constexpr uint32_t grounded = 0x04000000U;
    constexpr uint32_t jetpack = 0x200U;
    constexpr float contact_tolerance = 0.02f;
    const uint32_t flags = read_guest_word(rdram, player + 0x74);
    if ((flags & (grounded | jetpack)) != grounded || previous_sector == 0 ||
        read_guest_word(rdram, player + 0x70) != previous_sector ||
        read_guest_float(rdram, player + 0xA0) > 0.0f) return;

    // The normal on-foot controller keeps its last supporting floor at 800E0EC4.
    // Only continue a grounded step. A jump or a drop into a lower sector must
    // take the native airborne path, including fall damage and landing effects.
    const float feet_z = read_guest_float(rdram, player + 0x10);
    const float previous_floor = read_guest_float(rdram, 0x800E0EC4U);
    const float drop = previous_floor - floor_z;
    if (!(drop > 0.0f && drop <= 0.75f && floor_z < feet_z &&
          std::abs(feet_z - previous_floor) <= contact_tolerance)) return;

    const float dx = read_guest_float(rdram, player + 0x08) - previous_xy[0];
    const float dy = read_guest_float(rdram, player + 0x0C) - previous_xy[1];
    const float travel_squared = dx * dx + dy * dy;
    // At most a 45-degree descent over the actual horizontal step. Discard
    // discontinuous position changes such as checkpoint placement.
    if (!(drop * drop <= travel_squared && travel_squared <= 4.0f)) return;

    uint32_t floor_bits;
    std::memcpy(&floor_bits, &floor_z, sizeof(floor_bits));
    write_guest_word(rdram, player + 0x10, floor_bits);
    write_guest_word(rdram, player + 0xA0, 0);
}


extern "C" void sote_wait_for_game_frame() {
    sote_publish_native_text();
    sote::diagnostics::Phase phase(sote::diagnostics::frame_phase);
    // HLE can finish two complete gameplay iterations within one 60 Hz VI,
    // which made movement and timers run far too quickly. Conversely, holding
    // each iteration for two VIs reduced player and jetpack physics to 30 Hz
    // and felt visibly slow. Allow exactly one gameplay iteration per VI.
    std::unique_lock lock(game_frame_mutex);
    while (sote::san_movies::playback_active() &&
           !san_ending_handoff_active.load(std::memory_order_relaxed) &&
           !san_game_over_handoff_active.load(std::memory_order_relaxed)) {
        if (ultramodern::is_quitting()) throw ultramodern::thread_terminated{};
        game_frame_cv.wait_for(lock, std::chrono::milliseconds(16));
    }
    int current_vi = vi_count.load(std::memory_order_relaxed);
    phase.set(2);
    if (last_game_frame_vi >= 0) {
        while (vi_count.load(std::memory_order_relaxed) < last_game_frame_vi + 1) {
            if (ultramodern::is_quitting()) throw ultramodern::thread_terminated{};
            game_frame_cv.wait_for(lock, std::chrono::milliseconds(20));
        }
        current_vi = vi_count.load(std::memory_order_relaxed);
    }
    last_game_frame_vi = current_vi;
    game_frame_count.fetch_add(1, std::memory_order_relaxed);
}

extern "C" uint32_t sote_is_bike_stage_active() {
    const int vi = vi_count.load(std::memory_order_relaxed);
    const int last =
        bike_controller_last_vi.load(std::memory_order_relaxed);
    // Same 2-VI freshness window log_bike_telemetry uses to decide whether
    // a previous sample is still valid.
    return (vi - last) <= 2 ? 1u : 0u;
}

extern "C" uint32_t sote_enter_bike_controller(
    uint8_t* rdram,
    uint32_t object) {
    const int vi = vi_count.load(std::memory_order_relaxed);
    bike_controller_last_vi.store(vi, std::memory_order_relaxed);

    constexpr uint32_t frame_delta_address = 0x8018E998U;
    const double frame_delta =
        read_guest_double(rdram, frame_delta_address);
    const bool timeline_traversal =
        !std::isfinite(frame_delta) ||
        frame_delta < 0.0 ||
        frame_delta > 0.1;
    if (!timeline_traversal) {
        // Position/velocity for the bike object, at the same offsets the
        // player-state trace reads. Used to tell whether bike motion scales
        // with analog stick travel or only with a threshold crossing.
        if (std::getenv("SOTE_TRACE_BIKE_STATE") != nullptr &&
            object >= 0x80000000U && object < 0x80800000U) {
            static int last_bike_state_vi = -1;
            if (vi != last_bike_state_vi && vi % 15 == 0) {
                last_bike_state_vi = vi;
                std::printf(
                    "[sote][bike-state] VI=%d object=%08X stick=%d,%d "
                    "buttons=%04X pos=%.3f,%.3f,%.3f velocity=%.3f\n",
                    vi,
                    object,
                    static_cast<int>(current_scripted_stick_x.load(
                        std::memory_order_relaxed)),
                    static_cast<int>(current_scripted_stick_y.load(
                        std::memory_order_relaxed)),
                    current_scripted_buttons.load(
                        std::memory_order_relaxed),
                    read_guest_float(rdram, object + 0x50U),
                    read_guest_float(rdram, object + 0x54U),
                    read_guest_float(rdram, object + 0x58U),
                    read_guest_float(rdram, object + 0x60U));
                std::fflush(stdout);
            }
        }
        if (std::getenv("SOTE_TRACE_BIKE_CALLS") != nullptr) {
            std::printf(
                "[sote][bike-call] VI=%d object=%08X flags=%08X "
                "stage=%d timer=%.6f delta=%.6f\n",
                vi,
                object,
                read_guest_word(rdram, object + 0xE0U),
                static_cast<int32_t>(
                    read_guest_word(rdram, 0x800DD340U)),
                read_guest_float(rdram, 0x800DD344U),
                frame_delta);
            std::fflush(stdout);
        }
        return 0;
    }

    // This is the engine's global simulation delta. A corrupted override can
    // contain a host timestamp measured in thousands of seconds. Keeping that
    // value poisons gameplay, animation, and audio state; skipping the bike
    // controller leaves scene submission unfinished. Replace it permanently
    // with one nominal 50 Hz step and continue the controller normally.
    constexpr double nominal_delta = 0.02;
    uint64_t nominal_bits = 0;
    std::memcpy(&nominal_bits, &nominal_delta, sizeof(nominal_bits));
    write_guest_word(
        rdram,
        frame_delta_address,
        static_cast<uint32_t>(nominal_bits >> 32));
    write_guest_word(
        rdram,
        frame_delta_address + sizeof(uint32_t),
        static_cast<uint32_t>(nominal_bits));

    const uint32_t occurrence =
        bike_invalid_delta_count.fetch_add(
            1, std::memory_order_relaxed) + 1;
    if (occurrence <= 8 || occurrence % 1000 == 0) {
        std::printf(
            "[sote][bike] normalized timeline controller call "
            "frame_delta=%.6f -> %.6f occurrence=%u at VI=%d\n",
            frame_delta,
            nominal_delta,
            occurrence,
            vi);
        std::fflush(stdout);
    }
    return 0;
}

extern "C" void sote_diagnostic_ord_region(
    uint8_t* rdram, uint32_t object, uint32_t position,
    uint32_t after_collision) {
    if (std::getenv("SOTE_DIAGNOSTIC_ORD_SECTOR51") == nullptr ||
        read_guest_half(rdram, 0x8013CE0EU) != 8U ||
        vi_count.load(std::memory_order_relaxed) < 1200) return;
    static int step = 0;
    if (after_collision) {
        if (step > 0 && step <= 2) {
            const uint32_t sector = read_guest_word(rdram, object + 0x70U);
            std::printf("[sote][ord-region] step=%d sector=%u ending=%u pos=%.2f,%.2f,%.2f\n",
                step, sector ? read_guest_word(rdram, sector) : UINT32_MAX,
                read_guest_word(rdram, 0x800E5838U),
                read_guest_float(rdram, position),
                read_guest_float(rdram, position + 4U),
                read_guest_float(rdram, position + 8U));
            std::fflush(stdout);
            if (step == 2) ++step;
        }
        return;
    }
    if (step >= 2) return;
    // Move across the world geometry; leave the sector pointer and ending
    // flag untouched so the original collision and sector-entry code runs.
    const float destination[3] = {step == 0 ? 350.0f : 450.0f, -250.0f, 8.0f};
    for (int axis = 0; axis < 3; ++axis) {
        uint32_t bits;
        std::memcpy(&bits, &destination[axis], sizeof(bits));
        write_guest_word(rdram, position + axis * 4U, bits);
        write_guest_word(rdram, object + 0x08U + axis * 4U, bits);
        write_guest_word(rdram, object + 0x50U + axis * 4U, bits);
    }
    ++step;
}

extern "C" void sote_communicator_input_state(uint8_t* rdram) {
    // Retail states 1/2 wait for Start press/release; 0 is gameplay, 10 a
    // timed overlay. A must not borrow Start globally or open Pause afterward.
    const int state = read_guest_half(rdram, 0x800DD2D0U);
    const int event = read_guest_half(rdram, 0x8013CE0EU);
    const bool visible = read_guest_word(rdram, 0x800D07F0U) != 0xFFFFFFFFU &&
        read_guest_float(rdram, 0x800D07FCU) > 0.0F;
    const bool active = event != 2 && (state == 1 || ((state == 0 || state == 10) && visible));
    sote::frontend::set_communicator_prompt(active);
    // Timed hints have no Start wait. Expire their timer and let the original
    // update hide the portrait/text and stop VO through the usual hide hook.
    if (active && state != 1 && sote::frontend::take_communicator_advance()) {
        write_guest_word(rdram, 0x800D07FCU, 0);
        write_guest_half(rdram, 0x800DD2D0U, 0);
        if (std::getenv("SOTE_TRACE_COMMUNICATOR_INPUT"))
            std::printf("[sote][communicator-dismiss-timed] frame=%llu\n",
                static_cast<unsigned long long>(game_frame_count.load()));
    }
    if (std::getenv("SOTE_TRACE_COMMUNICATOR_INPUT")) {
        static int previous = -1;
        if (state != previous) {
            std::printf("[sote][communicator-state] frame=%llu state=%d event=%d\n",
                static_cast<unsigned long long>(game_frame_count.load()), state, event);
            previous = state;
        }
    }
}
extern "C" uint32_t sote_take_communicator_advance() {
    const bool advance = sote::frontend::take_communicator_advance();
    if (advance && std::getenv("SOTE_TRACE_COMMUNICATOR_INPUT"))
        std::printf("[sote][communicator-advance] frame=%llu\n",
            static_cast<unsigned long long>(game_frame_count.load()));
    return advance;
}

// Contained mission-ending fixtures supply objective state, never a destination
// or a movie cue. Native actor updates, fades and result handling still run.
extern "C" void func_8003FDB8(uint8_t*, recomp_context*);
extern "C" void func_800465E0(uint8_t*, recomp_context*);
extern "C" void func_800512EC(uint8_t*, recomp_context*);
extern "C" void func_8007DB0C(uint8_t*, recomp_context*);
static void diagnostic_mission_finish(uint8_t* rdram, void* context) {
    const char* request=std::getenv("SOTE_DIAGNOSTIC_MISSION_FINISH");
    if (!request || !std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") || !rdram) return;
    static bool supplied=false;
    int event=0, start=0;
    const int vi=vi_count.load();
    if (std::sscanf(request,"%d:%d",&event,&start)!=2 || vi<start ||
        read_guest_half(rdram,0x8013CE0EU)!=event || (event!=5 && event!=6)) return;
    if (supplied) {
        // This fixture tests the native ending-script handoff, not the route
        // through the level. Wait for the objective scripts to enable the exit
        // before advancing that real actor; never request a level or movie.
        static bool ending_used = false;
        const uint32_t info_base = read_guest_word(rdram, 0x80112B48U);
        const uint32_t ending = info_base + 20U * 392U;
        if (event == 5 && !ending_used && vi >= start + 1500 &&
            ending >= 0x80000000U && ending < 0x807FFE00U &&
            read_guest_word(rdram, ending) == 0x496E666FU &&
            !(read_guest_word(rdram, ending + 0xA4) & 0x80000000U) &&
            read_guest_half(rdram, ending - 392U + 0xA2) == 3) {
            const auto& caller = *static_cast<recomp_context*>(context);
            const uint32_t sp = (uint32_t(caller.r29) - 0x100U) & ~15U;
            if (sp >= 0x80002000U && sp <= 0x807FFF00U) {
                auto ctx = caller;
                ctx.f_odd = ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
                ctx.r29 = int32_t(sp);
                ctx.r4 = int32_t(ending);
                ctx.r5 = int32_t(sp + 0x40);
                write_guest_word(rdram, sp + 0x40, 0x47746F4EU);
                write_guest_word(rdram, sp + 0x44, 0);
                ending_used = true;
                std::printf("[sote][mission-fixture] VI=%d objective-gated native exit actor=%08X GtoN; script handoff test, not collision-route proof\n", vi, ending);
                func_8007DB0C(rdram, &ctx);
            }
        }
        static bool exit_used=false;
        if(event==5 && !exit_used && vi>=start+900) {
            const uint32_t info=read_guest_word(rdram,0x80112B48U)+18U*392U;
            if(info>=0x80000000U && info<0x807FFE00U && read_guest_word(rdram,info)==0x496E666FU) {
                const auto& caller=*static_cast<recomp_context*>(context);
                const uint32_t sp=(uint32_t(caller.r29)-0x100U)&~15U;
                if(sp>=0x80002000U && sp<=0x807FFF00U) {
                    auto ctx=caller;
                    ctx.f_odd=ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
                    ctx.r29=int32_t(sp);ctx.r4=int32_t(info);ctx.r5=int32_t(sp+0x40);
                    write_guest_word(rdram,sp+0x40,0x47746F4EU); // native GtoN door progression
                    write_guest_word(rdram,sp+0x44,0);
                    std::printf("[sote][mission-fixture] VI=%d native ship-door GtoN info=%08X; no result/destination write\n",vi,info);
                    exit_used=true;
                    func_8007DB0C(rdram,&ctx);
                    ctx=caller;
                    ctx.f_odd=ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
                    ctx.r29=int32_t(sp);ctx.r4=int32_t(info-392U);ctx.r5=int32_t(sp+0x40);
                    func_8007DB0C(rdram,&ctx);
                }
            }
        }
        if (event==5 && vi%120==0) {
            const uint32_t boss=read_guest_word(rdram,0x801129F8U);
            if(boss>=0x80000000U && boss<0x807FF800U) {
                const uint32_t object=read_guest_word(rdram,boss+0x74);
                std::printf("[sote][mission-state] VI=%d health=%.3f pending=%.3f command=%u flags=%04X object=%08X active=%04X timer=%.3f\n",
                    vi,read_guest_float(rdram,boss+0x5C4),read_guest_float(rdram,boss+0x748),read_guest_word(rdram,boss+0x584),
                    read_guest_half(rdram,boss+6),object,object>=0x80000000U && object<0x807FFF00U ? read_guest_half(rdram,object+0x68):0,
                    read_guest_float(rdram,0x800DEB78));
            }
        }
        return;
    }
    if (event==6) {
        std::printf("[sote][mission-fixture] VI=%d event=6 remaining=%d,%d,%d,%d -> 0; native completion pending\n",vi,
            int16_t(read_guest_half(rdram,0x800E1B3C)),int16_t(read_guest_half(rdram,0x800E1B40)),
            int16_t(read_guest_half(rdram,0x800E1B44)),int16_t(read_guest_half(rdram,0x800E1B48)));
        for (uint32_t a : {0x800E1B3CU,0x800E1B40U,0x800E1B44U,0x800E1B48U}) write_guest_half(rdram,a,0);
        // The actor update normally advances these no-enemy/wave timers.
        // Supply a completed-wave snapshot, not a movie or destination.
        write_guest_word(rdram,0x800E1B9CU,0x40000000U); // two seconds empty
        write_guest_word(rdram,0x800E1BA0U,0x41300000U); // eleven seconds elapsed
        supplied=true;
    } else {
        const uint32_t boss=read_guest_word(rdram,0x801129F8U);
        if (read_guest_word(rdram,0x801129F0U)!=1 || boss<0x80000000U || boss>0x807FF800U ||
            read_guest_word(rdram,boss)!=0x426F7373U || read_guest_word(rdram,boss+0x78)!=0x41545354U) return;
        const auto& caller=*static_cast<recomp_context*>(context);
        const uint32_t sp=(uint32_t(caller.r29)-0x100U)&~15U;
        if(sp<0x80002000U || sp>0x807FFF00U) return;
        auto ctx=caller;
        ctx.f_odd=ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
        ctx.r29=int32_t(sp); ctx.r4=int32_t(boss); ctx.r5=6;
        static int activated_vi=-1;
        if (activated_vi<0 && read_guest_word(rdram,boss+0x584)==1) {
            activated_vi=vi;
            const uint32_t object=read_guest_word(rdram,boss+0x74);
            if(object<0x80000000U || object>0x807FFF00U) return;
            write_guest_half(rdram,object+0x68,read_guest_half(rdram,object+0x68)|2);
            ctx.r5=10;
            std::printf("[sote][mission-fixture] VI=%d event=5 native AT-ST encounter activation (not a collision-route test)\n",vi);
            func_8003FDB8(rdram,&ctx);
            std::fflush(stdout);
            return;
        }
        if (!(read_guest_float(rdram,boss+0x5C4)>0) || read_guest_word(rdram,boss+0x584)==10 ||
            (activated_vi>=0 && vi-activated_vi<180)) return;
        std::printf("[sote][mission-fixture] VI=%d event=5 boss=%08X health=%.3f command=%u; supplying fatal-hit state\n",vi,boss,
            read_guest_float(rdram,boss+0x5C4),read_guest_word(rdram,boss+0x584));
        // Feed the native accumulated-damage field. The retail update applies
        // damage, chooses its death state and owns mission progression.
        write_guest_word(rdram,boss+0x5C4,0x3F800000U); // last-hit fixture: 1 HP
        write_guest_word(rdram,boss+0x748,0x42480000U); // 50 pending damage
        // Run the retail damage and health-state callbacks against that snapshot.
        // Neither callback is given a story-event destination or SAN cue.
        func_800465E0(rdram,&ctx);
        ctx=caller;
        ctx.f_odd=ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
        ctx.r29=int32_t(sp); ctx.r4=int32_t(boss);
        func_800512EC(rdram,&ctx);
        supplied=true;
    }
    std::fflush(stdout);
}

extern "C" void func_80007340(uint8_t*, recomp_context*);
extern "C" void sote_menu_sound_frame(uint8_t* rdram, void* context) {
    diagnostic_mission_finish(rdram,context);
    if (!sote::graphics_menu::take_menu_sound()) return;
    const auto& caller = *static_cast<recomp_context*>(context);
    const uint32_t sp = (uint32_t(caller.r29) - 0x100U) & ~15U;
    if (sp < 0x80002000U || sp > 0x807FFF00U) return;
    // Retail menu navigation uses this layered pair, through the normal SFX
    // mixer and volume setting. Execute on the guest thread, outside UI locks.
    for (int sound : {0x63, 0x65}) {
        auto ctx = caller;
        ctx.f_odd = ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
        ctx.r29 = int32_t(sp);
        ctx.r4 = sound; ctx.r5 = 6; ctx.r6 = 0x3EC00000; ctx.r7 = 0x6590;
        write_guest_word(rdram, sp + 0x10, 0);
        func_80007340(rdram, &ctx);
    }
    if (std::getenv("SOTE_TRACE_MENU_SOUND"))
        std::printf("[sote][menu-sound] frame=%llu native=99+101\n",
            static_cast<unsigned long long>(game_frame_count.load()));
}

extern "C" void func_800078E4(uint8_t*, recomp_context*);
extern "C" void sote_diagnostic_communicators(uint8_t* rdram, void* context) {
    const char* sequence = std::getenv("SOTE_DIAGNOSTIC_COMMUNICATORS");
    if (!sequence || !std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN")) return;
    int target_event = 0, start = 0, step = 0, consumed = 0;
    if (std::sscanf(sequence, "%d:%d:%d:%n", &target_event, &start, &step,
            &consumed) != 3 || consumed == 0 || start < 0 || step < 300 ||
        read_guest_half(rdram, 0x8013CE0EU) != target_event) return;
    static unsigned issued = 0;
    const int vi = vi_count.load(std::memory_order_relaxed);
    if (vi < start + int(issued) * step) return;
    const char* item = sequence + consumed;
    for (unsigned n = 0; n < issued; ++n) {
        item = std::strchr(item, ',');
        if (!item) return;
        ++item;
    }
    char* end = nullptr;
    const bool direct_pointer = *item == '@';
    const char* number = item + (direct_pointer ? 1 : 0);
    const auto selector = std::strtoul(number, &end, direct_pointer ? 16 : 10);
    if (end == number || (*end && *end != ',') ||
        (!direct_pointer && selector >= 30)) return;
    const uint32_t text = direct_pointer ? uint32_t(selector) :
        read_guest_word(rdram, 0x800E138CU + uint32_t(selector) * 4U);
    // Direct selectors are original main-ROM text pointers, for messages
    // outside the LEBO table (train and swoop-race communications).
    if (text < 0x80001EC0U || text >= 0x80100000U ||
        read_guest_byte(rdram, text) != '~') return;
    auto& caller = *static_cast<recomp_context*>(context);
    auto ctx = caller;
    ctx.f_odd = ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
    const uint32_t sp = (uint32_t(caller.r29) - 0x100U) & ~15U;
    if (sp < 0x80002000U || sp > 0x807FFF00U) return;
    ctx.r29 = int32_t(sp);
    // Same arguments as the native LEBO command branch; no direct VO calls.
    ctx.r4 = 30; ctx.r5 = 31; ctx.r6 = 0x40400000; ctx.r7 = 13;
    write_guest_word(rdram, sp + 0x10, text);
    func_800078E4(rdram, &ctx);
    ++issued;
    std::printf("[sote][communicator-fixture] VI=%d event=%d selector=%08X text=%08X\n",
        vi, target_event, uint32_t(selector), text);
    std::fflush(stdout);
}

extern "C" void func_80086690(uint8_t*, recomp_context*);
extern "C" void func_80086F64(uint8_t*, recomp_context*);
extern "C" void sote_diagnostic_hoth_trip(uint8_t* rdram, void* context, int initialize) {
    if (!std::getenv("SOTE_DIAGNOSTIC_HOTH_TRIP") ||
        !std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") ||
        read_guest_half(rdram, 0x8013CE0EU) != 3) return;
    auto& caller = *static_cast<recomp_context*>(context);
    if (initialize) {
        caller.r5 = 2; // Load the native AT-AT wave directly.
        return;
    }
    static bool issued = false;
    const int vi = vi_count.load(std::memory_order_relaxed);
    if (issued || vi < 1600) return;
    const uint32_t types = read_guest_word(rdram, 0x80112830U);
    uint32_t walker = 0;
    if (types < 0x80000000U || types > 0x807FFF00U) return;
    for (unsigned i = 0; i < 64; ++i) {
        const uint32_t type = read_guest_word(rdram, types + i * 4);
        if (!type) break;
        if (type < 0x80000000U || type > 0x807FFFE0U) return;
        if (read_guest_word(rdram, type) == 0x41544154U &&
            read_guest_word(rdram, type + 8) > 0) {
            walker = read_guest_word(rdram, type + 16);
            break;
        }
    }
    if (walker < 0x80000000U || walker > 0x807FF000U) return;
    auto ctx = caller;
    ctx.f_odd = ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
    const uint32_t sp = (uint32_t(caller.r29) - 0x100U) & ~15U;
    if (sp < 0x80002000U || sp > 0x807FFF00U) return;
    ctx.r29 = int32_t(sp);
    const unsigned before = read_guest_half(rdram, 0x8018DCA0U);
    // Keep the unattended speeder in the battle area so the boundary warning
    // does not immediately interrupt the short Trip response.
    const uint32_t speeder = uint32_t(caller.r4);
    if (speeder < 0x80000000U || speeder > 0x807FF000U) return;
    const bool attach = std::strcmp(std::getenv("SOTE_DIAGNOSTIC_HOTH_TRIP"), "attach") == 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
        float value = read_guest_float(rdram, walker + 0x50U + axis * 4U);
        if (attach && axis == 1) value += 40.0F;
        if (axis == 2) value += 30.0F;
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        write_guest_word(rdram, speeder + 0x08U + axis * 4U, bits);
        write_guest_word(rdram, speeder + 0x50U + axis * 4U, bits);
    }
    if (attach) {
        // Native launch performs target acquisition and cable geometry checks.
        // The fixture only positions the speeder beside the existing walker.
        issued = true;
        ctx.r4 = int32_t(speeder);
        func_80086F64(rdram, &ctx);
        std::printf("[sote][hoth-attach] VI=%d walker=%08X cable=%u target=%08X segments=%u\n",
            vi, walker, read_guest_word(rdram, 0x800E1A80U),
            read_guest_word(rdram, 0x800E1A84U), read_guest_half(rdram, 0x800E1A88U));
        std::fflush(stdout);
        return;
    }
    // Supply the completed-cable condition. The native routine dispatches
    // Trip, releases the cable, increments the counter and reaches the VO hook.
    write_guest_word(rdram, 0x800E1A80U, 1);
    write_guest_word(rdram, 0x800E1A84U, walker);
    issued = true;
    func_80086690(rdram, &ctx);
    std::printf("[sote][hoth-trip] VI=%d walker=%08X trips=%u->%u cable=%u target=%08X\n",
        vi, walker, before, read_guest_half(rdram, 0x8018DCA0U),
        read_guest_word(rdram, 0x800E1A80U), read_guest_word(rdram, 0x800E1A84U));
    std::fflush(stdout);
}

extern "C" void func_80084528(uint8_t*, recomp_context*);
extern "C" void sote_diagnostic_skyhook_damage(uint8_t* rdram, void* context) {
    if (std::getenv("SOTE_DIAGNOSTIC_SKYHOOK_DAMAGE") == nullptr ||
        read_guest_half(rdram, 0x8013CE0EU) != 30)
        return;
    auto& caller = *static_cast<recomp_context*>(context);
    const uint32_t object = static_cast<uint32_t>(caller.r4);
    const int vi = vi_count.load(std::memory_order_relaxed);
    if (vi < 1500 || vi > 2400 || object < 0x80000000U ||
        object > 0x807FFDECU || read_guest_word(rdram, object) != 0x50524254U)
        return;
    static std::unordered_set<uint64_t> issued;
    const int phase = (vi - 1500) / 300;
    if (!issued.insert((uint64_t(object) << 32) | uint32_t(phase)).second)
        return;
    const uint32_t types = read_guest_word(rdram, 0x80112830U);
    uint32_t shooter = 0;
    for (unsigned i = 0; i < 64; ++i) {
        const uint32_t type = read_guest_word(rdram, types + i * 4);
        if (!type) break;
        if (read_guest_word(rdram, type) == 0x53746674U &&
            read_guest_word(rdram, type + 8) == 1)
            shooter = read_guest_word(rdram, type + 16);
    }
    if (!shooter) return;
    // Supply native laser damage, then proximity-missile damage on a private
    // guest stack. Native target logic owns health, destruction and events.
    auto ctx = caller;
    ctx.f_odd = ctx.mips3_float_mode ? &ctx.f1.u32l : &ctx.f0.u32h;
    const uint32_t sp = (uint32_t(caller.r29) - 0x100U) & ~15U;
    if (sp < 0x80002000U || sp > 0x807FFF00U) return;
    ctx.r29 = int32_t(sp);
    for (unsigned off = 0x40; off < 0xA0; off += 4)
        write_guest_word(rdram, sp + off, 0);
    write_guest_word(rdram, sp + 0x40, phase == 0 ? 0x73686F74U : 0x70726F78U);
    write_guest_word(rdram, sp + 0x44, shooter);
    write_guest_word(rdram, sp + 0x48, 0x40U);
    write_guest_word(rdram, sp + 0x94, 0x447A0000U); // 1000 damage
    ctx.r4 = int32_t(object); ctx.r5 = int32_t(sp + 0x40);
    ctx.r6 = int32_t(sp + 0x80);
    func_80084528(rdram, &ctx);
    static bool escaped = false;
    if (!escaped && read_guest_half(rdram, 0x8018E452U) == 0 &&
        read_guest_float(rdram, 0x800E1B24U) > 0.0F) {
        // Cross the native escape boundary after all core messages arrive.
        write_guest_word(rdram, shooter + 0x50U, 0x461C4000U); // X = 10000
        write_guest_word(rdram, shooter + 8U, 0x461C4000U);
        escaped = true;
        std::printf("[sote][skyhook-escape] VI=%d ship=%08X x=10000\n", vi, shooter);
    }

    std::printf("[sote][skyhook-damage] VI=%d object=%08X flags=%08X health=%.1f cores=%u countdown=%.2f\n",
        vi, object, read_guest_word(rdram, object + 0x140U),
        read_guest_float(rdram, object + 0x1A4U),
        read_guest_half(rdram, 0x8018E452U),
        read_guest_float(rdram, 0x800E1B24U));
    std::fflush(stdout);
}

extern "C" void sote_diagnostic_palace_ray(uint8_t* rdram, uint32_t object) {
    static bool placed = false;
    if (placed || std::getenv("SOTE_DIAGNOSTIC_PALACE_SWITCH_RAY") == nullptr ||
        vi_count.load(std::memory_order_relaxed) < 1200 ||
        read_guest_half(rdram, 0x8013CE0EU) != 27 ||
        object < 0x80000000U || object > 0x807FFF40U)
        return;
    // Redirect one native Use ray through the mapped hand-switch surface.
    // Native polygon collision and Mict dispatch decide whether it activates.
    const float ray[] = {33.74F, -29.86F, 82.5F, 0.556F, 0.832F, 0.0F, 10.0F};
    for (unsigned i = 0; i < 7; ++i) {
        uint32_t bits;
        std::memcpy(&bits, &ray[i], sizeof(bits));
        write_guest_word(rdram, object + i * 4U, bits);
    }
    placed = true;
    std::printf("[sote][palace-use-ray] ray=%08X\n", object);
    std::fflush(stdout);
}

extern "C" void sote_diagnostic_vehicle(uint8_t* rdram, uint32_t object, int context) {
    if (!std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") ||
        !std::getenv("SOTE_TRACE_VEHICLE_STATE") || !rdram ||
        object < 0x80000000U || object > 0x807FFF80U) return;
    const int vi = vi_count.load(std::memory_order_relaxed);
    if (vi % 15) return;
    std::printf("[sote][vehicle-state] VI=%d event=%d context=%d object=%08X "
        "rotation=%.4f,%.4f,%.4f pos=%.3f,%.3f,%.3f\n",
        vi, static_cast<int16_t>(read_guest_half(rdram, 0x8013CE0E)),
        context, object,
        read_guest_float(rdram, object+0x14), read_guest_float(rdram, object+0x18),
        read_guest_float(rdram, object+0x1C), read_guest_float(rdram, object+0x50),
        read_guest_float(rdram, object+0x54), read_guest_float(rdram, object+0x58));
    static int last_camera_vi = -1;
    const uint32_t camera = read_guest_word(rdram, 0x800D08A4);
    if (last_camera_vi != vi && camera >= 0x80000000U && camera <= 0x807FFF80U) {
        last_camera_vi = vi;
        std::printf("[sote][vehicle-camera] VI=%d event=%d forward=%.5f,%.5f,%.5f\n",
            vi, static_cast<int16_t>(read_guest_half(rdram, 0x8013CE0E)),
            read_guest_float(rdram, camera+0x24), read_guest_float(rdram, camera+0x28),
            read_guest_float(rdram, camera+0x2C));
    }
}

extern "C" void sote_diagnostic_active_player(uint8_t* rdram, uint32_t object) {
    // Only the native on-foot controller owns Dash's health and weapon inventory.
    cheat_on_foot_actor = object;
    cheat_on_foot_vi = vi_count.load(std::memory_order_relaxed);
    if (rdram && object >= 0x80000000U && object <= 0x807FFD80U) {
        const bool equipped = object == read_guest_word(rdram, 0x80112B30U) &&
            read_guest_word(rdram, 0x800DD2B0U) == 2 &&
            read_guest_half(rdram, 0x8018DDE8U) == 0 &&
            sote::first_person_blaster::has_view_model(read_guest_half(rdram, object + 0xB8U)) &&
            read_guest_float(rdram, object + 0xB4U) > 0 &&
            read_guest_float(rdram, 0x800DEB78U) <= 0;
        sote::first_person_blaster::animation.update(equipped &&
            sote::controls_menu::modern_controls_tuning().on_foot.show_blaster ? object : 0,
            read_guest_double(rdram, 0x8018E998U));
    }
    if (std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") == nullptr ||
        rdram == nullptr || object < 0x80000000U || object > 0x807FFD80U) return;
    const int controller_vi = vi_count.load(std::memory_order_relaxed);
    // Contained placement probe: change only Dash's coordinates, allowing
    // native collision, sector entry and encounter messages to run normally.
    if (const char* placement = std::getenv("SOTE_DIAGNOSTIC_PLACE_PLAYER")) {
        static size_t placement_offset = 0;
        static bool placements_finished = false;
        int event = 0, start_vi = 0;
        float xyz[3] = {};
        if (!placements_finished && std::sscanf(placement + placement_offset, "%d:%d:%f:%f:%f",
                &event, &start_vi, &xyz[0], &xyz[1], &xyz[2]) == 5 &&
            controller_vi >= start_vi &&
            read_guest_half(rdram, 0x8013CE0EU) == event) {
            for (int axis = 0; axis < 3; ++axis) {
                uint32_t bits;
                std::memcpy(&bits, &xyz[axis], sizeof(bits));
                write_guest_word(rdram, object + 8U + axis * 4U, bits);
                write_guest_word(rdram, object + 0x50U + axis * 4U, bits);
                write_guest_word(rdram, object + 0x98U + axis * 4U, 0);
            }
            const char* next = std::strchr(placement + placement_offset, ';');
            if (next) placement_offset = size_t(next + 1 - placement);
            else placements_finished = true;
            std::printf("[sote][place-player] event=%d VI=%d pos=%.2f,%.2f,%.2f\n",
                event, controller_vi, xyz[0], xyz[1], xyz[2]);
            std::fflush(stdout);
        }
    }
    static const bool trace_each_frame = std::getenv("SOTE_TRACE_PLAYER_EVERY_FRAME") != nullptr;
    static uint64_t last_logged_frame = UINT64_MAX;
    const uint64_t observed_frame = game_frame_count.load(std::memory_order_relaxed);
    if ((trace_each_frame ? observed_frame != last_logged_frame :
            std::getenv("SOTE_TRACE_PLAYER_STATE") && controller_vi % 30 == 0) &&
        object >= 0x80000000U && object < 0x80800000U) {
        last_logged_frame = observed_frame;
        std::printf("[sote][active-player] frame=%llu VI=%d event=%d object=%08X camera=%d pos=%.3f,%.3f,%.3f health=%.1f flags=%08X\n",
            static_cast<unsigned long long>(observed_frame), controller_vi, static_cast<int16_t>(read_guest_half(rdram, 0x8013CE0E)), object,
            static_cast<int16_t>(read_guest_half(rdram, 0x8018DDE8)),
            read_guest_float(rdram, object+0x50), read_guest_float(rdram, object+0x54),
            read_guest_float(rdram, object+0x58), read_guest_float(rdram, object+0xB4),
            read_guest_word(rdram, object+0x74));
        std::fflush(stdout);
    }
}

extern "C" void sote_enter_player_controller(
    uint8_t* rdram,
    uint32_t object,
    uint32_t controller,
    uint32_t action) {
    if (controller == 0x800A7D70U && rdram && read_guest_half(rdram, 0x8013CE0E) == 8 &&
        object >= 0x80000000U && object <= 0x807FFD80U) {
        const uint32_t flags = read_guest_word(rdram, object + 0x74);
        const bool equipped = read_guest_word(rdram, 0x800DD2B0) == 2 &&
            read_guest_word(rdram, 0x800D08A8) == 4 && !(flags & 0x400) &&
            read_guest_word(rdram, object) == 0x48756D54;
        sote::first_person_blaster::animation.update(equipped &&
            sote::controls_menu::modern_controls_tuning().on_foot.show_blaster ? object : 0,
            read_guest_double(rdram, 0x8018E998U));
    }
    // The original game can revisit normal-looking controller actions while
    // it is still unwinding a destroyed player. Human and active telemetry
    // place the first independently plausible respawn death after 1,800 VIs.
    constexpr int minimum_stable_respawn_vis = 1800;
    const int controller_vi = vi_count.load(std::memory_order_relaxed);
    // Diagnostic-only aid for following long automatic story transitions.
    // The actual gameplay route still needs a separate unassisted check.
    if (std::getenv("SOTE_DIAGNOSTIC_FULL_HEALTH") != nullptr &&
        object >= 0x80000000U && object < 0x80800000U) {
        write_guest_word(rdram, object + 0xB4U, 0x42C80000U);
    }
    // A train checkpoint can reset the player without spending a life.
    // Stop contained route probes on that discontinuity rather than treating
    // later frames from the retry as progress along the original route.
    if (std::getenv("SOTE_DIAGNOSTIC_STOP_ON_PLAYER_WARP") != nullptr &&
        object >= 0x80000000U && object < 0x80800000U) {
        static bool have_previous = false;
        static int previous_vi = -1;
        static float previous_position[3] = {};
        const int16_t event = static_cast<int16_t>(
            read_guest_half(rdram, 0x8013CE0EU));
        if (event != 8) {
            have_previous = false;
        } else if (controller_vi != previous_vi) {
            float position[3] = {
                read_guest_float(rdram, object + 0x50U),
                read_guest_float(rdram, object + 0x54U),
                read_guest_float(rdram, object + 0x58U)};
            // The diagnostic event-8 entry can reposition Dash once while
            // the train initializes; begin measuring after that entry.
            if (have_previous && controller_vi >= 1200) {
                const float dx = position[0] - previous_position[0];
                const float dy = position[1] - previous_position[1];
                const float dz = position[2] - previous_position[2];
                if (dx * dx + dy * dy + dz * dz > 50.0f * 50.0f) {
                    std::printf(
                        "[sote][diagnostic] stopped on player warp at VI=%d "
                        "from=%.3f,%.3f,%.3f to=%.3f,%.3f,%.3f\n",
                        controller_vi,
                        previous_position[0], previous_position[1],
                        previous_position[2],
                        position[0], position[1], position[2]);
                    std::fflush(nullptr);
                    std::_Exit(43);
                }
            }
            previous_vi = controller_vi;
            for (int axis = 0; axis < 3; ++axis) {
                previous_position[axis] = position[axis];
            }
            have_previous = true;
        }
    }
    // Walk the player through a square spiral of positions around where the
    // current event started, holding each one, so texture captures can reach
    // parts of a level the scripted input never plays to.
    // SOTE_DIAGNOSTIC_TELEPORT="<startVI>:<step>:<height>:<dwellVIs>:<cells>"
    if (const char* teleport = std::getenv("SOTE_DIAGNOSTIC_TELEPORT");
        teleport != nullptr && object >= 0x80000000U &&
        object < 0x80800000U) {
        static int start_vi = -1, dwell = 60, cells = 400;
        static float step = 400.0f, height = 0.0f;
        static int16_t origin_event = -1;
        static int origin_vi = -1;
        static float origin[3] = {};
        if (start_vi < 0) {
            std::sscanf(teleport, "%d:%f:%f:%d:%d",
                        &start_vi, &step, &height, &dwell, &cells);
            if (dwell < 1) dwell = 1;
        }
        const int16_t event = static_cast<int16_t>(
            read_guest_half(rdram, 0x8013CE0EU));
        if (controller_vi >= start_vi) {
            if (event != origin_event) {
                origin_event = event;
                origin_vi = controller_vi + 120;
                for (int axis = 0; axis < 3; ++axis) {
                    origin[axis] = read_guest_float(
                        rdram, object + 0x50U + axis * 4U);
                }
                std::printf(
                    "[sote][teleport] event=%d origin=%.1f,%.1f,%.1f\n",
                    event, origin[0], origin[1], origin[2]);
                std::fflush(stdout);
            }
            const int cell = (controller_vi - origin_vi) / dwell;
            if (controller_vi >= origin_vi && cell < cells) {
                // Square spiral: ring r holds 8r cells around the origin.
                int x = 0, z = 0;
                if (cell > 0) {
                    int ring = 1;
                    while ((2 * ring + 1) * (2 * ring + 1) <= cell) ++ring;
                    int k = cell - (2 * ring - 1) * (2 * ring - 1);
                    const int side = 2 * ring;
                    if (k < side) { x = ring; z = -ring + 1 + k; }
                    else if ((k -= side) < side) { x = ring - 1 - k; z = ring; }
                    else if ((k -= side) < side) { x = -ring; z = ring - 1 - k; }
                    else { k -= side; x = -ring + 1 + k; z = -ring; }
                }
                uint32_t bits;
                const float target[3] = {
                    origin[0] + x * step, origin[1] + height,
                    origin[2] + z * step};
                for (int axis = 0; axis < 3; ++axis) {
                    std::memcpy(&bits, &target[axis], sizeof(bits));
                    write_guest_word(rdram, object + 0x50U + axis * 4U, bits);
                }
                if ((controller_vi - origin_vi) % dwell == 0) {
                    std::printf(
                        "[sote][teleport] VI=%d event=%d cell=%d pos=%.1f,%.1f,%.1f\n",
                        controller_vi, event, cell,
                        target[0], target[1], target[2]);
                    std::fflush(stdout);
                }
            }
        }
    }
    // Place Dash on a specific moving train object while the game's own
    // controller and event scripts continue to run. This is a contained
    // trigger probe; it does not request a story event directly.
    // startVI:endVI:objectHex:offsetX:offsetY:offsetZ
    if (const char* target = std::getenv("SOTE_DIAGNOSTIC_FOLLOW_OBJECT");
        target != nullptr && object >= 0x80000000U &&
        object < 0x80800000U &&
        read_guest_half(rdram, 0x8013CE0EU) == 8U) {
        static bool parsed = false;
        static int start_vi = 0, end_vi = 0;
        static uint32_t target_object = 0;
        static float offset[3] = {};
        if (!parsed) {
            unsigned int address = 0;
            if (std::sscanf(target, "%d:%d:%x:%f:%f:%f",
                            &start_vi, &end_vi, &address,
                            &offset[0], &offset[1], &offset[2]) != 6 ||
                end_vi <= start_vi || address < 0x80000000U ||
                address >= 0x80800000U) {
                std::fprintf(stderr,
                    "[sote][follow-object] invalid diagnostic target\n");
                std::_Exit(EXIT_FAILURE);
            }
            target_object = address;
            parsed = true;
        }
        if (controller_vi >= start_vi && controller_vi < end_vi) {
            float destination[3] = {};
            bool valid = true;
            for (int axis = 0; axis < 3; ++axis) {
                destination[axis] = read_guest_float(
                    rdram, target_object + 0x50U + axis * 4U) + offset[axis];
                valid &= std::isfinite(destination[axis]);
            }
            if (valid) {
                for (int axis = 0; axis < 3; ++axis) {
                    uint32_t bits;
                    std::memcpy(&bits, &destination[axis], sizeof(bits));
                    write_guest_word(rdram, object + 0x50U + axis * 4U, bits);
                }
                if (controller_vi == start_vi || controller_vi % 300 == 0) {
                    std::printf("[sote][follow-object] VI=%d object=%08X "
                        "pos=%.2f,%.2f,%.2f\n", controller_vi,
                        target_object, destination[0], destination[1],
                        destination[2]);
                    std::fflush(stdout);
                }
            }
        }
    }
    if (std::getenv("SOTE_TRACE_PLAYER_STATE") != nullptr &&
        object >= 0x80000000U && object < 0x80800000U) {
        static int last_player_state_vi = -1;
        if (controller_vi != last_player_state_vi &&
            controller_vi % 15 == 0) {
            last_player_state_vi = controller_vi;
            std::printf(
                "[sote][player-state] VI=%d controller=%08X object=%08X "
                "buttons=%04X stick=%d,%d action=%u pos=%.3f,%.3f,%.3f "
                "velocity=%.3f health=%.1f flags=%08X event=%d\n",
                controller_vi,
                controller,
                object,
                current_scripted_buttons.load(std::memory_order_relaxed),
                static_cast<int>(
                    current_scripted_stick_x.load(std::memory_order_relaxed)),
                static_cast<int>(
                    current_scripted_stick_y.load(std::memory_order_relaxed)),
                action,
                read_guest_float(rdram, object + 0x50U),
                read_guest_float(rdram, object + 0x54U),
                read_guest_float(rdram, object + 0x58U),
                read_guest_float(rdram, object + 0x60U),
                read_guest_float(rdram, object + 0xB4U),
                read_guest_word(rdram, object + 0x74U),
                static_cast<int16_t>(
                    read_guest_half(rdram, 0x8013CE0EU)));
            std::fflush(stdout);
        }
    }
    if (life_loss_episode.active &&
        life_loss_episode.controller == controller) {
        const int vi = vi_count.load(std::memory_order_relaxed);
        const int16_t event = static_cast<int16_t>(
            read_guest_half(rdram, 0x8013CE0EU));
        const int previous_level =
            level_index_for_event(life_loss_episode.event);
        const int current_level = level_index_for_event(event);
        if (current_level < 0 || current_level != previous_level) {
            life_loss_episode.active = false;
        } else if (event != life_loss_episode.event) {
            // Multi-part levels replace their player object while advancing
            // between event records. Keep the old death episode latched so
            // the loading transition cannot spend another life.
            std::printf(
                "[sote][lives] carried death episode across level event "
                "controller=%08X object=%08X->%08X event=%d->%d VI=%d\n",
                controller,
                life_loss_episode.object,
                object,
                life_loss_episode.event,
                event,
                vi);
            std::fflush(stdout);
            life_loss_episode.object = object;
            life_loss_episode.event = event;
            life_loss_episode.normal_since_vi = -1;
        }
        if (life_loss_episode.active &&
            life_loss_episode.object == object &&
            action >= 4U && action <= 6U) {
            // Actions 4/5/6 are the observed failure transition. If normal
            // control persisted long enough before returning here, this is
            // a new death; otherwise it is another callback from the old
            // destroyed-player episode.
            if (life_loss_episode.normal_since_vi >= 0 &&
                vi - life_loss_episode.normal_since_vi >=
                    minimum_stable_respawn_vis) {
                std::printf(
                    "[sote][lives] rearmed before new failure "
                    "controller=%08X object=%08X action=%u VI=%d "
                    "normal_vis=%d event=%d\n",
                    controller,
                    object,
                    action,
                    vi,
                    vi - life_loss_episode.normal_since_vi,
                    event);
                std::fflush(stdout);
                life_loss_episode.active = false;
            } else {
                life_loss_episode.normal_since_vi = -1;
            }
        } else if (
            life_loss_episode.active &&
            life_loss_episode.object == object &&
            life_loss_episode.normal_since_vi < 0) {
            life_loss_episode.normal_since_vi = vi;
        } else if (
            life_loss_episode.active &&
            life_loss_episode.object == object &&
            vi - life_loss_episode.normal_since_vi >=
                minimum_stable_respawn_vis) {
            std::printf(
                "[sote][lives] rearmed after stable respawn "
                "controller=%08X object=%08X action=%u VI=%d "
                "normal_vis=%d event=%d\n",
                controller,
                object,
                action,
                vi,
                vi - life_loss_episode.normal_since_vi,
                event);
            std::fflush(stdout);
            life_loss_episode.active = false;
        }
    }
    constexpr uint32_t frame_delta_address = 0x8018E998U;
    const double frame_delta =
        read_guest_double(rdram, frame_delta_address);
    if (std::isfinite(frame_delta) &&
        frame_delta >= 0.0 &&
        frame_delta <= 0.1) {
        return;
    }

    // On-foot controllers can be invoked by the same scripted timeline
    // traversal that reaches the bike controller. The traversal temporarily
    // exposes an absolute timeline value through the global simulation-delta
    // slot. Consuming it here advances movement, animation, and the death
    // timer by thousands of seconds in one call.
    constexpr double nominal_delta = 0.02;
    uint64_t nominal_bits = 0;
    std::memcpy(&nominal_bits, &nominal_delta, sizeof(nominal_bits));
    write_guest_word(
        rdram,
        frame_delta_address,
        static_cast<uint32_t>(nominal_bits >> 32));
    write_guest_word(
        rdram,
        frame_delta_address + sizeof(uint32_t),
        static_cast<uint32_t>(nominal_bits));

    const uint32_t occurrence =
        player_invalid_delta_count.fetch_add(
            1, std::memory_order_relaxed) + 1;
    if (occurrence <= 8 || occurrence % 1000 == 0) {
        std::printf(
            "[sote][player] normalized timeline controller call "
            "controller=%08X object=%08X frame_delta=%.6f -> %.6f "
            "occurrence=%u at VI=%d event=%d\n",
            controller,
            object,
            frame_delta,
            nominal_delta,
            occurrence,
            vi_count.load(std::memory_order_relaxed),
            static_cast<int16_t>(
                read_guest_half(rdram, 0x8013CE0EU)));
        std::fflush(stdout);
    }
}

extern "C" double sote_sanitize_frame_delta(double delta) {
    if (std::isfinite(delta) &&
        (delta == -1.0 || (delta >= 0.0 && delta <= 0.1))) {
        return delta;
    }
    constexpr double nominal_delta = 0.02;
    const uint32_t occurrence =
        invalid_frame_delta_count.fetch_add(
            1, std::memory_order_relaxed) + 1;
    if (occurrence <= 8 || occurrence % 1000 == 0) {
        std::printf(
            "[sote][timing] rejected invalid frame delta %.6f; "
            "using %.6f occurrence=%u at VI=%d\n",
            delta,
            nominal_delta,
            occurrence,
            vi_count.load(std::memory_order_relaxed));
        std::fflush(stdout);
    }
    return nominal_delta;
}

extern "C" void sote_sanitize_global_frame_delta(uint8_t* rdram) {
    const int event = static_cast<int16_t>(read_guest_half(rdram, 0x8013CE0E));
    // Offscreen regression fixture for the Hoth walker introduction. Supply the
    // native empty-wave condition; let 8008C9BC start the cutaway itself.
    if (event == 3 && vi_count.load() >= 1350 && vi_count.load() < 1450 &&
        std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN")) {
        static bool seeded = false;
        const char* wave = std::getenv("SOTE_DIAGNOSTIC_HOTH_WAVE");
        if (!seeded && wave && (*wave == '2' || *wave == '3') && !wave[1]) {
            write_guest_word(rdram, 0x800E183CU, uint32_t(*wave - '2'));
            write_guest_word(rdram, 0x800E1840U, 0x40000000U);
            seeded = true;
        }
        if (seeded) write_guest_word(rdram, 0x800E1818U, 0);
    }
    sote::graphics_menu::observe_story_event(event);
    const int camera = static_cast<int32_t>(read_guest_word(rdram, 0x800D08A8));
    // Native vehicle renderers hide their exterior model in camera 4.
    // Other cameras include the level-entry flybys and must stay widescreen.
    const bool cockpit = camera == 4 &&
        (event == 3 || event == 6 || event == 29 || event == 30);
    sote::menu_renderer::set_cockpit_view(cockpit);
    if (std::getenv("SOTE_TRACE_COCKPIT")) {
        static int previous = -1;
        const int state = event * 32 + camera;
        if (state != previous) {
            std::printf("[sote][cockpit] VI=%d event=%d camera=%d pillarbox=%d\n",
                vi_count.load(), event, camera, cockpit);
            previous = state;
        }
    }
    sote_cheats_frame(rdram);
    constexpr uint32_t frame_delta_address = 0x8018E998U;
    const double frame_delta =
        read_guest_double(rdram, frame_delta_address);
    const double sanitized =
        std::getenv("SOTE_DIAGNOSTIC_FIXED_DELTA") != nullptr &&
        std::isfinite(frame_delta) && frame_delta >= 0.0 &&
        frame_delta <= 0.1
            ? 0.02 : sote_sanitize_frame_delta(frame_delta);
    if (sanitized == frame_delta) {
        return;
    }

    uint64_t sanitized_bits = 0;
    std::memcpy(
        &sanitized_bits, &sanitized, sizeof(sanitized_bits));
    write_guest_word(
        rdram,
        frame_delta_address,
        static_cast<uint32_t>(sanitized_bits >> 32));
    write_guest_word(
        rdram,
        frame_delta_address + sizeof(uint32_t),
        static_cast<uint32_t>(sanitized_bits));
}

extern "C" uint32_t sote_allow_life_loss(
    uint8_t* rdram,
    uint32_t source,
    uint32_t object,
    uint32_t action) {
    if (cheat_settings.infinite_lives) {
        return 0U;
    }
    constexpr int minimum_respawn_vis = 1800;
    const int vi = vi_count.load(std::memory_order_relaxed);
    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    const int32_t lives = static_cast<int32_t>(
        read_guest_word(rdram, 0x800E0EB0U));
    const bool valid_object =
        object >= 0x80000000U && object < 0x80800000U;
    const uint32_t object_field_70 =
        valid_object ? read_guest_word(rdram, object + 0x70U) : 0;
    const uint32_t object_field_e0 =
        valid_object ? read_guest_word(rdram, object + 0xE0U) : 0;
    const uint32_t object_field_230 =
        valid_object ? read_guest_word(rdram, object + 0x230U) : 0;
    const uint32_t object_field_234 =
        valid_object ? read_guest_word(rdram, object + 0x234U) : 0;
    uint32_t episode_controller = 0;
    switch (source) {
        case 0x8008C638U:
            episode_controller = 0x8008BF00U;
            break;
        case 0x8009724CU:
            episode_controller = 0x80096E14U;
            break;
        default:
            break;
    }
    const int elapsed_vis = vi - last_committed_life_loss_vi;
    const bool would_underflow = lives < 0;
    const bool repeated_death_episode =
        episode_controller != 0 &&
        life_loss_episode.active &&
        life_loss_episode.source == source &&
        life_loss_episode.object == object &&
        life_loss_episode.event == event;
    const bool duplicate_respawn_loss =
        episode_controller == 0 &&
        event == last_committed_life_loss_event &&
        elapsed_vis >= 0 &&
        elapsed_vis < minimum_respawn_vis;
    if (would_underflow ||
        repeated_death_episode ||
        duplicate_respawn_loss) {
        const uint32_t occurrence =
            duplicate_life_loss_suppression_count.fetch_add(
                1, std::memory_order_relaxed) + 1;
        if (occurrence <= 8 || occurrence % 1000 == 0) {
            std::printf(
                "[sote][lives] suppressed %s life loss source=%08X "
                "VI=%d elapsed_vis=%d event=%d lives=%d object=%08X "
                "action=%u "
                "f70=%08X fe0=%08X f230=%08X f234=%08X occurrence=%u\n",
                would_underflow
                    ? "underflow"
                    : repeated_death_episode
                        ? "episode"
                        : "duplicate",
                source,
                vi,
                elapsed_vis,
                event,
                lives,
                object,
                action,
                object_field_70,
                object_field_e0,
                object_field_230,
                object_field_234,
                occurrence);
            std::fflush(stdout);
        }
        return 0;
    }
    last_committed_life_loss_vi = vi;
    last_committed_life_loss_event = event;
    if (episode_controller != 0) {
        life_loss_episode.active = true;
        life_loss_episode.source = source;
        life_loss_episode.object = object;
        life_loss_episode.controller = episode_controller;
        life_loss_episode.death_action = action;
        life_loss_episode.event = event;
        life_loss_episode.normal_since_vi = -1;
    }
    const uint32_t occurrence =
        committed_life_loss_count.fetch_add(
            1, std::memory_order_relaxed) + 1;
    if (occurrence <= 16 || occurrence % 1000 == 0) {
        std::printf(
            "[sote][lives] committed life loss source=%08X VI=%d "
            "event=%d lives=%d object=%08X action=%u "
            "f70=%08X fe0=%08X "
            "f230=%08X f234=%08X occurrence=%u\n",
            source,
            vi,
            event,
            lives,
            object,
            action,
            object_field_70,
            object_field_e0,
            object_field_230,
            object_field_234,
            occurrence);
        std::fflush(stdout);
    }
    return 1;
}

extern "C" void sote_note_audio_negative_exponent(int32_t exponent) {
    const uint32_t occurrence =
        audio_negative_exponent_count.fetch_add(
            1, std::memory_order_relaxed) + 1;
    if (occurrence <= 8 || occurrence % 1000 == 0) {
        std::printf(
            "[sote][audio] repaired negative volume exponent=%d "
            "occurrence=%u at VI=%d\n",
            exponent,
            occurrence,
            vi_count.load(std::memory_order_relaxed));
        std::fflush(stdout);
    }
}

std::string read_guest_ascii_string(
    uint8_t* rdram,
    uint32_t address,
    size_t max_length = 256) {
    if (rdram == nullptr ||
        address < 0x80000000U ||
        address >= 0x80800000U) {
        return {};
    }

    std::string text;
    text.reserve(max_length);
    size_t printable_count = 0;
    for (size_t i = 0; i < max_length; ++i) {
        const uint32_t current_address = address + static_cast<uint32_t>(i);
        if (current_address >= 0x80800000U) {
            break;
        }
        const uint8_t byte = read_guest_byte(rdram, current_address);
        if (byte == 0) {
            break;
        }
        if (byte == '\n' || byte == '\r' || byte == '\t' ||
            (byte >= 0x20 && byte < 0x7F)) {
            text.push_back(static_cast<char>(byte));
            if (byte >= 0x20 && byte < 0x7F) {
                ++printable_count;
            }
        } else {
            return {};
        }
    }
    if (printable_count < 3) {
        return {};
    }
    return text;
}

bool is_guest_address(uint32_t address) {
    return address >= 0x80000000U && address < 0x80800000U;
}

bool text_matches_gall_droid_prompt(std::string_view text) {
    std::string lower_text{text};
    std::transform(
        lower_text.begin(),
        lower_text.end(),
        lower_text.begin(),
        [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
    return lower_text.find("dfob") != std::string::npos ||
        lower_text.find("watch the ship") != std::string::npos;
}

bool text_matches_droid_voice_candidate(std::string_view text) {
    std::string lower_text{text};
    std::transform(
        lower_text.begin(),
        lower_text.end(),
        lower_text.begin(),
        [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });

    return lower_text.find("dfob") != std::string::npos ||
        lower_text.find("watch the ship") != std::string::npos ||
        lower_text.find("boba fett") != std::string::npos ||
        lower_text.find("empire has destroyed") != std::string::npos ||
        lower_text.find("bay 3") != std::string::npos ||
        lower_text.find("fly us to the skyhook") != std::string::npos ||
        lower_text.find("xizor's fighters") != std::string::npos ||
        lower_text.find("gun turret") != std::string::npos;
}

std::string read_probable_message_text(
    uint8_t* rdram,
    uint32_t message_object) {
    if (!is_guest_address(message_object)) {
        return {};
    }

    std::string text = read_guest_ascii_string(rdram, message_object);
    if (!text.empty()) {
        return text;
    }

    constexpr std::array<uint32_t, 8> candidate_offsets{
        0x0U,
        0x4U,
        0x38U,
        0x3CU,
        0x60U,
        0x64U,
        0x98U,
        0xA0U,
    };
    for (const uint32_t offset : candidate_offsets) {
        const uint32_t pointer =
            read_guest_word(rdram, message_object + offset);
        text = read_guest_ascii_string(rdram, pointer);
        if (!text.empty()) {
            return text;
        }
    }

    return {};
}

std::string read_text_slot_buffer(uint8_t* rdram, uint32_t slot) {
    if (slot >= 80U) {
        return {};
    }

    const uint32_t text_table = read_guest_word(rdram, 0x8013CE30U);
    if (!is_guest_address(text_table)) {
        return {};
    }

    const uint32_t text_buffer =
        read_guest_word(rdram, text_table + slot * sizeof(uint32_t));
    return read_guest_ascii_string(rdram, text_buffer, 512);
}

void remember_droid_visual_candidate_object(uint32_t object) {
    if (!is_guest_address(object)) {
        return;
    }

    std::lock_guard lock{droid_candidate_mutex};
    for (uint32_t& candidate : droid_visual_candidate_objects) {
        if (candidate == object) {
            return;
        }
        if (candidate == 0) {
            candidate = object;
            return;
        }
    }
}

bool is_remembered_droid_visual_candidate_object(uint32_t object) {
    if (!is_guest_address(object)) {
        return false;
    }

    std::lock_guard lock{droid_candidate_mutex};
    for (const uint32_t candidate : droid_visual_candidate_objects) {
        if (candidate == object) {
            return true;
        }
    }
    return false;
}

void log_droid_candidate_state(
    uint8_t* rdram,
    const char* tag,
    uint32_t source,
    uint32_t object,
    uint32_t aux0,
    uint32_t aux1,
    uint32_t aux2) {
    const int vi = vi_count.load(std::memory_order_relaxed);
    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    const bool valid_object = is_guest_address(object);
    const uint32_t flags10 =
        valid_object ? read_guest_word(rdram, object + 0x10U) : 0U;
    const uint32_t flags68 =
        valid_object ? read_guest_half(rdram, object + 0x68U) : 0U;
    const uint32_t callback84 =
        valid_object ? read_guest_word(rdram, object + 0x84U) : 0U;
    const uint32_t linked98 =
        valid_object ? read_guest_word(rdram, object + 0x98U) : 0U;
    const uint32_t linked_a0 =
        valid_object ? read_guest_word(rdram, object + 0xA0U) : 0U;
    const std::string text = read_probable_message_text(rdram, object);

    std::printf(
        "[sote][droid-%s] source=%08X object=%08X aux0=%08X aux1=%08X "
        "aux2=%08X VI=%d event=%d flags10=%08X flags68=%04X cb84=%08X "
        "p98=%08X pA0=%08X text=\"%.96s\"\n",
        tag,
        source,
        object,
        aux0,
        aux1,
        aux2,
        vi,
        static_cast<int>(event),
        flags10,
        flags68,
        callback84,
        linked98,
        linked_a0,
        text.c_str());
    std::fflush(stdout);
}

extern "C" void sote_trace_droid_visual_candidate(
    uint8_t* rdram,
    uint32_t source,
    uint32_t message_key,
    uint32_t message_object,
    uint32_t aux) {
    if (std::getenv("SOTE_TRACE_DROID_VISUAL") == nullptr) {
        return;
    }

    const int vi = vi_count.load(std::memory_order_relaxed);
    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    const bool valid_object = is_guest_address(message_object);
    const uint32_t flags68 =
        valid_object ? read_guest_half(rdram, message_object + 0x68U) : 0U;
    const uint32_t callback84 =
        valid_object ? read_guest_word(rdram, message_object + 0x84U) : 0U;
    const uint32_t linked98 =
        valid_object ? read_guest_word(rdram, message_object + 0x98U) : 0U;
    const uint32_t linked_a0 =
        valid_object ? read_guest_word(rdram, message_object + 0xA0U) : 0U;
    const std::string text =
        read_probable_message_text(rdram, message_object);
    if (source == 0x8000C89CU) {
        remember_droid_visual_candidate_object(message_object);
        if (is_guest_address(aux)) {
            remember_droid_visual_candidate_object(read_guest_word(rdram, aux));
        }
    }

    std::printf(
        "[sote][droid-visual] source=%08X key=%u object=%08X aux=%08X "
        "VI=%d event=%d flags68=%04X cb84=%08X p98=%08X pA0=%08X "
        "text=\"%.96s\"\n",
        source,
        message_key,
        message_object,
        aux,
        vi,
        static_cast<int>(event),
        flags68,
        callback84,
        linked98,
        linked_a0,
        text.c_str());
    std::fflush(stdout);
}

extern "C" void sote_trace_droid_render_candidate(
    uint8_t* rdram,
    uint32_t source,
    uint32_t object,
    uint32_t aux0,
    uint32_t aux1,
    uint32_t aux2) {
    if (std::getenv("SOTE_TRACE_DROID_VISUAL") == nullptr) {
        return;
    }
    if (!is_remembered_droid_visual_candidate_object(object)) {
        return;
    }

    log_droid_candidate_state(
        rdram,
        "render",
        source,
        object,
        aux0,
        aux1,
        aux2);
}

extern "C" void sote_trace_text_draw_candidate(
    uint8_t* rdram,
    uint32_t display_list_pointer,
    uint32_t text_pointer,
    uint32_t caller) {
    if (std::getenv("SOTE_TRACE_DROID_VISUAL") == nullptr) {
        return;
    }

    const std::string text =
        read_guest_ascii_string(rdram, text_pointer, 512);
    if (!text_matches_droid_voice_candidate(text)) {
        return;
    }

    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    std::printf(
        "[sote][text-draw] dl=%08X text_pointer=%08X caller=%08X "
        "VI=%d event=%d text=\"%.160s\"\n",
        display_list_pointer,
        text_pointer,
        caller,
        vi_count.load(std::memory_order_relaxed),
        static_cast<int>(event),
        text.c_str());
    std::fflush(stdout);
}

extern "C" void sote_trace_text_stage_candidate(
    uint8_t* rdram,
    uint32_t source,
    uint32_t slot,
    uint32_t text_pointer,
    uint32_t aux0,
    uint32_t aux1) {
    if (std::getenv("SOTE_TRACE_DROID_VISUAL") == nullptr) {
        return;
    }

    const std::string text =
        read_guest_ascii_string(rdram, text_pointer, 512);
    if (!text_matches_droid_voice_candidate(text)) {
        return;
    }

    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));
    std::printf(
        "[sote][text-stage] source=%08X slot=%u text_pointer=%08X "
        "aux0=%08X aux1=%08X VI=%d event=%d text=\"%.160s\"\n",
        source,
        slot,
        text_pointer,
        aux0,
        aux1,
        vi_count.load(std::memory_order_relaxed),
        static_cast<int>(event),
        text.c_str());
    std::fflush(stdout);
}

extern "C" void sote_trace_text_slot_render_candidate(
    uint8_t* rdram,
    uint32_t source,
    uint32_t slot,
    uint32_t object,
    uint32_t slot_flags_pointer,
    uint32_t position_pointer) {
    if (std::getenv("SOTE_TRACE_DROID_VISUAL") == nullptr) {
        return;
    }

    const std::string text = read_text_slot_buffer(rdram, slot);
    if (!text_matches_droid_voice_candidate(text)) {
        return;
    }

    const bool valid_object = is_guest_address(object);
    const bool valid_position = is_guest_address(position_pointer);
    const bool valid_slot_flags = is_guest_address(slot_flags_pointer);
    const uint32_t object_flags =
        valid_object ? read_guest_half(rdram, object + 0x10U) : 0U;
    const int16_t object_x =
        valid_object ? static_cast<int16_t>(read_guest_half(rdram, object)) : 0;
    const int16_t object_y = valid_object
        ? static_cast<int16_t>(read_guest_half(rdram, object + 0x2U))
        : 0;
    const int16_t object_w = valid_object
        ? static_cast<int16_t>(read_guest_half(rdram, object + 0x4U))
        : 0;
    const int16_t object_h = valid_object
        ? static_cast<int16_t>(read_guest_half(rdram, object + 0x6U))
        : 0;
    const int16_t position_x = valid_position
        ? static_cast<int16_t>(read_guest_half(rdram, position_pointer))
        : 0;
    const int16_t position_y = valid_position
        ? static_cast<int16_t>(read_guest_half(rdram, position_pointer + 0x2U))
        : 0;
    const uint32_t slot_flags =
        valid_slot_flags ? read_guest_byte(rdram, slot_flags_pointer) : 0U;
    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));

    std::printf(
        "[sote][text-slot-render] source=%08X slot=%u object=%08X "
        "slot_flags=%02X object_flags=%04X pos=%d,%d rect=%d,%d,%d,%d "
        "VI=%d event=%d text=\"%.160s\"\n",
        source,
        slot,
        object,
        slot_flags,
        object_flags,
        position_x,
        position_y,
        object_x,
        object_y,
        object_w,
        object_h,
        vi_count.load(std::memory_order_relaxed),
        static_cast<int>(event),
        text.c_str());
    std::fflush(stdout);
}

extern "C" void sote_note_droid_text_buffer_draw(
    uint8_t* rdram,
    uint32_t source,
    uint32_t slot,
    uint32_t text_pointer,
    uint32_t position_pointer,
    uint32_t color_pointer) {
    const std::string text =
        read_guest_ascii_string(rdram, text_pointer, 512);
    const bool mapped_voice = sote::hd_audio::has_voice_for_text(text);
    const bool trace_visual =
        std::getenv("SOTE_TRACE_DROID_VISUAL") != nullptr;

    const bool valid_position = is_guest_address(position_pointer);
    const bool valid_color = is_guest_address(color_pointer);
    const int16_t position_x = valid_position
        ? static_cast<int16_t>(read_guest_half(rdram, position_pointer))
        : 0;
    const int16_t position_y = valid_position
        ? static_cast<int16_t>(read_guest_half(rdram, position_pointer + 0x2U))
        : 0;
    const uint32_t r = valid_color ? read_guest_byte(rdram, color_pointer) : 0U;
    const uint32_t g =
        valid_color ? read_guest_byte(rdram, color_pointer + 0x1U) : 0U;
    const uint32_t b =
        valid_color ? read_guest_byte(rdram, color_pointer + 0x2U) : 0U;
    const uint32_t a =
        valid_color ? read_guest_byte(rdram, color_pointer + 0x3U) : 0U;
    const int16_t event = static_cast<int16_t>(
        read_guest_half(rdram, 0x8013CE0EU));

    if (trace_visual) {
        std::printf(
            "[sote][droid-text-draw] source=%08X slot=%u "
            "text_pointer=%08X pos=%d,%d color=%02X,%02X,%02X,%02X "
            "VI=%d event=%d mapped=%d text=\"%.160s\"\n",
            source,
            slot,
            text_pointer,
            position_x,
            position_y,
            r,
            g,
            b,
            a,
            vi_count.load(std::memory_order_relaxed),
            static_cast<int>(event),
            mapped_voice ? 1 : 0,
            text.c_str());
        std::fflush(stdout);
    }

    sote::hd_audio::play_visible_voice(text,
            static_cast<uint64_t>(vi_count.load(std::memory_order_relaxed)),
            event, slot);
}

extern "C" void sote_hide_communicator_slot(uint32_t slot, int32_t x) {
    if (x == -1000) sote::hd_audio::stop_visible_voice(slot);
}

extern "C" uint32_t sote_play_hd_sound_request(
    uint8_t* rdram,
    int32_t sound_id) {
    (void)rdram;
    return sote::hd_audio::play_sound_id(sound_id);
}

extern "C" void sote_note_message_lookup(
    uint8_t* rdram,
    uint32_t message_key,
    uint32_t text_pointer,
    uint32_t caller) {
    const std::string text =
        read_guest_ascii_string(rdram, text_pointer);
    if (text.empty()) {
        return;
    }

    sote::hd_audio::note_message_text(message_key, text, caller);
    if (text_matches_gall_droid_prompt(text)) {
        gall_dfob_text_pointer.store(
            text_pointer,
            std::memory_order_relaxed);
        if (std::getenv("SOTE_TRACE_DROID_LOOKUP") != nullptr) {
            const int16_t event = static_cast<int16_t>(
                read_guest_half(rdram, 0x8013CE0EU));
            std::printf(
                "[sote][droid-lookup] key=%u text_pointer=%08X caller=%08X "
                "VI=%d event=%d text=\"%.80s\"\n",
                message_key,
                text_pointer,
                caller,
                vi_count.load(std::memory_order_relaxed),
                static_cast<int>(event),
                text.c_str());
            std::fflush(stdout);
        }
    }
}

extern "C" void sote_note_droid_overlay_message_activate(
    uint8_t* rdram,
    uint32_t message_table,
    uint32_t message_key,
    uint32_t text_pointer) {
    const std::string text =
        read_guest_ascii_string(rdram, text_pointer);
    const bool trace_prompt =
        std::getenv("SOTE_TRACE_DROID_PROMPT") != nullptr;
    if (trace_prompt || text_matches_gall_droid_prompt(text)) {
        std::printf(
            "[sote][hd-audio] droid overlay activate "
            "table=%08X key=%u text_pointer=%08X VI=%d text=\"%.80s\"\n",
            message_table,
            message_key,
            text_pointer,
            vi_count.load(std::memory_order_relaxed),
            text.c_str());
        std::fflush(stdout);
    }

    if (message_key == 0x17U && text_matches_gall_droid_prompt(text)) {
        gall_dfob_text_pointer.store(text_pointer, std::memory_order_relaxed);
    }
}

extern "C" void sote_note_droid_prompt_display(
    uint8_t* rdram,
    uint32_t source,
    uint32_t message_object) {
    const bool trace_prompt =
        std::getenv("SOTE_TRACE_DROID_PROMPT") != nullptr;
    if (!is_guest_address(message_object)) {
        if (trace_prompt) {
            std::printf(
                "[sote][hd-audio] droid prompt display invalid "
                "source=%08X message=%08X VI=%d\n",
                source,
                message_object,
                vi_count.load(std::memory_order_relaxed));
            std::fflush(stdout);
        }
        return;
    }

    std::string text = read_guest_ascii_string(rdram, message_object);
    if (text.empty()) {
        const uint32_t remembered_text =
            gall_dfob_text_pointer.load(std::memory_order_relaxed);
        const int16_t event = static_cast<int16_t>(
            read_guest_half(rdram, 0x8013CE0EU));
        const bool gall_display_site =
            source == 0x8005B244U || source == 0x8005B270U;
        if (!gall_display_site ||
            remembered_text == 0 ||
            !event_matches_level(4, event)) {
            return;
        }
        text = read_guest_ascii_string(rdram, remembered_text);
    }

    if (trace_prompt) {
        std::printf(
            "[sote][hd-audio] droid prompt display "
            "source=%08X message=%08X VI=%d text=\"%.80s\"\n",
            source,
            message_object,
            vi_count.load(std::memory_order_relaxed),
            text.c_str());
        std::fflush(stdout);
    }

}

extern "C" void sote_note_bike_life_loss(
    uint8_t* rdram,
    uint32_t source) {
    const int32_t lives = static_cast<int32_t>(
        read_guest_word(rdram, 0x800E0EB0U));
    const int32_t stage = static_cast<int32_t>(
        read_guest_word(rdram, 0x800DD340U));
    const int32_t result = static_cast<int32_t>(
        read_guest_word(rdram, 0x800DD2B0U));
    const float stage_timer =
        read_guest_float(rdram, 0x800DD344U);
    const double frame_delta =
        read_guest_double(rdram, 0x8018E998U);
    std::printf(
        "[sote][bike] LIFE-LOSS PATH at VI=%d: source=%s "
        "lives_before=%d stage=%d stage_timer=%.3f result=%d "
        "frame_delta=%.6f\n",
        vi_count.load(std::memory_order_relaxed),
        source == 1
            ? "bike collision/out-of-bounds"
            : "mission timer expired",
        lives,
        stage,
        stage_timer,
        result,
        frame_delta);
    std::fflush(stdout);
}

extern "C" void sote_note_motion_loop_guard(
    uint8_t* rdram,
    uint32_t object) {
    const uint32_t occurrence =
        motion_loop_guard_count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (occurrence > 8 && occurrence % 1000 != 0) {
        return;
    }
    const int16_t state = static_cast<int16_t>(
        read_guest_half(rdram, object + 0xA0U));
    const int16_t keyframe = static_cast<int16_t>(
        read_guest_half(rdram, object + 0xA2U));
    const float velocity = read_guest_float(rdram, object + 0xA8U);
    const bool repaired =
        (state == 2 || state == 3) && velocity == 0.0F;
    if (repaired) {
        // Zero velocity legitimately dispatches immediate script keyframes.
        // Only stop after the bounded loop has demonstrated a cycle; a
        // complete finite sequence has at most 16 keyframes.
        write_guest_half(rdram, object + 0xA0U, 0);
    }
    std::printf(
        "[sote][effects] bounded stalled motion transition at VI=%d "
        "occurrence=%u object=%08X type=%d flags=%08X state=%d "
        "keyframe=%d velocity=%.6f position=%.6f previous=%.6f repaired=%d "
        "kf0={%.6f,%.6f,%08X} kf1={%.6f,%.6f,%08X} "
        "kf2={%.6f,%.6f,%08X}\n",
        vi_count.load(std::memory_order_relaxed),
        occurrence,
        object,
        static_cast<int16_t>(read_guest_half(rdram, object + 0x68U)),
        read_guest_word(rdram, object + 0xA4U),
        state,
        keyframe,
        velocity,
        read_guest_float(rdram, object + 0xACU),
        read_guest_float(rdram, object + 0xB0U),
        repaired ? 1 : 0,
        read_guest_float(rdram, object + 0xB8U),
        read_guest_float(rdram, object + 0xBCU),
        read_guest_word(rdram, object + 0xC0U),
        read_guest_float(rdram, object + 0xC4U),
        read_guest_float(rdram, object + 0xC8U),
        read_guest_word(rdram, object + 0xCCU),
        read_guest_float(rdram, object + 0xD0U),
        read_guest_float(rdram, object + 0xD4U),
        read_guest_word(rdram, object + 0xD8U));
    std::fflush(stdout);
}

int main(int argc, char** argv) {
#ifdef _WIN32
    SetUnhandledExceptionFilter(report_unhandled_exception);
    SetProcessDpiAwarenessContext(
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif

    runtime_directory = get_executable_directory();
    sote::graphics_menu::initialize(runtime_directory);
    sote::controls_menu::initialize(runtime_directory);
    sote::control_bindings::initialize(runtime_directory);
    sote::menu_skin::initialize(runtime_directory);
    sote::hd_music::initialize(runtime_directory);
    sote::hd_audio::initialize(runtime_directory);
    sote::san_movies::initialize(runtime_directory);
    const std::filesystem::path packaged_rom =
        runtime_directory / "sote.us.v1.2.z64";
    const std::filesystem::path named_rom =
        runtime_directory /
        "Star Wars - Shadows of the Empire (U) (V1.2) [!].z64";
    // What a No-Intro set names the same cartridge dump.
    const std::filesystem::path nointro_rom =
        runtime_directory /
        "Star Wars - Shadows of the Empire (USA) (Rev 2).z64";
    portable_layout =
        std::filesystem::is_regular_file(runtime_directory / "main.bin") ||
        std::filesystem::is_regular_file(runtime_directory / "rt64.json") ||
        std::filesystem::is_regular_file(runtime_directory / "CONTROLS_MODERN.INI") ||
        std::filesystem::is_regular_file(packaged_rom) ||
        std::filesystem::is_regular_file(named_rom) ||
        std::filesystem::is_regular_file(nointro_rom);
    std::filesystem::path rom_path;
    if (std::filesystem::is_regular_file(packaged_rom)) {
        rom_path = packaged_rom;
    } else if (std::filesystem::is_regular_file(named_rom)) {
        rom_path = named_rom;
    } else if (std::filesystem::is_regular_file(nointro_rom)) {
        rom_path = nointro_rom;
    } else {
        rom_path = std::filesystem::current_path() /
            "Star Wars - Shadows of the Empire (U) (V1.2) [!].z64";
    }
    for (int i = 1; i < argc; ++i) {
        if (std::string_view{argv[i]} == "--headless-smoke") {
            smoke_test = true;
        } else if (std::string_view{argv[i]} == "--frontend-smoke") {
            frontend_smoke_test = true;
        } else if (std::string_view{argv[i]} == "--muted") {
            muted_output = true;
        } else {
            rom_path = std::filesystem::path{argv[i]};
        }
    }
    if (portable_layout &&
        ((!smoke_test && !frontend_smoke_test) ||
         std::getenv("SOTE_FORCE_FILE_LOG") != nullptr)) {
        initialize_persistent_logging();
    }
    std::jthread diagnostic_watchdog([](std::stop_token stop) {
        while (!stop.stop_requested()) {
            log_diagnostic_progress();
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    });
    if (const char* limit = std::getenv("SOTE_SMOKE_VIS")) {
        const int parsed = std::atoi(limit);
        if (parsed > 0) {
            smoke_vi_limit = parsed;
        }
    }
    if (const char* observation_start =
            std::getenv("SOTE_SMOKE_OBSERVATION_START_VI")) {
        const int parsed = std::atoi(observation_start);
        if (parsed > 0) {
            smoke_observation_start_vi = parsed;
        }
    }
    if (const char* expected_index =
            std::getenv("SOTE_EXPECT_LEVEL_INDEX")) {
        smoke_expected_level_index = std::atoi(expected_index);
    }
    if (const char* expected_name =
            std::getenv("SOTE_EXPECT_LEVEL_NAME")) {
        smoke_expected_level_name = expected_name;
    }
    smoke_refill_lives =
        std::getenv("SOTE_SMOKE_REFILL_LIVES") != nullptr;
    smoke_expect_natural_game_over =
        std::getenv("SOTE_EXPECT_NATURAL_GAME_OVER") != nullptr;
    if (const char* input_script = std::getenv("SOTE_INPUT_SCRIPT")) {
        parse_scripted_input(input_script);
    }
    sote::frontend::set_physical_input_enabled(
        (!smoke_test &&
         std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") == nullptr) ||
        (std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") != nullptr &&
         (std::getenv("SOTE_DIAGNOSTIC_PHYSICAL_PAD") != nullptr ||
          std::getenv("SOTE_DIAGNOSTIC_PHYSICAL_MOUSE") != nullptr ||
          std::getenv("SOTE_DIAGNOSTIC_PHYSICAL_KEYS") != nullptr)));
    sote::frontend::set_audio_enabled(!muted_output);
    if (muted_output) {
        std::printf("[sote] audio output muted\n");
        std::fflush(stdout);
    }
    if (!smoke_test && !sote::frontend::initialize()) {
        std::fprintf(
            stderr,
            "[sote] frontend devices unavailable; continuing without audio\n");
    }

    register_overlays();
    const char* diagnostic_config =
        std::getenv("SOTE_DIAGNOSTIC_CONFIG_PATH");
    const std::filesystem::path config_path =
        diagnostic_config != nullptr && diagnostic_config[0] != '\0'
            ? std::filesystem::path{diagnostic_config}
            : portable_layout
                ? runtime_directory
                : std::filesystem::current_path() / "out" / "config";
    std::filesystem::create_directories(config_path);
    recomp::register_config_path(config_path);
    if (portable_layout) {
        std::printf(
            "[sote] portable layout: %s%s\n",
            runtime_directory.string().c_str(),
            persistent_logging
                ? " (persistent logging enabled)"
                : "");
        std::fflush(stdout);
    }

    recomp::GameEntry game{};
    // Canonical No-Intro dump: Star Wars - Shadows of the Empire (USA)
    // (Rev 2), 12,582,912 bytes, CRC32 E8727549,
    // SHA-256 e7085e01...42c. This is what a correct cartridge dump is.
    game.rom_hash = 0x6956D19EF40EAF58ULL;
    // A copy circulated in a widely mirrored ROM pack differs from the
    // canonical dump by exactly one byte, at ROM offset 0x3B7B6E (0x00
    // there, 0x01 in the real dump). That byte lies outside both
    // recompiled code sections (.boot 0x1000-0x1F30 and .main
    // 0xC00000-0xCEC880), outside the global texture pool and banks, and
    // outside all 32 packed data segments; extracting every texture and
    // decompressing every segment from both dumps yields byte-identical
    // output. It runs identically, so accept it rather than sending
    // people hunting for a dump that was never released.
    game.alternate_rom_hashes = { 0x8F6A90EF92C8B1E2ULL };
    game.internal_name = "Shadow of the Empire";
    game.game_id = u8"sote.us.v1.2";
    game.save_type = recomp::SaveType::Eep4k;
    game.is_enabled = true;
    game.has_compressed_code = false;
    game.entrypoint_address = static_cast<gpr>(
        static_cast<int32_t>(0x80000400U));
    game.entrypoint = retail_entrypoint;
    game.thread_create_callback = on_thread_create;
    game.on_init_callback = on_init;
    if (!recomp::register_game(game)) {
        std::fprintf(stderr, "[sote] failed to register game\n");
        return EXIT_FAILURE;
    }

    std::u8string game_id = game.game_id;
    const recomp::RomValidationError validation =
        recomp::select_rom(rom_path, game_id);
    if (validation != recomp::RomValidationError::Good) {
        std::fprintf(
            stderr,
            "[sote] ROM validation failed (%d): %s\n",
            static_cast<int>(validation),
            rom_path.string().c_str());
        return EXIT_FAILURE;
    }
    std::printf(
        "[sote] ROM validated: %s\n",
        rom_path.string().c_str());
    selected_rom_path = rom_path;

    // RT64 device/swap-chain creation can outlast the first VI interval. Give
    // the VI thread time to seed its dummy mode before marking the game
    // started; otherwise it can observe a null mode in the brief interval
    // before the game's first osViSetMode call.
    const int start_delay_ms = smoke_test ? 100 : 1000;
    std::thread starter([game_id, start_delay_ms] {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(start_delay_ms));
        recomp::start_game(game_id);
    });

    if (smoke_test || frontend_smoke_test) {
        const int watchdog_seconds =
            std::max(60, smoke_vi_limit / 60 + 60);
        std::thread watchdog([watchdog_seconds] {
            std::this_thread::sleep_for(
                std::chrono::seconds(watchdog_seconds));
            std::fprintf(
                stderr,
                "[sote] smoke watchdog: VI=%d threads=%d display_lists=%d\n",
                vi_count.load(),
                thread_count.load(),
                display_list_count.load());
            std::fflush(nullptr);
            std::_Exit(EXIT_FAILURE);
        });
        watchdog.detach();
    }

    recomp::Configuration config{};
    config.project_version = {0, 1, 0, "-bringup"};
    config.rsp_callbacks.get_rsp_microcode = get_rsp_microcode;
    config.renderer_callbacks.create_render_context = create_renderer;
    config.audio_callbacks.queue_samples = sote::frontend::queue_samples;
    config.audio_callbacks.get_frames_remaining =
        sote::frontend::get_frames_remaining;
    config.audio_callbacks.set_frequency = sote::frontend::set_frequency;
    config.input_callbacks.poll_input = sote::frontend::poll_input;
    config.input_callbacks.get_input = sote::frontend::get_input;
    config.input_callbacks.set_rumble = sote::frontend::set_rumble;
    config.input_callbacks.get_connected_device_info =
        sote::frontend::get_connected_device_info;
    config.gfx_callbacks.create_window = create_window;
    config.gfx_callbacks.update_gfx = update_gfx;
    config.events_callbacks.vi_callback = on_vi;
    config.error_handling_callbacks.message_box = message_box;

    recomp::start(config);
    starter.join();
    // Release the window only after the render thread has retired its surface.
#ifdef _WIN32
    if (graphics_window) DestroyWindow(graphics_window);
#else
    if (graphics_window) SDL_DestroyWindow(graphics_window);
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_QuitSubSystem(SDL_INIT_VIDEO);
#endif
    sote::frontend::shutdown();
    std::puts("[sote] shutdown complete");
    return EXIT_SUCCESS;
}

extern "C" void sote_outrider_object(uint8_t*, uint32_t object) {
    outrider_object.store(object, std::memory_order_relaxed);
    outrider_object_vi.store(vi_count.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
}

extern "C" void sote_before_story_load(uint8_t* rdram, uint32_t event, uint32_t caller) {
    sote::first_person_blaster::animation.update(0, 0);
    // A restart or save load can reuse both the event number and the actor address.
    cheat_state = {};
    cheat_on_foot_actor = 0;
    cheat_on_foot_vi = -100000;
    cheat_ini_seen = false;
    cheat_last_check_vi = -100000;
    const int previous=read_guest_half(rdram,0x8013CE0EU);
    hoth_boot_comic_deferred = false;
    const char* movie = nullptr;
    if (previous == 2 && event == 3) {
        // Event 2 also hosts the title's attract loop. Only the level
        // selection screen (mode 2) can commit a Hoth mission start.
        const int16_t override_mode = static_cast<int16_t>(read_guest_half(rdram, 0x800DD744U));
        const int mode = override_mode >= 0 ? override_mode : read_guest_half(rdram, 0x800DD748U);
        if (mode == 2) movie = "L01INTRO.SAN";
    } else if (event == 6 && previous != 6) {
        movie = "L03INTRO.SAN";
    }
    if (movie && sote::graphics_menu::pc_cutscenes_enabled() &&
        sote::san_movies::play_movie(movie)) {
        const auto frame=game_frame_count.load();
        std::printf("[sote][san] pre-load movie=%s from=%d to=%u VI=%d frame=%llu\n",
            movie,previous,event,vi_count.load(),static_cast<unsigned long long>(frame));
        // The guest has not loaded the destination level. VI/audio/rendering
        // remain live for playback and skip, while this guest thread waits.
        std::unique_lock lock(game_frame_mutex);
        while (sote::san_movies::playback_active()) {
            if (ultramodern::is_quitting()) throw ultramodern::thread_terminated{};
            game_frame_cv.wait_for(lock,std::chrono::milliseconds(16));
        }
        std::printf("[sote][san] pre-load finished to=%u VI=%d frame=%llu frozen=%d\n",
            event,vi_count.load(),static_cast<unsigned long long>(game_frame_count.load()),
            frame==game_frame_count.load());
        std::fflush(stdout);
    }
    if (std::getenv("SOTE_TRACE_STORY_LOAD")) {
        std::printf("[sote][story-load] event=%u caller=%08X VI=%d current=%u header=%08X/%08X\n",
            event, caller, vi_count.load(std::memory_order_relaxed),
            read_guest_half(rdram, 0x8013CE0EU), read_guest_word(rdram, 0x80196954U), read_guest_word(rdram, 0x80196958U));
        std::fflush(stdout);
    }
}

extern "C" int sote_intro_story_sprite(uint8_t* rdram, uint32_t sprite) {
    const int event = read_guest_half(rdram, 0x8013CE0EU);
    if (std::getenv("SOTE_DIAGNOSTIC_OFFSCREEN") && is_guest_address(sprite) &&
        ((event == 3 && std::getenv("SOTE_TRACE_COCKPIT_SPRITES") && read_guest_word(rdram, 0x800D08A8) == 4) ||
         (event == 7 && std::getenv("SOTE_TRACE_STORY_SPRITES")))) {
        static std::unordered_set<uint32_t> seen;
        if (seen.insert(sprite).second) {
            std::printf("[sote][scene-sprite] event=%d VI=%d sprite=%08X xy=%d,%d size=%u,%u scale=%.3f,%.3f\n",
                event, vi_count.load(), sprite, static_cast<int16_t>(read_guest_half(rdram,sprite)),
                static_cast<int16_t>(read_guest_half(rdram,sprite+2)),
                read_guest_half(rdram,sprite+4), read_guest_half(rdram,sprite+6),
                read_guest_float(rdram,sprite+8),read_guest_float(rdram,sprite+12));
            std::fflush(stdout);
        }
    }
    if (event != 0 && event != 7) return 0;
    if (event == 0 && hoth_boot_comic_deferred) return 1;
    const uint32_t table = read_guest_word(rdram, 0x8013CE2CU);
    if (!is_guest_address(table) || !is_guest_address(sprite)) return 0;
    // The title intro's background is slot 4; Part II uses a different
    // slot. Its first 160x240 background draw follows the native crawl.
    if ((event == 0 && sprite != read_guest_word(rdram, table + 4U * 4U)) ||
        read_guest_half(rdram, sprite + 4U) != 160 ||
        read_guest_half(rdram, sprite + 6U) != 240) return 0;
    static int noted = -1;
    if (noted != event) {
        noted = event;
        std::printf("[sote][san] story background event=%d VI=%d sprite=%08X\n",
            event, vi_count.load(std::memory_order_relaxed), sprite);
        std::fflush(stdout);
    }
    if (!sote::graphics_menu::pc_cutscenes_enabled() ||
        san_intro_story_attempted.exchange(true, std::memory_order_relaxed)) return 0;
    if (event == 0) {
        // Preserve the native Part I crawl. Skip its following comic only if
        // the player's copy of the Hoth film can supply a real opening frame.
        if (!sote::san_movies::can_play_movie("L01INTRO.SAN")) return 0;
        hoth_boot_comic_deferred = true;
        san_intro_story_pending.store(event, std::memory_order_relaxed);
        std::printf("[sote][san] Hoth comic deferred until level selection\n");
        return 1;
    }
    const char* movie = "L04INTRO.SAN";
    if (!sote::san_movies::play_movie(movie)) return 0;
    san_intro_story_pending.store(event, std::memory_order_relaxed);
    std::printf("[sote][san] event=%d comic replaced with %s after native crawl\n", event, movie);
    std::fflush(stdout);
    return 1;
}
