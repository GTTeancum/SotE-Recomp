#define HLSL_CPU

#include "rt64_renderer.hpp"
#include "graphics_menu.hpp"
#include "menu_renderer.hpp"
#include "san_movies.hpp"
#include <mutex>
#include <set>
#include "texture_rice.hpp"
#include "texture_slots.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <unknwn.h>
#include <objidl.h>
#include <oleauto.h>
#endif

#include "gbi/rt64_gbi_f3d.h"
#include "gbi/rt64_gbi_f3dwave.h"
#include "gbi/rt64_gbi_rdp.h"
#include "hle/rt64_application.h"
#include "hle/rt64_state.h"
#include "render/rt64_texture_cache.h"
#include "render/rt64_shader_library.h"

#include "ultramodern/config.hpp"
#include "ultramodern/ultramodern.hpp"

extern std::atomic<int> display_list_count;

namespace {

// RT64's HLE core interface includes storage for hardware that the modern
// runtime already schedules. These registers only provide the backing expected
// by RT64; live VI state is bridged from ultramodern below.
uint8_t dmem[0x1000]{};
uint8_t imem[0x1000]{};

uint32_t mi_intr = 0;
uint32_t dpc_start = 0;
uint32_t dpc_end = 0;
uint32_t dpc_current = 0;
uint32_t dpc_status = 0;
uint32_t dpc_clock = 0;
uint32_t dpc_bufbusy = 0;
uint32_t dpc_pipebusy = 0;
uint32_t dpc_tmem = 0;

void check_interrupts() {}

void append_texture_pack_directory(
    std::vector<RT64::ReplacementDirectory>& replacement_directories,
    const std::filesystem::path& directory) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(directory, ec)) {
        replacement_directories.emplace_back(directory);
        return;
    }

    if (!std::filesystem::is_directory(directory, ec)) {
        return;
    }

    if (std::filesystem::is_regular_file(directory / "rt64.json", ec)) {
        replacement_directories.emplace_back(directory);
    }

    std::vector<std::filesystem::path> child_pack_directories;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (ec) {
            break;
        }

        const std::filesystem::path child = entry.path();
        if (entry.is_directory(ec) &&
            std::filesystem::is_regular_file(child / "rt64.json", ec)) {
            child_pack_directories.emplace_back(child);
        }
    }

    std::sort(child_pack_directories.begin(), child_pack_directories.end());
    for (const auto& child : child_pack_directories) {
        replacement_directories.emplace_back(child);
    }
}

std::vector<RT64::ReplacementDirectory> discover_texture_pack_directories(
    const std::filesystem::path& texture_pack_path) {
    std::vector<RT64::ReplacementDirectory> replacement_directories;
    append_texture_pack_directory(replacement_directories, texture_pack_path);
    return replacement_directories;
}

std::vector<RT64::ReplacementDirectory> discover_texture_pack_directories(
    const char* texture_pack_path) {
    std::vector<RT64::ReplacementDirectory> replacement_directories;
    if ((texture_pack_path == nullptr) || (texture_pack_path[0] == '\0')) {
        return replacement_directories;
    }

    const std::string path_list = texture_pack_path;
    size_t start = 0;
    while (start <= path_list.size()) {
        const size_t end = path_list.find(';', start);
        const std::string entry = path_list.substr(
            start,
            (end == std::string::npos) ? std::string::npos : end - start);
        if (!entry.empty()) {
            append_texture_pack_directory(
                replacement_directories,
                std::filesystem::u8path(entry));
        }

        if (end == std::string::npos) {
            break;
        }

        start = end + 1;
    }

    return replacement_directories;
}

ultramodern::renderer::SetupResult map_setup_result(
    RT64::Application::SetupResult result) {
    using SetupResult = ultramodern::renderer::SetupResult;
    switch (result) {
        case RT64::Application::SetupResult::Success:
            return SetupResult::Success;
        case RT64::Application::SetupResult::DynamicLibrariesNotFound:
            return SetupResult::DynamicLibrariesNotFound;
        case RT64::Application::SetupResult::InvalidGraphicsAPI:
            return SetupResult::InvalidGraphicsAPI;
        case RT64::Application::SetupResult::GraphicsAPINotFound:
            return SetupResult::GraphicsAPINotFound;
        case RT64::Application::SetupResult::GraphicsDeviceNotFound:
            return SetupResult::GraphicsDeviceNotFound;
    }
    return SetupResult::GraphicsDeviceNotFound;
}

ultramodern::renderer::GraphicsApi map_graphics_api(
    RT64::UserConfiguration::GraphicsAPI api) {
    using GraphicsApi = ultramodern::renderer::GraphicsApi;
    switch (api) {
        case RT64::UserConfiguration::GraphicsAPI::D3D12:
            return GraphicsApi::D3D12;
        case RT64::UserConfiguration::GraphicsAPI::Vulkan:
            return GraphicsApi::Vulkan;
        case RT64::UserConfiguration::GraphicsAPI::Metal:
            return GraphicsApi::Metal;
        case RT64::UserConfiguration::GraphicsAPI::Automatic:
        default:
            return GraphicsApi::Auto;
    }
}

class RT64Renderer final : public ultramodern::renderer::RendererContext {
public:
    RT64Renderer(
        uint8_t* rdram,
        ultramodern::renderer::WindowHandle window_handle,
        bool developer_mode,
        const std::filesystem::path& data_directory)
        : texture_data_directory(data_directory) {
        static uint8_t dummy_rom_header[0x40]{};

        RT64::Application::Core core{};
#ifdef _WIN32
        core.window = window_handle.window;
#else
        core.window = window_handle;
#endif
        core.checkInterrupts = check_interrupts;
        core.HEADER = dummy_rom_header;
        core.RDRAM = rdram;
        core.DMEM = dmem;
        core.IMEM = imem;
        core.MI_INTR_REG = &mi_intr;
        core.DPC_START_REG = &dpc_start;
        core.DPC_END_REG = &dpc_end;
        core.DPC_CURRENT_REG = &dpc_current;
        core.DPC_STATUS_REG = &dpc_status;
        core.DPC_CLOCK_REG = &dpc_clock;
        core.DPC_BUFBUSY_REG = &dpc_bufbusy;
        core.DPC_PIPEBUSY_REG = &dpc_pipebusy;
        core.DPC_TMEM_REG = &dpc_tmem;

        auto* vi = ultramodern::renderer::get_vi_regs();
        core.VI_STATUS_REG = &vi->VI_STATUS_REG;
        core.VI_ORIGIN_REG = &vi->VI_ORIGIN_REG;
        core.VI_WIDTH_REG = &vi->VI_WIDTH_REG;
        core.VI_INTR_REG = &vi->VI_INTR_REG;
        core.VI_V_CURRENT_LINE_REG = &vi->VI_V_CURRENT_LINE_REG;
        core.VI_TIMING_REG = &vi->VI_TIMING_REG;
        core.VI_V_SYNC_REG = &vi->VI_V_SYNC_REG;
        core.VI_H_SYNC_REG = &vi->VI_H_SYNC_REG;
        core.VI_LEAP_REG = &vi->VI_LEAP_REG;
        core.VI_H_START_REG = &vi->VI_H_START_REG;
        core.VI_V_START_REG = &vi->VI_V_START_REG;
        core.VI_V_BURST_REG = &vi->VI_V_BURST_REG;
        core.VI_X_SCALE_REG = &vi->VI_X_SCALE_REG;
        core.VI_Y_SCALE_REG = &vi->VI_Y_SCALE_REG;

        RT64::ApplicationConfiguration config{};
        config.appId = "sote-recomp";
        config.dataPath = data_directory;
        config.detectDataPath = false;
        config.useConfigurationFile =
            std::getenv("SOTE_DIAGNOSTIC_LEGACY_GRAPHICS") == nullptr;

        app = std::make_unique<RT64::Application>(core, config);
        app->emulatorConfig.dither.postBlendNoise = false;
        app->emulatorConfig.dither.postBlendNoiseNegative = false;
        app->userConfig.graphicsAPI =
            RT64::UserConfiguration::GraphicsAPI::Vulkan;
        app->userConfig.resolution =
            RT64::UserConfiguration::Resolution::WindowIntegerScale;
        app->userConfig.resolutionMultiplier = 4;
        app->userConfig.downsampleMultiplier = 1;
        app->userConfig.aspectRatio =
            RT64::UserConfiguration::AspectRatio::Expand;
        app->userConfig.extAspectRatio =
            RT64::UserConfiguration::AspectRatio::Expand;
        app->userConfig.antialiasing =
            RT64::UserConfiguration::Antialiasing::MSAA4X;
        app->userConfig.filtering =
            RT64::UserConfiguration::Filtering::Linear;
        app->userConfig.threePointFiltering = false;
        app->userConfig.upscale2D =
            RT64::UserConfiguration::Upscale2D::Original;
        app->userConfig.refreshRate =
            RT64::UserConfiguration::RefreshRate::Original;
        app->userConfig.internalColorFormat =
            RT64::UserConfiguration::InternalColorFormat::Automatic;
        app->userConfig.displayBuffering =
            RT64::UserConfiguration::DisplayBuffering::Triple;
        app->userConfig.developerMode = developer_mode;
        if (std::getenv("SOTE_DIAGNOSTIC_LEGACY_GRAPHICS") != nullptr) {
            app->userConfig.aspectRatio =
                RT64::UserConfiguration::AspectRatio::Original;
            app->userConfig.extAspectRatio =
                RT64::UserConfiguration::AspectRatio::Original;
            app->userConfig.antialiasing =
                RT64::UserConfiguration::Antialiasing::None;
        }

        // Keep the user's normal settings on disk. Compatibility is an
        // effective runtime profile, so disabling it can restore those values.
        app->loadConfiguration();
        const auto vulkan_default_marker =
            data_directory / "vulkan-default-v1.applied";
        std::error_code migration_error;
        const bool migrate_graphics_api = !std::filesystem::is_regular_file(
            vulkan_default_marker, migration_error);
        // The first upgraded launch overrides saved API choices too. Later
        // explicit choices remain authoritative; Automatic defaults to Vulkan.
        if (migrate_graphics_api || app->userConfig.graphicsAPI ==
                RT64::UserConfiguration::GraphicsAPI::Automatic) {
            std::printf("[sote][graphics-default] %s: selecting Vulkan (previous=%d)\n",
                migrate_graphics_api ? "first-run migration" : "Automatic",
                static_cast<int>(app->userConfig.graphicsAPI));
            app->userConfig.graphicsAPI =
                RT64::UserConfiguration::GraphicsAPI::Vulkan;
        }
        normal_config = app->userConfig;
        // 0.9.9 saved Manual/60 frame interpolation, which drops geometry and
        // starfields in SotE (issue #42). Always present at the original rate.
        normal_config.refreshRate = RT64::UserConfiguration::RefreshRate::Original;
        compatibility_active = sote::graphics_menu::compatibility_enabled();
        apply_compatibility_profile();
        const bool use_configuration_file = app->appConfig.useConfigurationFile;
        app->appConfig.useConfigurationFile = false; // Already loaded above.
        sote::menu_renderer::install();
#ifdef _WIN32
        setup_result = map_setup_result(app->setup(window_handle.thread_id));
#else
        setup_result = map_setup_result(app->setup(0));
#endif
        app->appConfig.useConfigurationFile = use_configuration_file;
        chosen_api = map_graphics_api(app->chosenGraphicsAPI);
        if (setup_result != ultramodern::renderer::SetupResult::Success) {
            std::fprintf(
                stderr,
                "[sote] RT64 setup failed: result=%d api=%d\n",
                static_cast<int>(setup_result),
                static_cast<int>(chosen_api));
            app.reset();
            return;
        }

        if (!compatibility_active) normal_config.antialiasing = app->userConfig.antialiasing;
        if (save_normal_configuration() && migrate_graphics_api) {
            // Mark the migration only after renderer setup and settings save
            // succeed, so failed launches do not consume the first-run override.
            std::ofstream marker(vulkan_default_marker);
            marker << "Vulkan default migration 1\n";
            if (!marker) {
                std::fprintf(stderr, "[sote][graphics-default] Could not save migration marker; the override will retry next launch.\n");
            }
        }
        log_compatibility();
        // The host supplies context; RT64 itself remains game-independent.
        app->state->textureManager.replacementContext = [rdram]() -> uint32_t {
            uint16_t event;
            std::memcpy(&event, rdram + (0x13CE0EU ^ 2U), sizeof(event));
            return event;
        };
        apply_texture_packs(sote::graphics_menu::hd_textures_enabled(), false);

        // Match Zelda64Recomp's conservative defaults for F3DEX-family games.
        app->enhancementConfig.f3dex.forceBranch = true;
        app->enhancementConfig.textureLOD.scale = true;
        sote::graphics_menu::Settings loaded_settings{};
        switch (app->userConfig.resolution) {
            case RT64::UserConfiguration::Resolution::Original:
                loaded_settings.resolution =
                    sote::graphics_menu::ResolutionPreset::Native;
                break;
            case RT64::UserConfiguration::Resolution::Manual:
                if (app->userConfig.resolutionMultiplier >= 7.0) {
                    loaded_settings.resolution =
                        sote::graphics_menu::ResolutionPreset::Scale8x;
                } else if (app->userConfig.resolutionMultiplier >= 3.0) {
                    loaded_settings.resolution =
                        sote::graphics_menu::ResolutionPreset::Scale4x;
                } else {
                    loaded_settings.resolution =
                        sote::graphics_menu::ResolutionPreset::Scale2x;
                }
                break;
            case RT64::UserConfiguration::Resolution::WindowIntegerScale:
            default:
                loaded_settings.resolution =
                    sote::graphics_menu::ResolutionPreset::WindowScale;
                break;
        }
        loaded_settings.widescreen =
            app->userConfig.aspectRatio ==
            RT64::UserConfiguration::AspectRatio::Expand;
        switch (normal_config.antialiasing) {
            case RT64::UserConfiguration::Antialiasing::MSAA2X:
                loaded_settings.antialiasing =
                    sote::graphics_menu::AntialiasingPreset::MSAA2x;
                break;
            case RT64::UserConfiguration::Antialiasing::MSAA4X:
                loaded_settings.antialiasing =
                    sote::graphics_menu::AntialiasingPreset::MSAA4x;
                break;
            case RT64::UserConfiguration::Antialiasing::MSAA8X:
                loaded_settings.antialiasing =
                    sote::graphics_menu::AntialiasingPreset::MSAA8x;
                break;
            case RT64::UserConfiguration::Antialiasing::None:
            default:
                loaded_settings.antialiasing =
                    sote::graphics_menu::AntialiasingPreset::Off;
                break;
        }
        sote::graphics_menu::sync_from_renderer(loaded_settings);
        std::printf(
            "[sote] RT64 initialized: api=%d resolution=%d "
            "multiplier=%.2f aspect=%d target=%.4f "
            "ext_aspect=%d msaa=%u config=%s\n",
            static_cast<int>(chosen_api),
            static_cast<int>(app->userConfig.resolution),
            app->userConfig.resolutionMultiplier,
            static_cast<int>(app->userConfig.aspectRatio),
            app->userConfig.aspectTarget,
            static_cast<int>(app->userConfig.extAspectRatio),
            app->userConfig.msaaSampleCount(),
            config.useConfigurationFile
                ? app->userPaths.configurationPath.string().c_str()
                : "diagnostic-legacy");
        std::fflush(stdout);
    }

    bool valid() override {
        return app != nullptr;
    }

    bool update_config(
        const ultramodern::renderer::GraphicsConfig&,
        const ultramodern::renderer::GraphicsConfig&) override {
        return false;
    }

    void enable_instant_present() override {
        // SOTE submits several display lists per VI, including small
        // intermediate lists that do not contain the completed frame.
        // PresentEarly exposes those lists and produces severe alternating
        // black-frame flicker. Keep RT64's default SkipBuffering mode so only
        // the finished VI image reaches the swap chain.
    }

    void send_dl(const OSTask* task) override {
        ++display_list_count;
        const uint32_t ucode = task->t.ucode & 0x00FFFFF8;
        const uint32_t ucode_data = task->t.ucode_data & 0x00FFFFF8;
        const bool ucode_changed =
            ucode != last_ucode || ucode_data != last_ucode_data ||
            task->t.ucode_size != last_ucode_size ||
            task->t.ucode_data_size != last_ucode_data_size;
        if (ucode_changed) {
            std::printf(
                "[sote] graphics task ucode=%08X/%u data=%08X/%u "
                "dl=%08X/%u\n",
                task->t.ucode,
                task->t.ucode_size,
                task->t.ucode_data,
                task->t.ucode_data_size,
                task->t.data_ptr,
                task->t.data_size);
            std::fflush(stdout);
            last_ucode = ucode;
            last_ucode_data = ucode_data;
            last_ucode_size = task->t.ucode_size;
            last_ucode_data_size = task->t.ucode_data_size;
        }
        app->state->rsp->reset();
        app->interpreter->loadUCodeGBI(ucode, ucode_data, true);
        if (ucode_changed && app->interpreter->hleGBI != nullptr) {
            std::printf(
                "[sote] RT64 selected GBI=%u from microcode hashes\n",
                static_cast<unsigned>(
                    app->interpreter->hleGBI->ucode));
            std::fflush(stdout);
        }
        if (app->interpreter->hleGBI == nullptr) {
            // The supported v1.2 microcode hashes are registered with RT64.
            // Retain a project-local fallback for dynamically copied or
            // otherwise unrecognized instances of the same F3DBETA dialect.
            auto& gbi = app->interpreter->gbiManager.gbiCache[
                static_cast<uint32_t>(RT64::GBIUCode::F3DWAVE)];
            if (gbi.ucode == RT64::GBIUCode::Unknown) {
                gbi.ucode = RT64::GBIUCode::F3DWAVE;
                RT64::GBI_RDP::setup(&gbi, true);
                RT64::GBI_F3DWAVE::setup(&gbi);
            }
            gbi.flags = {};
            app->interpreter->hleGBI = &gbi;
            std::printf(
                "[sote] microcode hash lookup missed; "
                "forcing F3DBETA through RT64 F3DWAVE\n");
            std::fflush(stdout);
            app->state->rsp->setGBI(app->interpreter->hleGBI);
            if (app->interpreter->hleGBI->resetFromTask != nullptr) {
                app->interpreter->hleGBI->resetFromTask(app->state.get());
            }
        }
        app->processDisplayLists(
            app->core.RDRAM,
            task->t.data_ptr & 0x03FFFFFF,
            0,
            true);
        sote::menu_renderer::game_display_list_ready();
    }

    void update_screen() override {
        const int screen_number = ++screen_count;
        const bool trace_every_vi =
            std::getenv("SOTE_TRACE_EVERY_VI") != nullptr;
        const auto* vi = ultramodern::renderer::get_vi_regs();
        const uint32_t origin = vi->VI_ORIGIN_REG;
        const uint32_t width = vi->VI_WIDTH_REG;
        const uint32_t status = vi->VI_STATUS_REG;
        sote::graphics_menu::Settings requested{};
        if (sote::graphics_menu::take_renderer_request(requested)) {
            const auto previous_samples = app->userConfig.msaaSampleCount();
            using Resolution = RT64::UserConfiguration::Resolution;
            using AspectRatio = RT64::UserConfiguration::AspectRatio;
            using Antialiasing =
                RT64::UserConfiguration::Antialiasing;
            switch (requested.resolution) {
                case sote::graphics_menu::ResolutionPreset::Native:
                    app->userConfig.resolution = Resolution::Original;
                    app->userConfig.resolutionMultiplier = 1.0;
                    break;
                case sote::graphics_menu::ResolutionPreset::Scale2x:
                    app->userConfig.resolution = Resolution::Manual;
                    app->userConfig.resolutionMultiplier = 2.0;
                    break;
                case sote::graphics_menu::ResolutionPreset::Scale4x:
                    app->userConfig.resolution = Resolution::Manual;
                    app->userConfig.resolutionMultiplier = 4.0;
                    break;
                case sote::graphics_menu::ResolutionPreset::Scale8x:
                    app->userConfig.resolution = Resolution::Manual;
                    app->userConfig.resolutionMultiplier = 8.0;
                    break;
                case sote::graphics_menu::ResolutionPreset::WindowScale:
                default:
                    app->userConfig.resolution =
                        Resolution::WindowIntegerScale;
                    app->userConfig.resolutionMultiplier = 4.0;
                    break;
            }
            app->userConfig.aspectRatio = requested.widescreen
                ? AspectRatio::Expand
                : AspectRatio::Original;
            app->userConfig.extAspectRatio =
                app->userConfig.aspectRatio;
            switch (requested.antialiasing) {
                case sote::graphics_menu::AntialiasingPreset::MSAA2x:
                    app->userConfig.antialiasing =
                        Antialiasing::MSAA2X;
                    break;
                case sote::graphics_menu::AntialiasingPreset::MSAA4x:
                    app->userConfig.antialiasing =
                        Antialiasing::MSAA4X;
                    break;
                case sote::graphics_menu::AntialiasingPreset::MSAA8x:
                    app->userConfig.antialiasing =
                        Antialiasing::MSAA8X;
                    break;
                case sote::graphics_menu::AntialiasingPreset::Off:
                default:
                    app->userConfig.antialiasing =
                        Antialiasing::None;
                    break;
            }
            apply_texture_packs(requested.hd_textures, true);
            normal_config.antialiasing = app->userConfig.antialiasing;
            compatibility_active = requested.compatibility;
            apply_compatibility_profile();
            // Updating UserConfiguration alone does not rebuild MSAA targets.
            if (previous_samples != app->userConfig.msaaSampleCount()) app->updateMultisampling();
            app->updateUserConfig(true);
            save_normal_configuration();
            log_compatibility();
            std::printf(
                "[sote] graphics configuration applied: "
                "resolution=%d multiplier=%.1f aspect=%d msaa=%u\n",
                static_cast<int>(app->userConfig.resolution),
                app->userConfig.resolutionMultiplier,
                static_cast<int>(app->userConfig.aspectRatio),
                app->userConfig.msaaSampleCount());
            std::fflush(stdout);
        }
        app->updateScreen();
        if (sote::san_movies::playback_active() &&
            app->state->presentId != 0) {
            app->workloadQueue->waitForWorkloadId(app->state->workloadId);
            app->presentQueue->waitForPresentId(app->state->presentId);
            app->workloadQueue->waitForIdle();
            app->presentQueue->waitForIdle();
            auto& last = app->presentQueue->presents[
                app->presentQueue->previousWriteCursor()];
            app->state->advancePresent(last, true);
            app->presentQueue->repeatLastPresent();
        }
        if (screen_number == 1) {
            std::printf(
                "[sote] graphics output: client=%ux%u "
                "resolution_scale=%.2f\n",
                app->sharedQueueResources->swapChainWidth,
                app->sharedQueueResources->swapChainHeight,
                get_resolution_scale());
            std::fflush(stdout);
        }
        if (std::getenv("SOTE_DIAGNOSTIC_CAPTURE_SYNC") != nullptr) {
            // Hidden diagnostic captures must observe the VI named by the
            // following trace line, not whichever swap-chain image happened
            // to finish first. This deliberately serializes presentation only
            // for the capture tool; normal gameplay remains asynchronous.
            app->presentQueue->waitForPresentId(app->state->presentId);
            app->presentQueue->waitForIdle();
        }
        if ((std::getenv("SOTE_TRACE_GBI") != nullptr &&
             screen_number % 30 == 0) ||
            trace_every_vi) {
            std::printf(
                "[sote] VI present=%d origin=%06X width=%u status=%08X\n",
                screen_number,
                origin,
                width,
                status);
            std::fflush(stdout);
        }
    }

    void shutdown() override {
        if (app != nullptr) {
            app->end();
        }
    }

    uint32_t get_display_framerate() const override {
        return app->presentQueue->ext.sharedResources->swapChainRate;
    }

    float get_resolution_scale() const override {
        constexpr int reference_height = 240;
        if (app->sharedQueueResources->swapChainHeight > 0) {
            return std::max(
                float(
                    (app->sharedQueueResources->swapChainHeight +
                     reference_height - 1) /
                    reference_height),
                1.0f);
        }
        return 1.0f;
    }

private:
    void apply_texture_packs(bool enabled, bool synchronize) {
        if (synchronize && enabled == hd_textures_applied) return;
        if (synchronize) {
            // This is the graphics submission thread. Drain in-flight users of
            // replacement textures before changing their mappings or ownership.
            app->workloadQueue->waitForWorkloadId(app->state->workloadId);
            app->presentQueue->waitForPresentId(app->state->presentId);
            app->workloadQueue->waitForIdle();
            app->presentQueue->waitForIdle();
        }
        app->state->textureManager.sourceReplacement = {};
        if (!enabled) {
            app->textureCache->clearReplacementDirectories();
            hd_textures_applied = false;
            std::printf("[sote][textures] HD textures Off; original textures active\n");
            std::fflush(stdout);
            return;
        }
        const char* texture_pack_path = std::getenv("SOTE_TEXTURE_PACK_PATH");
        std::vector<RT64::ReplacementDirectory> replacement_directories;
        if (texture_pack_path != nullptr && texture_pack_path[0] != '\0') {
            replacement_directories =
                discover_texture_pack_directories(texture_pack_path);
        } else {
            const std::filesystem::path default_texture_pack_directory =
                texture_data_directory / "textures";
            if (std::filesystem::is_directory(default_texture_pack_directory)) {
                replacement_directories = discover_texture_pack_directories(
                    default_texture_pack_directory);
            }
        }

        if (!replacement_directories.empty()) {
            const bool loaded = app->textureCache->loadReplacementDirectories(
                replacement_directories);
            std::printf(
                "[sote] RT64 texture pack %s: %zu pack path(s)\n",
                loaded ? "loaded" : "failed",
                replacement_directories.size());
            for (const auto& directory : replacement_directories) {
                std::printf(
                    "[sote]   texture pack path: %s\n",
                    directory.dirOrZipPath.string().c_str());
            }
            std::fflush(stdout);
            auto slots = std::make_shared<sote::texture_slots::Map>();
            for (const auto& directory : replacement_directories) {
                try {
                    if (std::filesystem::is_directory(directory.dirOrZipPath))
                        sote::texture_slots::load(directory.dirOrZipPath / "sote_slots.json", *slots);
                } catch (const std::exception& error) {
                    std::fprintf(stderr, "[sote][textures] ignored slot manifest: %s\n", error.what());
                }
            }
            auto rice = std::make_shared<sote::texture_rice::Manifest>();
            for (const auto& directory : replacement_directories) {
                try {
                    if (std::filesystem::is_directory(directory.dirOrZipPath))
                        sote::texture_rice::load(directory.dirOrZipPath, *rice);
                } catch (const std::exception& error) {
                    std::fprintf(stderr, "[sote][textures] ignored Rice manifest: %s\n", error.what());
                }
            }
            if (!slots->empty() || !rice->keys.empty()) {
                const uint8_t* rdram = app->state->RDRAM;
                const bool trace_rice = std::getenv("SOTE_TRACE_RICE") != nullptr;
                app->state->textureManager.sourceReplacement = [slots, rice, rdram, trace_rice](uint32_t context,
                    const RT64::LoadOperation& op, const RT64::LoadTile& tile,
                    uint16_t width, uint16_t height, uint32_t tlut,
                    const RT64::LoadOperation& paletteOp, uint64_t contentHash) -> uint64_t {
                    const uint32_t paletteAddress = tlut ? paletteOp.texture.address : 0;
                    const sote::texture_slots::Key key{context, op.texture.address, width, height,
                        tile.fmt, tile.siz, tile.line, tile.tmem, tile.palette, tlut,
                        op.texture.width, op.tile.uls, op.tile.ult, op.texture.fmt, op.texture.siz,
                        static_cast<uint32_t>(op.type), paletteAddress};
                    const auto found = slots->find(key);
                    if (found != slots->end()) return found->second;
                    if (rice->keys.empty() || rice->bound.count(contentHash) ||
                        op.type == RT64::LoadOperation::Type::TLUT) return 0;
                    sote::texture_rice::LoadInfo load;
                    load.block = op.type == RT64::LoadOperation::Type::Block;
                    load.address = op.texture.address;
                    load.texture_width = op.texture.width;
                    load.texture_siz = op.texture.siz;
                    load.uls = op.tile.uls; load.ult = op.tile.ult;
                    load.lrs = op.tile.lrs; load.lrt = op.tile.lrt;
                    load.load_siz = op.tile.siz;
                    load.load_masks = op.tile.masks; load.load_maskt = op.tile.maskt;
                    sote::texture_rice::DrawInfo draw;
                    draw.fmt = tile.fmt; draw.siz = tile.siz; draw.line = tile.line;
                    draw.uls = tile.uls; draw.ult = tile.ult; draw.lrs = tile.lrs; draw.lrt = tile.lrt;
                    draw.masks = tile.masks; draw.maskt = tile.maskt; draw.cms = tile.cms; draw.cmt = tile.cmt;
                    sote::texture_rice::PaletteInfo palette;
                    if (tlut) {
                        const uint32_t rowBytes = uint32_t(paletteOp.texture.width) << paletteOp.texture.siz >> 1;
                        palette.address = paletteOp.texture.address +
                            ((uint32_t(paletteOp.tile.uls) >> 2) << paletteOp.texture.siz >> 1) +
                            rowBytes * (uint32_t(paletteOp.tile.ult) >> 2);
                    }
                    sote::texture_rice::Name name;
                    if (!sote::texture_rice::compute(rdram, load, draw, tlut != 0, palette, name)) return 0;
                    const uint64_t found_rice = sote::texture_rice::find(*rice, contentHash, name);
                    if (found_rice != 0 && trace_rice) {
                        static std::mutex trace_mutex;
                        static std::set<uint64_t> traced;
                        std::lock_guard lock(trace_mutex);
                        if (traced.insert(contentHash).second) {
                            std::printf("[sote][textures] Rice %s content=%016llx context=%u\n",
                                sote::texture_rice::key_text(name.texels, name.fmt, name.siz, name.has_palette, name.palette).c_str(),
                                static_cast<unsigned long long>(contentHash), context);
                            std::fflush(stdout);
                        }
                    }
                    return found_rice;
                };
                std::printf("[sote][textures] loaded %zu source slot replacements, %zu Rice names\n",
                    slots->size(), rice->keys.size());
            }
        }

        hd_textures_applied = true;
        std::printf("[sote][textures] HD textures On; %zu available pack(s)\n",
            replacement_directories.size());
        std::fflush(stdout);
    }
    void apply_compatibility_profile() {
        using Config = RT64::UserConfiguration;
        app->userConfig.antialiasing = compatibility_active ? Config::Antialiasing::None : normal_config.antialiasing;
        app->userConfig.refreshRate = compatibility_active ? Config::RefreshRate::Original : normal_config.refreshRate;
        app->userConfig.internalColorFormat = compatibility_active ? Config::InternalColorFormat::Standard : normal_config.internalColorFormat;
    }
    bool save_normal_configuration() {
        const auto effective = app->userConfig;
        app->userConfig.antialiasing = normal_config.antialiasing;
        app->userConfig.refreshRate = normal_config.refreshRate;
        app->userConfig.internalColorFormat = normal_config.internalColorFormat;
        const bool saved = app->saveConfiguration();
        app->userConfig = effective;
        return saved;
    }
    void log_compatibility() {
        const char* api = chosen_api == ultramodern::renderer::GraphicsApi::Vulkan ? "Vulkan" :
            chosen_api == ultramodern::renderer::GraphicsApi::D3D12 ? "D3D12" : "Other";
        std::printf("[sote][graphics-profile] api=%s compatibility=%s msaa=%u refresh=%d requested_color=%d active_color=%s presentation=SkipBuffering\n",
            api, compatibility_active ? "On" : "Off", app->userConfig.msaaSampleCount(),
            int(app->userConfig.refreshRate), int(app->userConfig.internalColorFormat),
            app->shaderLibrary->usesHDR ? "High" : "Standard");
        std::fflush(stdout);
    }
    std::filesystem::path texture_data_directory;
    bool hd_textures_applied = false;
    RT64::UserConfiguration normal_config;
    bool compatibility_active = false;
    std::unique_ptr<RT64::Application> app;
    uint32_t last_ucode = UINT32_MAX;
    uint32_t last_ucode_data = UINT32_MAX;
    uint32_t last_ucode_size = UINT32_MAX;
    uint32_t last_ucode_data_size = UINT32_MAX;
    int screen_count = 0;
};

} // namespace

std::unique_ptr<ultramodern::renderer::RendererContext>
create_rt64_renderer(
    uint8_t* rdram,
    ultramodern::renderer::WindowHandle window_handle,
    bool developer_mode,
    const std::filesystem::path& data_directory) {
    return std::make_unique<RT64Renderer>(
        rdram,
        window_handle,
        developer_mode,
        data_directory);
}
