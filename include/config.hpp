#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <imgui.h>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <raylib.h>

#include "celestial_bodies.hpp"
#include "timer.hpp"
#include "utils.hpp"

// Only used for config.cpp setup
inline constexpr std::size_t NUM_CATALOG_BODIES = 38;
inline constexpr std::size_t NUM_CATALOG_PLANETS = 9; // Sun + 8 planets, indices 0-8
inline constexpr std::size_t NUM_DWARF_PLANETS = 1; // Amount of dwarf planets

// Increases RAM usage
inline constexpr std::size_t MAX_CUSTOM_BODIES = 64 - NUM_CATALOG_BODIES;
inline constexpr std::size_t NUM_CELESTIAL_BODIES = NUM_CATALOG_BODIES + MAX_CUSTOM_BODIES;

namespace ui_data {
    struct RenderSnapshot;
}

namespace config {
    constexpr auto KEY_RESET = KEY_R;
    constexpr auto KEY_RESUME_AND_PAUSE = KEY_SPACE;
    constexpr auto KEY_3D_2D_TOGGLE = KEY_T;
    constexpr auto KEY_LEGEND_TOGGLE = KEY_L;
    constexpr auto KEY_ORBIT_TOGGLE = KEY_O;
    constexpr auto KEY_MOON_ORBIT_RENDERING_TOGGLE = KEY_M;
    constexpr auto KEY_DEBUG_TOGGLE = KEY_F3;
    constexpr std::array KEYS_SHIFT = {KEY_LEFT_SHIFT, KEY_RIGHT_SHIFT};
    constexpr std::array KEYS_DRAG_LEFT = {KEY_LEFT, KEY_A};
    constexpr std::array KEYS_DRAG_UP = {KEY_UP, KEY_W};
    constexpr std::array KEYS_DRAG_RIGHT = {KEY_RIGHT, KEY_D};
    constexpr std::array KEYS_DRAG_DOWN = {KEY_DOWN, KEY_S};
    constexpr auto KEY_ZOOM_IN = KEY_RIGHT_BRACKET; // "+" on QWERTZ
    constexpr auto KEY_ZOOM_OUT = KEY_SLASH; // "-" on QWERTZ
    constexpr auto KEY_FOLLOW_NONE = 161; // "^" on QWERTZ

    constexpr double ORIGINAL_SCALING = 8e12;

    constexpr double ZOOM_FACTOR = 1.0797751623;
    // n-th root of 10 works well, because then ZOOM_FACTOR**n = 10 => nearly perfect zoom cycle (n = 30 here)

    // Browser wheel events report pixels; this many pixels count as one zoom step
    inline constexpr double WEB_WHEEL_PIXELS_PER_ZOOM_STEP = 12.5;

    // Orbit trails are sampled dynamically (no stored periods):
    // A body gets a new sample once its velocity direction, relative to its current host from the hierarchy (roots: inertial),
    // has turned by 2pi / ORBIT_POINTS_PER_REVOLUTION
    // Circular orbit -> that many points per revolution
    // eccentric -> denser near periapsis
    // unbound -> dense near closest approach
    // The max gap bounds nearly straight motion; Memory & per-frame cost scale with ORBIT_MAX_POINTS per body (~ORBIT_TAIL_REVOLUTIONS revolutions)
    constexpr int ORBIT_POINTS_PER_REVOLUTION = 1'024;
    constexpr double ORBIT_TAIL_REVOLUTIONS = 10;
    constexpr std::size_t ORBIT_MAX_POINTS = static_cast<std::size_t>(ORBIT_TAIL_REVOLUTIONS * ORBIT_POINTS_PER_REVOLUTION);
    constexpr double ORBIT_MAX_SAMPLE_GAP_SECONDS = 365.0 * 86'400;

    // Coarse, long-lived positions used only to reconstruct a moving center for old, distant orbit samples
    // ~260 years (~ 1.05 Pluto orbits at the default masses) keeps complete outer-planet trails available without retaining every moon's high-frequency history for centuries
    constexpr int ORBIT_CENTER_REFERENCE_POINTS_PER_YEAR = 64;
    constexpr double ORBIT_CENTER_REFERENCE_YEARS = 260;

    constexpr bool CLEAR_ORBITS_AFTER_POSITION_EDIT = true;

    constexpr float CUSTOM_BODY_RADIUS_2D = 5.0f; // "Large body" schematic class (analyze.py schematic_radii)
    constexpr float CUSTOM_BODY_RADIUS_3D = 0.01f; // = radius_2d * 0.002
    constexpr Color CUSTOM_BODY_DEFAULT_COLOR = {255, 77, 77, 255};

    constexpr double GRAVITATIONAL_CONSTANT = 6.6743e-11; // m^3 / (kg * s^2) // TODO: Make this changeable

    constexpr int INITIAL_WINDOW_HEIGHT = 900;
    constexpr int INITIAL_WINDOW_WIDTH = 900;

    constexpr int MIN_WINDOW_HEIGHT = 600;
    constexpr int MIN_WINDOW_WIDTH = 800;

    constexpr int GRID_SPACING = 90;
    constexpr int WINDOW_MARGIN = 1 * GRID_SPACING;

    inline double SCALING = ORIGINAL_SCALING;
    constexpr double MIN_SCALING_M = 1.0;
    constexpr double MAX_SCALING_M = 1e30;
    constexpr double MIN_RELATIVE_VIEW_SCALE = 1e-10; // => ~1e6 ULPs (gap between neighbouring doubles) across the view

    constexpr double WORLD_UNIT_METERS = 1e12;

    constexpr float DEFAULT_CAM_AZIMUTH = 45.0f * DEG2RAD;
    constexpr float DEFAULT_CAM_ELEVATION = 35.0f * DEG2RAD;
    constexpr float DEFAULT_CAM_DISTANCE = 25.0f;
    constexpr bool DEFAULT_VIEW_3D = false;

    constexpr float DRAG_SENSITIVITY = 0.01;
    constexpr float ZOOM_3D_FACTOR = 1.0717734625362931;

    constexpr double SECONDS_PER_YEAR = 86'400 * 365;

    constexpr int TARGET_FPS = 60;

    // Shared
    inline std::mutex snapshot_lock; // held only for the pointer swap (nanoseconds)
    inline std::shared_ptr<const ui_data::RenderSnapshot> latest_snapshot;
    // produced by simulation thread, read by renderer thread

    inline PausableTimer timer;
    inline std::atomic<step_t> steps_simulated = 0;
    inline std::atomic republish_needed = false;

    inline ImFont* imgui_ui_font;
    inline ImFont* imgui_ui_font_small;

    inline constexpr std::size_t NO_BODY_SELECTED = NUM_CELESTIAL_BODIES;
    inline constexpr std::uint64_t NO_BODY_ID = std::numeric_limits<std::uint64_t>::max();

    inline std::atomic<std::size_t> center_celestial_body_index = 0; // 0 -> sun
    inline std::array<std::atomic<bool>, NUM_CELESTIAL_BODIES> planet_info_display_index{};

    [[nodiscard]] inline bool is_planet_info_selected(const std::size_t i) {
        return planet_info_display_index[i].load();
    }

    inline void highlight_planet_info(const std::size_t i) {
        planet_info_display_index[i].store(true);
    }

    inline void unhighlight_planet_info(const std::size_t i) {
        planet_info_display_index[i].store(false);
    }
}

namespace runtime_config {
    enum class BodySet {
        all,
        planets,
        dwarf,
        planet_systems,
    };

    enum class InteractionSet {
        full,
        no_moon_moon,
        same_system_moons,
        local_moon_systems,
        parent_sun_only
    };

    extern str invocation_command;
    extern bool exit_immediately;
    extern bool headless;
    extern int time_step;
    extern double half_dt_squared;
    extern double half_dt;
    extern str time_step_string;

    extern double target_total_simulation_time; // years; <= 0 unlimited
    extern std::atomic<double> target_simulation_speed; // years per second; <= 0 unlimited
    extern std::optional<step_t> target_steps;

    extern std::optional<std::filesystem::path> csv_path;
    extern std::optional<int> sample_csv_data_every_seconds;
    extern std::optional<step_t> sample_csv_data_every_steps;
    extern bool csv_live;

    extern bool use_j2;

    extern bool use_simd;

    extern BodySet body_set;
    extern InteractionSet interaction_set;

    [[nodiscard]] const char* body_set_name();

    [[nodiscard]] const char* interaction_set_name();

    void update_body_set(CelestialBodies<NUM_CELESTIAL_BODIES, NUM_CATALOG_BODIES>& celestial_bodies);

    extern std::size_t enabled_celestial_bodies;

    template <typename T>
    struct ParseRes {
        T val;
        int err;
    };

    ParseRes<double> parse_double(const str& argument_name, int i, int argc, char* argv[]);

    ParseRes<int> parse_int(const str& argument_name, int i, int argc, char* argv[]);

    ParseRes<str> parse_str(const str& argument_name, int i, int argc, char* argv[]);

    int parse_cli_args(int argc, char* argv[],
                       CelestialBodies<NUM_CELESTIAL_BODIES, NUM_CATALOG_BODIES>& celestial_bodies);

    void set_time_step_string();
}
