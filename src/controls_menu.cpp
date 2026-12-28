#include "controls_menu.hpp"

#include "recomp_hooks.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>

namespace sote::controls_menu {
namespace {

struct State {
    std::mutex mutex;
    ControlScheme schemes[static_cast<int>(SchemeSlot::Count)] = {
        ControlScheme::Classic,
        ControlScheme::Classic,
    };
    ControlScheme saved_schemes[static_cast<int>(SchemeSlot::Count)]{};
    ModernControlsTuning saved_tuning{};
    ModernControlsTuning tuning{};
    std::filesystem::path settings_path;
    std::filesystem::path tuning_ini_path;
    std::filesystem::path legacy_bike_tuning_ini_path;
    std::filesystem::file_time_type tuning_mtime{};
    bool tuning_mtime_valid = false;
};

State state;

std::string trim(std::string value) {
    const size_t begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(begin, end - begin + 1);
}

uint16_t parse_fire_button(const std::string& token) {
    if (token == "A") return 0x8000;
    if (token == "B") return 0x4000;
    if (token == "Z") return 0x2000;
    if (token == "L") return 0x0020;
    if (token == "R") return 0x0010;
    return 0x8000;
}

uint16_t parse_c_button(const std::string& token) {
    if (token == "C_UP" || token == "CU" || token == "UP") return 0x0008;
    if (token == "C_DOWN" || token == "CD" || token == "DOWN") return 0x0004;
    if (token == "C_LEFT" || token == "CL" || token == "LEFT") return 0x0002;
    if (token == "C_RIGHT" || token == "CR" || token == "RIGHT") return 0x0001;
    return 0x0008;
}

const char* fire_button_name(uint16_t bit) {
    switch (bit) {
        case 0x8000: return "A";
        case 0x4000: return "B";
        case 0x2000: return "Z";
        case 0x0020: return "L";
        case 0x0010: return "R";
        default: return "A";
    }
}

const char* c_button_name(uint16_t bit) {
    switch (bit) {
        case 0x0008: return "C_UP";
        case 0x0004: return "C_DOWN";
        case 0x0002: return "C_LEFT";
        case 0x0001: return "C_RIGHT";
        default: return "C_UP";
    }
}

bool parse_bool(const std::string& token) {
    return token == "1" || token == "true" || token == "TRUE" ||
        token == "yes" || token == "YES" || token == "on" || token == "ON";
}

float parse_float_clamped(
    const std::string& value,
    float fallback,
    float minimum,
    float maximum) {
    char* end = nullptr;
    const float parsed = std::strtof(value.c_str(), &end);
    if (end == value.c_str() || !std::isfinite(parsed)) {
        return fallback;
    }
    return std::clamp(parsed, minimum, maximum);
}

enum class TuningField : int {
    MovementDeadzone,
    MovementSensitivity,
    AimDeadzone,
    AimSensitivity,
    TriggerDeadzone,
    TriggerSensitivity,
    OnFootYawSpeed,
    OnFootPitchSpeed,
    MouseSensitivity,
    FlightMouseY,
    Crosshair,
    Blaster,
};

struct TuningRowSpec {
    const char* label;
    TuningField field;
    float minimum;
    float maximum;
    float step;
};

constexpr TuningRowSpec tuning_rows[] = {
    {"Move Deadzone", TuningField::MovementDeadzone, 0.0f, 0.95f, 0.02f},
    {"Move Sens", TuningField::MovementSensitivity, 0.1f, 3.0f, 0.05f},
    {"Aim Deadzone", TuningField::AimDeadzone, 0.0f, 0.95f, 0.02f},
    {"Aim Sens", TuningField::AimSensitivity, 0.1f, 3.0f, 0.05f},
    {"Trigger Deadzone", TuningField::TriggerDeadzone, 0.0f, 0.95f, 0.02f},
    {"Trigger Sens", TuningField::TriggerSensitivity, 0.1f, 3.0f, 0.05f},
    {"Yaw Speed", TuningField::OnFootYawSpeed, 30.0f, 540.0f, 10.0f},
    {"Pitch Speed", TuningField::OnFootPitchSpeed, 15.0f, 270.0f, 5.0f},
    {"Mouse Aim", TuningField::MouseSensitivity, 0.01f, 1.0f, 0.01f},
    {"Invert Flight Mouse Y", TuningField::FlightMouseY, 0, 1, 1},
    {"Crosshair", TuningField::Crosshair, 0, 1, 1},
    {"First Person Blaster", TuningField::Blaster, 0, 1, 1},
};

float get_tuning_field(const ModernControlsTuning& tuning, TuningField field) {
    switch (field) {
        case TuningField::MovementDeadzone:
            return tuning.movement_deadzone;
        case TuningField::MovementSensitivity:
            return tuning.movement_sensitivity;
        case TuningField::AimDeadzone:
            return tuning.aim_deadzone;
        case TuningField::AimSensitivity:
            return tuning.aim_sensitivity;
        case TuningField::TriggerDeadzone:
            return tuning.trigger_deadzone;
        case TuningField::TriggerSensitivity:
            return tuning.trigger_sensitivity;
        case TuningField::OnFootYawSpeed:
            return tuning.on_foot.yaw_speed;
        case TuningField::OnFootPitchSpeed:
            return tuning.on_foot.pitch_speed;
        case TuningField::MouseSensitivity:
            return tuning.on_foot.mouse_sensitivity;
        case TuningField::FlightMouseY:
            return tuning.flight_mouse_up_to_climb;
        case TuningField::Crosshair: return tuning.on_foot.show_crosshair;
        case TuningField::Blaster: return tuning.on_foot.show_blaster;
    }
    return 0.0f;
}

void set_tuning_field(
    ModernControlsTuning& tuning,
    TuningField field,
    float value) {
    switch (field) {
        case TuningField::MovementDeadzone:
            tuning.movement_deadzone = value;
            break;
        case TuningField::MovementSensitivity:
            tuning.movement_sensitivity = value;
            break;
        case TuningField::AimDeadzone:
            tuning.aim_deadzone = value;
            break;
        case TuningField::AimSensitivity:
            tuning.aim_sensitivity = value;
            break;
        case TuningField::TriggerDeadzone:
            tuning.trigger_deadzone = value;
            break;
        case TuningField::TriggerSensitivity:
            tuning.trigger_sensitivity = value;
            break;
        case TuningField::OnFootYawSpeed:
            tuning.on_foot.yaw_speed = value;
            break;
        case TuningField::OnFootPitchSpeed:
            tuning.on_foot.pitch_speed = value;
            break;
        case TuningField::MouseSensitivity:
            tuning.on_foot.mouse_sensitivity = value;
            break;
        case TuningField::FlightMouseY:
            tuning.flight_mouse_up_to_climb = value != 0;
            break;
        case TuningField::Crosshair: tuning.on_foot.show_crosshair = value != 0; break;
        case TuningField::Blaster: tuning.on_foot.show_blaster = value != 0;
            break;
    }
}

void format_slider(
    char* output,
    size_t output_size,
    float value,
    float minimum,
    float maximum) {
    constexpr int ticks = 10;
    const float normalized = maximum > minimum
        ? (value - minimum) / (maximum - minimum)
        : 0.0f;
    const int marker = std::clamp(
        static_cast<int>(std::lround(normalized * ticks)),
        0,
        ticks);
    char slider[ticks + 4]{};
    slider[0] = '[';
    for (int index = 0; index <= ticks; ++index) {
        slider[index + 1] = index == marker ? '|' : '-';
    }
    slider[ticks + 2] = ']';
    slider[ticks + 3] = 0;
    std::snprintf(output, output_size, "%s", slider);
}

void apply_tuning_value(
    ModernControlsTuning& tuning,
    const std::string& key,
    const std::string& value) {
    const ModernControlsTuning defaults{};
    if (key == "on_foot_movement_deadzone") {
        tuning.on_foot.movement_deadzone = parse_float_clamped(
            value, defaults.on_foot.movement_deadzone, 0.0f, 0.95f);
    } else if (key == "on_foot_aim_deadzone") {
        tuning.on_foot.aim_deadzone = parse_float_clamped(
            value, defaults.on_foot.aim_deadzone, 0.0f, 0.95f);
    } else if (key == "on_foot_aim_curve") {
        tuning.on_foot.aim_curve = parse_float_clamped(value, 1.7f, 0.25f, 4.0f);
    } else if (key == "on_foot_yaw_speed") {
        tuning.on_foot.yaw_speed = parse_float_clamped(value, 180.0f, 30.0f, 540.0f);
    } else if (key == "on_foot_pitch_speed") {
        tuning.on_foot.pitch_speed = parse_float_clamped(value, 90.0f, 15.0f, 270.0f);
    } else if (key == "on_foot_mouse_sensitivity") {
        tuning.on_foot.mouse_sensitivity = parse_float_clamped(value, 0.12f, 0.01f, 1.0f);
    } else if (key == "on_foot_invert_y") {
        tuning.on_foot.invert_y = parse_bool(value);
    } else if (key == "on_foot_show_crosshair") {
        tuning.on_foot.show_crosshair = parse_bool(value);
    } else if (key == "on_foot_show_blaster") {
        tuning.on_foot.show_blaster = parse_bool(value);
    } else if (key == "on_foot_convergence") {
        tuning.on_foot.convergence = parse_bool(value);
    } else if (key == "on_foot_convergence_range") {
        tuning.on_foot.convergence_range = parse_float_clamped(value, 1500.0f, 50.0f, 5000.0f);
    } else if (key == "on_foot_magnetism_strength") {
        tuning.on_foot.magnetism_strength = parse_float_clamped(value, 0.0f, 0.0f, 1.0f);
    } else if (key == "on_foot_magnetism_cone_degrees") {
        tuning.on_foot.magnetism_cone_degrees = parse_float_clamped(value, 2.0f, 0.1f, 8.0f);
    } else if (key == "on_foot_magnetism_range") {
        tuning.on_foot.magnetism_range = parse_float_clamped(value, 150.0f, 1.0f, 500.0f);
    } else if (key == "movement_deadzone") {
        tuning.movement_deadzone = parse_float_clamped(
            value, defaults.movement_deadzone, 0.0f, 1.0f);
    } else if (key == "movement_sensitivity") {
        tuning.movement_sensitivity = parse_float_clamped(
            value, defaults.movement_sensitivity, 0.1f, 3.0f);
    } else if (key == "aim_deadzone") {
        tuning.aim_deadzone = parse_float_clamped(
            value, defaults.aim_deadzone, 0.0f, 1.0f);
    } else if (key == "aim_sensitivity") {
        tuning.aim_sensitivity = parse_float_clamped(
            value, defaults.aim_sensitivity, 0.1f, 3.0f);
    } else if (key == "trigger_deadzone") {
        tuning.trigger_deadzone = parse_float_clamped(
            value, defaults.trigger_deadzone, 0.0f, 1.0f);
    } else if (key == "trigger_sensitivity") {
        tuning.trigger_sensitivity = parse_float_clamped(
            value, defaults.trigger_sensitivity, 0.1f, 3.0f);
    } else if (key == "look_snap_back_enabled") {
        tuning.look_snap_back_enabled = parse_bool(value);
    } else if (key == "look_snap_back_delay_seconds") {
        tuning.look_snap_back_delay_seconds = parse_float_clamped(
            value, defaults.look_snap_back_delay_seconds, 0.0f, 5.0f);
    } else if (key == "look_snap_back_duration_seconds") {
        tuning.look_snap_back_duration_seconds = parse_float_clamped(
            value, defaults.look_snap_back_duration_seconds, 0.0f, 1.0f);
    } else if (key == "look_snap_back_button") {
        tuning.look_snap_back_button_bit = parse_c_button(value);
    } else if (key == "bike_steering_curve_exponent" ||
               key == "steering_curve_exponent") {
        tuning.bike.steering_curve_exponent = parse_float_clamped(
            value, defaults.bike.steering_curve_exponent, 0.25f, 4.0f);
    } else if (key == "bike_high_speed_sensitivity_falloff" ||
               key == "high_speed_sensitivity_falloff") {
        tuning.bike.high_speed_sensitivity_falloff = parse_float_clamped(
            value, defaults.bike.high_speed_sensitivity_falloff, 0.0f, 1.0f);
    } else if (key == "bike_high_speed_min_scale" ||
               key == "high_speed_min_scale") {
        tuning.bike.high_speed_min_scale = parse_float_clamped(
            value, defaults.bike.high_speed_min_scale, 0.0f, 1.0f);
    } else if (key == "bike_steering_stabilization" ||
               key == "steering_stabilization") {
        tuning.bike.steering_stabilization = parse_float_clamped(
            value, defaults.bike.steering_stabilization, 0.0f, 0.99f);
    } else if (key == "bike_camera_smoothing" ||
               key == "camera_smoothing") {
        tuning.bike.camera_smoothing = parse_float_clamped(
            value, defaults.bike.camera_smoothing, 0.0f, 0.99f);
    } else if (key == "bike_fire_button" || key == "fire_button") {
        tuning.bike.fire_button_bit = parse_fire_button(value);
    }
}

// Minimal `key = value` INI reader, one entry per line, '#' or ';' starts
// a comment. Sections are ignored so testers can group settings visually.
void load_tuning_file_into_locked(
    const std::filesystem::path& path,
    ModernControlsTuning& tuning) {
    std::ifstream input{path};
    if (!input.is_open()) {
        return;
    }
    bool has_flight_mouse_y = false;
    std::string line;
    while (std::getline(input, line)) {
        const size_t comment = line.find_first_of("#;");
        if (comment != std::string::npos) {
            line = line.substr(0, comment);
        }
        const size_t equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const std::string key = trim(line.substr(0, equals));
        const std::string value = trim(line.substr(equals + 1));
        if (value.empty()) {
            continue;
        }
        if (key == "flight_mouse_up_to_climb") {
            tuning.flight_mouse_up_to_climb = parse_bool(value);
            has_flight_mouse_y = true;
        } else {
            apply_tuning_value(tuning, key, value);
        }
    }
    // Older installations used the on-foot inversion for flight mouse input.
    if (!has_flight_mouse_y) tuning.flight_mouse_up_to_climb = tuning.on_foot.invert_y;
}

void load_tuning_ini_locked() {
    ModernControlsTuning defaults{};
    state.tuning = defaults;

    load_tuning_file_into_locked(state.tuning_ini_path, state.tuning);
    if (!std::filesystem::exists(state.tuning_ini_path) &&
        std::filesystem::exists(state.legacy_bike_tuning_ini_path)) {
        load_tuning_file_into_locked(
            state.legacy_bike_tuning_ini_path,
            state.tuning);
    }
}

void write_default_tuning_ini_locked() {
    std::ofstream output{state.tuning_ini_path};
    if (!output.is_open()) {
        return;
    }
    const ModernControlsTuning d = state.tuning;
    output <<
        "; Shadows of the Empire Recompiled - Modern Controls tuning.\n"
        "; This file is hot-reloaded while the game is running. Values here\n"
        "; affect only the port's Modern control helpers; the in-game Controls\n"
        "; menu still chooses Classic or Modern per control category.\n"
        "; Lines beginning with ';' or '#' are comments.\n\n"

        "[OnFoot]\n"
        "; Modern: circular deadzones, response exponent, degrees/second.\n"
        "; Continuous right-stick aiming; no LT or automatic recentering.\n"
        "on_foot_movement_deadzone = " << d.on_foot.movement_deadzone << "\n"
        "on_foot_aim_deadzone = " << d.on_foot.aim_deadzone << "\n"
        "on_foot_aim_curve = " << d.on_foot.aim_curve << "\n"
        "on_foot_yaw_speed = " << d.on_foot.yaw_speed << "\n"
        "on_foot_pitch_speed = " << d.on_foot.pitch_speed << "\n"
        "; Mouse movement uses raw relative counts; sensitivity is degrees/count.\n"
        "on_foot_mouse_sensitivity = " << d.on_foot.mouse_sensitivity << "\n"
        "flight_mouse_up_to_climb = " << d.flight_mouse_up_to_climb << "\n"
        "on_foot_invert_y = " << (d.on_foot.invert_y ? 1 : 0) << "\n"
        "on_foot_show_crosshair = " << (d.on_foot.show_crosshair ? 1 : 0) << "\n"
        "on_foot_show_blaster = " << (d.on_foot.show_blaster ? 1 : 0) << "\n"
        "; Blaster convergence onto the camera center ray. Range is in game units.\n"
        "on_foot_convergence = " << (d.on_foot.convergence ? 1 : 0) << "\n"
        "on_foot_convergence_range = " << d.on_foot.convergence_range << "\n"
        "; Optional shot-only assist: 0 disables, 1 fully converges to a visible target.\n"
        "; Cone is a half-angle in degrees; no camera movement or target leading.\n"
        "on_foot_magnetism_strength = " << d.on_foot.magnetism_strength << "\n"
        "on_foot_magnetism_cone_degrees = " << d.on_foot.magnetism_cone_degrees << "\n"
        "on_foot_magnetism_range = " << d.on_foot.magnetism_range << "\n\n"
        "[General]\n"
        "; movement_deadzone is 0.0 to 1.0. 0.0 means no left-stick deadzone;\n"
        "; 1.0 means the left stick is fully ignored. Higher values prevent\n"
        "; drift but require more stick travel before Dash or the bike moves.\n"
        "movement_deadzone = " << d.movement_deadzone << "\n\n"

        "; movement_sensitivity is 0.1 to 3.0. 1.0 is normal. Lower values\n"
        "; reduce left-stick output after the deadzone. Higher values reach\n"
        "; full N64 stick sooner and can make movement/steering more abrupt.\n"
        "movement_sensitivity = " << d.movement_sensitivity << "\n\n"

        "; aim_deadzone is 0.0 to 1.0. 0.0 means no right-stick deadzone;\n"
        "; 1.0 means the right stick never sends C-button/camera input.\n"
        "; Increase this if the camera or aiming drifts when the stick rests.\n"
        "aim_deadzone = " << d.aim_deadzone << "\n\n"

        "; aim_sensitivity is 0.1 to 3.0. 1.0 is normal. Because the N64 C\n"
        "; buttons are digital, this changes how easily right-stick motion\n"
        "; crosses the C-button activation point rather than true analog speed.\n"
        "aim_sensitivity = " << d.aim_sensitivity << "\n\n"

        "; trigger_deadzone is 0.0 to 1.0. 0.0 means LT/RT react instantly;\n"
        "; 1.0 means triggers are ignored. Higher values help worn triggers\n"
        "; stop firing, aiming, accelerating, or braking by accident.\n"
        "trigger_deadzone = " << d.trigger_deadzone << "\n\n"

        "; trigger_sensitivity is 0.1 to 3.0. 1.0 is normal. Lower values\n"
        "; require a deeper pull after the deadzone; higher values reach full\n"
        "; trigger strength sooner. Bike throttle/brake duty-cycle uses this.\n"
        "trigger_sensitivity = " << d.trigger_sensitivity << "\n\n"

        "[LookSnapBack]\n"
        "; look_snap_back_enabled is 0 or 1. 0 disables it. 1 taps a C-button\n"
        "; after the right stick returns to center. This is experimental and\n"
        "; defaults off because the original game did not have a modern stick.\n"
        "look_snap_back_enabled = " << (d.look_snap_back_enabled ? 1 : 0)
            << "\n\n"

        "; look_snap_back_delay_seconds is 0.0 to 5.0. It is how long the\n"
        "; right stick must stay centered before the snap-back tap starts.\n"
        "; Lower values recenter sooner; higher values wait longer.\n"
        "look_snap_back_delay_seconds = "
            << d.look_snap_back_delay_seconds << "\n\n"

        "; look_snap_back_duration_seconds is 0.0 to 1.0. It is how long the\n"
        "; snap-back C-button is held. Too short may do nothing; too long can\n"
        "; feel like an extra camera command after aiming.\n"
        "look_snap_back_duration_seconds = "
            << d.look_snap_back_duration_seconds << "\n\n"

        "; look_snap_back_button accepts C_UP, C_DOWN, C_LEFT, or C_RIGHT.\n"
        "; C_UP is the default candidate for looking forward/recentering.\n"
        "look_snap_back_button = " << c_button_name(d.look_snap_back_button_bit)
            << "\n\n"

        "[SpeederBike]\n"
        "; bike_fire_button accepts A, B, Z, L, or R. It is reserved and has\n"
        "; no effect in this stage. LB/RB use native left/right ram actions;\n"
        "; the speeder bike has no blaster fire action.\n"
        "bike_fire_button = " << fire_button_name(d.bike.fire_button_bit)
            << "\n\n"

        "; bike_steering_curve_exponent is 0.25 to 4.0. 1.0 is linear.\n"
        "; Higher values soften small steering corrections near center while\n"
        "; keeping full lock at the edge. Lower values make steering twitchier.\n"
        "bike_steering_curve_exponent = "
            << d.bike.steering_curve_exponent << "\n\n"

        "; bike_high_speed_sensitivity_falloff is 0.0 to 1.0. 0.0 keeps bike\n"
        "; steering equally strong at all speeds. Higher values reduce steering\n"
        "; as RT throttle increases, making full-speed steering calmer.\n"
        "bike_high_speed_sensitivity_falloff = "
            << d.bike.high_speed_sensitivity_falloff << "\n\n"

        "; bike_high_speed_min_scale is 0.0 to 1.0. It is the floor for the\n"
        "; high-speed steering reduction above. Lower values allow weaker\n"
        "; steering at full throttle; higher values preserve more authority.\n"
        "bike_high_speed_min_scale = " << d.bike.high_speed_min_scale << "\n\n"

        "; bike_steering_stabilization is 0.0 to 0.99. 0.0 applies steering\n"
        "; instantly. Higher values smooth steering changes over more polls,\n"
        "; reducing jitter at the cost of extra steering latency.\n"
        "bike_steering_stabilization = "
            << d.bike.steering_stabilization << "\n\n"

        "; bike_camera_smoothing is 0.0 to 0.99. 0.0 applies the trigger-based\n"
        "; throttle/brake stick axis instantly. Higher values smooth those\n"
        "; changes so the bike camera/throttle axis is less abrupt.\n"
        "bike_camera_smoothing = " << d.bike.camera_smoothing << "\n";
    output.close();
    if (output) state.saved_tuning = state.tuning;
}

void refresh_tuning_mtime_locked() {
    if (state.tuning_ini_path.empty()) {
        return;
    }
    std::error_code error;
    const auto mtime =
        std::filesystem::last_write_time(state.tuning_ini_path, error);
    if (error) {
        return;
    }
    state.tuning_mtime = mtime;
    state.tuning_mtime_valid = true;
}

void reload_tuning_if_changed_locked() {
    if (state.tuning_ini_path.empty()) {
        return;
    }
    std::error_code error;
    const auto mtime =
        std::filesystem::last_write_time(state.tuning_ini_path, error);
    if (error) {
        return;
    }
    if (state.tuning_mtime_valid && mtime == state.tuning_mtime) {
        return;
    }
    const bool reload = state.tuning_mtime_valid;
    const auto session = state.tuning;
    const auto saved = state.saved_tuning;
    state.tuning_mtime = mtime;
    state.tuning_mtime_valid = true;
    load_tuning_ini_locked();
    state.saved_tuning = state.tuning;
    // Cheats also writes this file. Retain pending Controls edits when
    // unrelated keys change, but respect an explicit edit to the same key.
    if (reload) {
        for (const auto& row : tuning_rows) {
            const float old = get_tuning_field(saved, row.field);
            const float pending = get_tuning_field(session, row.field);
            if (std::abs(pending-old) > 0.00001f &&
                std::abs(get_tuning_field(state.tuning, row.field)-old) <= 0.00001f)
                set_tuning_field(state.tuning, row.field, pending);
        }
    }
    std::printf(
        "[sote][controls-menu] reloaded CONTROLS_MODERN.INI "
        "(move_deadzone=%.2f move_sens=%.2f aim_deadzone=%.2f "
        "aim_sens=%.2f trigger_deadzone=%.2f trigger_sens=%.2f "
        "snap=%d bike_curve=%.2f bike_falloff=%.2f "
        "bike_min_scale=%.2f bike_stabilization=%.2f "
        "bike_camera_smoothing=%.2f bike_fire_bit=%04X)\n",
        state.tuning.movement_deadzone,
        state.tuning.movement_sensitivity,
        state.tuning.aim_deadzone,
        state.tuning.aim_sensitivity,
        state.tuning.trigger_deadzone,
        state.tuning.trigger_sensitivity,
        state.tuning.look_snap_back_enabled ? 1 : 0,
        state.tuning.bike.steering_curve_exponent,
        state.tuning.bike.high_speed_sensitivity_falloff,
        state.tuning.bike.high_speed_min_scale,
        state.tuning.bike.steering_stabilization,
        state.tuning.bike.camera_smoothing,
        state.tuning.bike.fire_button_bit);
    std::fflush(stdout);
}

float apply_low_pass(float previous, float target, float damping) {
    const float alpha = std::clamp(1.0f - damping, 0.0f, 1.0f);
    return previous + (target - previous) * alpha;
}

} // namespace

ModernBikeAxes compute_modern_bike_axes(
    float steering_normalized,
    float throttle_raw,
    float brake_raw,
    const BikeTuning& tuning,
    ModernBikeFilterState& filter) {
    const float steering =
        std::clamp(steering_normalized, -1.0f, 1.0f);
    const float throttle = std::clamp(throttle_raw, 0.0f, 1.0f);
    const float brake = std::clamp(brake_raw, 0.0f, 1.0f);

    const float steering_sign = steering < 0.0f ? -1.0f : 1.0f;
    float steering_shaped = steering_sign * std::pow(
        std::fabs(steering),
        tuning.steering_curve_exponent);

    const float high_speed_scale = std::max(
        tuning.high_speed_min_scale,
        1.0f - throttle * tuning.high_speed_sensitivity_falloff);
    steering_shaped *= high_speed_scale;

    filter.smoothed_steering = apply_low_pass(
        filter.smoothed_steering,
        steering_shaped,
        tuning.steering_stabilization);

    const float throttle_axis = std::clamp(throttle - brake, -1.0f, 1.0f);
    filter.smoothed_throttle_axis = apply_low_pass(
        filter.smoothed_throttle_axis,
        throttle_axis,
        tuning.camera_smoothing);

    ModernBikeAxes axes;
    axes.x = std::clamp(filter.smoothed_steering, -1.0f, 1.0f);
    axes.y = std::clamp(filter.smoothed_throttle_axis, -1.0f, 1.0f);
    return axes;
}

ModernBikeButtons compute_modern_bike_buttons(
    float throttle_raw,
    float brake_raw,
    ModernBikeFilterState& filter) {
    const float throttle = std::clamp(throttle_raw, 0.0f, 1.0f);
    const float brake = std::clamp(brake_raw, 0.0f, 1.0f);

    ModernBikeButtons buttons;
    // Accumulate trigger depth each poll and emit a press whenever a whole
    // unit has built up, so press rate tracks depth: 1.0 presses every poll,
    // 0.5 every other poll, 0.0 never.
    filter.throttle_phase += throttle;
    if (filter.throttle_phase >= 1.0f) {
        filter.throttle_phase -= 1.0f;
        buttons.accelerate = true;
    }
    filter.brake_phase += brake;
    if (filter.brake_phase >= 1.0f) {
        filter.brake_phase -= 1.0f;
        buttons.brake = true;
    }
    return buttons;
}

void initialize(const std::filesystem::path& data_directory) {
    std::lock_guard lock{state.mutex};
    state.settings_path = data_directory / "sote_controls.json";
    // Game root is the executable's directory, the same anchor
    // graphics_menu uses for sote_options.json. Deriving this from the
    // process working directory instead would put the file somewhere else
    // whenever the game is launched from another folder.
    state.tuning_ini_path = data_directory / "CONTROLS_MODERN.INI";
    state.legacy_bike_tuning_ini_path = data_directory / "bike_tuning.ini";
    // The cached timestamp describes whatever file the previous path
    // pointed at. Drop it so the file named above is always read, rather
    // than being skipped because the two happen to share a timestamp.
    state.tuning_mtime_valid = false;

    std::ifstream input{state.settings_path};
    if (input.is_open()) {
        const std::string contents{
            std::istreambuf_iterator<char>{input},
            std::istreambuf_iterator<char>{}};
        auto slot_is_modern = [&contents](const char* key) {
            const std::string needle = std::string{"\""} + key + '"';
            const size_t key_pos = contents.find(needle);
            if (key_pos == std::string::npos) return false;
            size_t pos = key_pos + needle.size();
            auto skip_space = [&]() {
                while (pos < contents.size() &&
                       std::isspace(static_cast<unsigned char>(contents[pos])))
                    ++pos;
            };
            skip_space();
            if (pos == contents.size() || contents[pos++] != ':') return false;
            skip_space();
            return contents.compare(pos, sizeof("\"Modern\"") - 1,
                                    "\"Modern\"") == 0;
        };
        state.schemes[static_cast<int>(SchemeSlot::OnFoot)] =
            slot_is_modern("on_foot") ? ControlScheme::Modern
                                      : ControlScheme::Classic;
        // Settings written before the split carried a single "scheme" key,
        // which only ever governed the bike.
        state.schemes[static_cast<int>(SchemeSlot::Bike)] =
            (slot_is_modern("bike") || slot_is_modern("scheme"))
                ? ControlScheme::Modern
                : ControlScheme::Classic;
    }

    if (!std::filesystem::exists(state.tuning_ini_path)) {
        state.tuning = {};
        if (std::filesystem::exists(state.legacy_bike_tuning_ini_path)) {
            load_tuning_file_into_locked(
                state.legacy_bike_tuning_ini_path,
                state.tuning);
        }
        write_default_tuning_ini_locked();
        refresh_tuning_mtime_locked();
    }
    reload_tuning_if_changed_locked();
    std::copy_n(state.schemes, std::size(state.schemes), state.saved_schemes);
}

ControlScheme current_scheme(SchemeSlot slot) {
    std::lock_guard lock{state.mutex};
    return state.schemes[static_cast<int>(slot)];
}

void cycle_scheme(SchemeSlot slot, int direction) {
    std::lock_guard lock{state.mutex};
    ControlScheme& scheme = state.schemes[static_cast<int>(slot)];
    const int next = (static_cast<int>(scheme) + direction + 2) % 2;
    scheme = static_cast<ControlScheme>(next);
}

int tuning_menu_row_count() {
    return static_cast<int>(sizeof(tuning_rows) / sizeof(tuning_rows[0]));
}

bool tuning_menu_row(int index, TuningMenuRow& row) {
    std::lock_guard lock{state.mutex};
    reload_tuning_if_changed_locked();
    if (index < 0 || index >= tuning_menu_row_count()) {
        return false;
    }
    const TuningRowSpec& spec = tuning_rows[index];
    const float value = get_tuning_field(state.tuning, spec.field);
    std::snprintf(row.label, sizeof(row.label), "%s", spec.label);
    if (spec.step == 1 && spec.maximum == 1) {
        row.slider[0] = 0;
        std::snprintf(row.value, sizeof(row.value), "%s", value ? "ON" : "OFF");
        return true;
    }
    if (spec.maximum >= 10.0f) {
        std::snprintf(row.value, sizeof(row.value), "%.0f", value);
    } else {
        std::snprintf(row.value, sizeof(row.value), "%.2f", value);
    }
    format_slider(
        row.slider,
        sizeof(row.slider),
        value,
        spec.minimum,
        spec.maximum);
    return true;
}

void adjust_tuning_menu_row(int index, int direction, bool cycle) {
    std::lock_guard lock{state.mutex};
    reload_tuning_if_changed_locked();
    if (index < 0 || index >= tuning_menu_row_count() || direction == 0) {
        return;
    }
    const TuningRowSpec& spec = tuning_rows[index];
    const float current = get_tuning_field(state.tuning, spec.field);
    if (cycle && direction > 0 && current >= spec.maximum) {
        set_tuning_field(state.tuning, spec.field, spec.minimum);
        return;
    }
    const float adjusted = std::clamp(
        current + spec.step * static_cast<float>(direction),
        spec.minimum,
        spec.maximum);
    set_tuning_field(state.tuning, spec.field, adjusted);
}

bool unsaved_changes() {
    std::lock_guard lock{state.mutex};
    if (!std::equal(std::begin(state.schemes), std::end(state.schemes), state.saved_schemes)) return true;
    for (const auto& row : tuning_rows)
        if (std::abs(get_tuning_field(state.tuning, row.field) -
                     get_tuning_field(state.saved_tuning, row.field)) > 0.00001f) return true;
    return false;
}

void persist_tuning() {
    std::lock_guard lock{state.mutex};
    if (state.tuning_ini_path.empty()) {
        return;
    }
    write_default_tuning_ini_locked();
    refresh_tuning_mtime_locked();
}

int scheme_legend(
    SchemeSlot slot,
    const LegendEntry** entries,
    int max_entries) {
    const ControlScheme scheme = current_scheme(slot);
    // Keep this compact legend consistent with the editable Controls rows.
    // Classic follows the installed PC game's first keyboard/mouse and
    // joystick set; Modern has its own on-foot and bike defaults.
    static const LegendEntry on_foot_classic[] = {
        {"Move", "LS", "Arrows / Numpad"},
        {"Jump", "B", "Z / Mouse 2"},
        {"Fire", "A", "X / Mouse 1"},
        {"Camera", "D-Pad", "I/J/K/L"},
        {"Doors", "Y", "A"},
        {"Strafe", "Y", "A"},
        {"Aim", "LT", "Space"},
        {"Jetpack", "RS-Left", "Q"},
        {"Weapons", "RS-Up", "W"},
        {"Crouch", "X", "C"},
        {"Pause", "Start", "Esc / Enter"},
    };
    static const LegendEntry on_foot_modern[] = {
        {"Move", "LS", "WASD"},
        {"Jump", "A", "Z"},
        {"Fire", "RT", "Mouse 1 / X"},
        {"Camera", "D-Up", "Q"},
        {"Doors", "X", "E"},
        {"Strafe", "LS", "E"},
        {"Aim", "RS", "Mouse Move / C"},
        {"Jetpack", "Y", "J"},
        {"Weapons", "LB/RB", "I"},
        {"Crouch", "B", "K"},
        {"Pause", "Start", "Enter"},
    };
    // The bike has left/right ram actions, not a blaster fire action.
    static const LegendEntry bike_classic[] = {
        {"Steer", "LS", "Arrows / Numpad"},
        {"Accel", "A", "Z / Mouse 1"},
        {"Reverse / Brakes", "B", "A / Mouse 2"},
        {"Ram Left", "LB", "S"},
        {"Ram Right", "RB", "D"},
        {"Camera", "RS-Right", "Tab"},
        {"Pause", "Start", "Esc / Enter"},
    };
    static const LegendEntry bike_modern[] = {
        {"Accel", "RT", "Z"},
        {"Brakes", "LT", "X"},
        {"Steer", "LS", "WASD"},
        {"Ram Left", "LB", "C / Q"},
        {"Ram Right", "RB", "E"},
        {"Camera", "RS-Right", "L"},
        {"Pause", "Start", "Enter"},
    };
    const LegendEntry* source = nullptr;
    int count = 0;
    if (slot == SchemeSlot::OnFoot) {
        source = scheme == ControlScheme::Modern ? on_foot_modern
                                                 : on_foot_classic;
        count = 11;
    } else {
        source = scheme == ControlScheme::Modern ? bike_modern : bike_classic;
        count = 7;
    }
    if (count > max_entries) {
        count = max_entries;
    }
    for (int index = 0; index < count; ++index) {
        entries[index] = &source[index];
    }
    return count;
}

void persist() {
    std::lock_guard lock{state.mutex};
    if (state.settings_path.empty()) {
        return;
    }
    std::ofstream output{
        state.settings_path,
        std::ios_base::out | std::ios_base::trunc};
    if (!output.is_open()) {
        return;
    }
    auto name = [](ControlScheme scheme) {
        return scheme == ControlScheme::Modern ? "Modern" : "Classic";
    };
    output << "{\n  \"on_foot\": \""
           << name(state.schemes[static_cast<int>(SchemeSlot::OnFoot)])
           << "\",\n  \"bike\": \""
           << name(state.schemes[static_cast<int>(SchemeSlot::Bike)])
           << "\"\n}\n";
    output.close();
    if (output) std::copy_n(state.schemes, std::size(state.schemes), state.saved_schemes);
}

ModernControlsTuning modern_controls_tuning() {
    std::lock_guard lock{state.mutex};
    reload_tuning_if_changed_locked();
    return state.tuning;
}

BikeTuning bike_tuning() {
    return modern_controls_tuning().bike;
}

bool bike_modern_scheme_active() {
    {
        std::lock_guard lock{state.mutex};
        if (state.schemes[static_cast<int>(SchemeSlot::Bike)] !=
            ControlScheme::Modern) {
            return false;
        }
    }
    return sote_is_bike_stage_active() != 0;
}

} // namespace sote::controls_menu
