module;

#include <algorithm>
#include <array>  // IWYU pragma: keep
#include <chrono>  // IWYU pragma: keep
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <imgui.h>
#include <optional>
#include <raylib.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

export module orbit.ui.shared;

export import orbit.config;
export import orbit.utils;
export import orbit.vectors;
export import orbit.ui.screen_utils;
export import orbit.simulation;

import orbit.celestial_bodies;
import orbit.hierarchy;
import orbit.orbital_elements;
import orbit.planet_visual;

export namespace ui_data {
    struct EditableDouble {
        double val = 0.0;
        bool editing = false;
        bool dirty = false; // contains an unsubmitted change
    };

    struct BodyEditState {
        EditableDouble physical_radius_m;
        EditableDouble mass;
        EditableDouble px, py, pz;
        EditableDouble vx, vy, vz;

        float color[3]{}; // Picker draft; Follows the snapshot unless the picker is being dragged
        bool color_active = false; // ColorEdit3 was active last frame
        str rename_buffer; // Only valid while the rename popup is open

        std::optional<std::size_t> reference_index;
    };

    inline std::array<BodyEditState, NUM_CELESTIAL_BODIES> edit_states{};
    inline std::array<bool, NUM_CELESTIAL_BODIES> was_open{};
    inline std::size_t next_window_slot = 0;
}

export namespace ui_config {
    inline Vec2 view_offset_2d_m;
    inline Vec3 view_offset_3d_m;
    inline bool panning_2d = false;
    inline bool panning_3d = false;
    inline Vector2 drag_last_mouse_px{}; // pointer position of the previous drag frame (touch-safe delta)
    inline std::size_t followed_celestial_body_index = config::NO_BODY;

    inline float cam_azimuth = config::DEFAULT_CAM_AZIMUTH; // 0
    inline float cam_elevation = config::DEFAULT_CAM_ELEVATION; // 35° shows 3D immediately
    inline float cam_distance = config::DEFAULT_CAM_DISTANCE; // radius in world units

    inline bool view_3d = false; // default; toggle with keybind / UI
    inline bool view_debug = false; // default; toggle with keybind
    inline bool legend_collapsed = false; // default; toggle with keybind / UI
    inline bool legend_collapse_requested = false; // helper

    inline std::array<std::chrono::steady_clock::time_point, NUM_CELESTIAL_BODIES> last_copied{};

    inline bool draw_moon_orbits = true; // default; toggle with keybind / UI
    inline bool draw_orbits = true; // default; toggle with keybind / UI

    // Inspector orbital elements: true = body + its current satellites (-> system barycenter), false = body alone
    inline bool orbit_use_system_barycenter = true;

    inline std::size_t trail_segments_reduced_2d = 0;
    inline std::size_t trail_segments_submitted_2d = 0;

    inline bool show_checkpoints = false;
    inline bool show_diagnostics = false;

    enum class BodySizeMode {
        schematic, // fixed celestial body size (schematic, radius_2d)
        physical, // fixed celestial body size (physical, physical_radius_m)
        physical_with_markers // adaptive; std::max(schematic, physical)
    };

    inline auto body_size_mode = BodySizeMode::physical_with_markers;

    inline float marker_scale = 1.0f;

    inline Vec2 get_2d_offset(const ui_data::RenderSnapshot& snap) {
        if (followed_celestial_body_index >= snap.bodies.size() || !snap.bodies[followed_celestial_body_index]
            || !snap.bodies[followed_celestial_body_index]->relative_position.is_finite())
            return view_offset_2d_m;
        const auto& pos = snap.bodies[followed_celestial_body_index]->relative_position;
        return {pos.x + view_offset_2d_m.x, pos.y + view_offset_2d_m.y};
    }

    inline Vec3 get_3d_offset(const ui_data::RenderSnapshot& snap) {
        if (followed_celestial_body_index >= snap.bodies.size() || !snap.bodies[followed_celestial_body_index]
            || !snap.bodies[followed_celestial_body_index]->relative_position.is_finite())
            return {};
        return snap.bodies[followed_celestial_body_index]->relative_position;
    }

    constexpr float CAMERA_FOVY = 45.0f;
    constexpr float MIN_CAM_DISTANCE = 1.0e-6f;
    constexpr float MAX_CAM_DISTANCE = 200.0f;

    // 3d schematic/marker radii pixels
    constexpr float PLANET_MIN_RADIUS_PX_3D = 4.0f;
    constexpr float PLANET_MAX_RADIUS_PX_3D = 10.0f;
    constexpr float MOON_MIN_RADIUS_PX_3D = 3.0f;
    constexpr float MOON_MAX_RADIUS_PX_3D = 7.5f;

    // 2d schematic/marker radii always uses radius_2d

    // keeps tiny planets clickable
    constexpr float MIN_CLICK_RADIUS_PX_2D = 8.0f;
    constexpr float MIN_CLICK_RADIUS_PX_3D = 12.0f;

    inline Model star_model{};
    inline constexpr auto STAR_BACKGROUND_PATH = "resources/8k_stars_milky_way.jpg";
    // Alternative: "resources/stars.jpg"
    inline Texture2D star_texture{};
    inline bool star_background_loaded = false;

    inline std::vector<PlanetVisual> body_textures;

    inline std::array<std::uint64_t, NUM_CELESTIAL_BODIES> seen_body_ids{};
    inline bool seen_body_ids_initialized = false;

    struct CreateBodyDraft {
        str name = "Body 1";
        double mass = 1e22; // kg
        double radius_m = 1e6; // m
        float color[3] = {
            static_cast<float>(config::CUSTOM_BODY_DEFAULT_COLOR.r) / 255.0f,
            static_cast<float>(config::CUSTOM_BODY_DEFAULT_COLOR.g) / 255.0f,
            static_cast<float>(config::CUSTOM_BODY_DEFAULT_COLOR.b) / 255.0f
        };
        std::optional<std::size_t> reference_index = 0; // Validated each frame like the inspector does
        Vec3 position{1e10, 1e10, 1e6}; // m, relative to the reference (absolute if None)
        Vec3 velocity{-1.3e5, 2.4e4, 1}; // m/s, relative to the reference

        std::optional<std::size_t> texture_id;
        // TODO: j2, equatorial_radii, pole_axes; also configurable in inspector etc.
    };

    inline bool show_create_body = false;
    inline CreateBodyDraft create_body_draft;
    inline std::uint64_t created_body_counter = 1; // For default names

    // Creating new bodies
    enum class BodyPlacementState {
        idle, armed, dragging
    };

    inline auto body_placement_state = BodyPlacementState::idle;
    inline CreateBodyDraft body_placement_backup; // Restored on cancel
    inline Vector2 placement_press_px{}; // To tell a click from a drag

    inline bool scene_context_menu_requested = false;
    inline Vec2 scene_context_menu_point_m{};
    inline std::optional<std::size_t> scene_context_menu_body;

    inline bool escape_consumed = false; // Set when a scene action used Escape this frame

    enum class DropKind {
        texture, state, unsupported
    };

    struct DroppedFile {
        str path;
        DropKind kind;
    };

    // Valid for one frame; window-specific consumers (texture rows) reset it when they take it
    inline std::optional<DroppedFile> dropped_file;

    // Adding new textures
    inline str texture_error; // Last load error, shown in the window that received the drop
    inline std::size_t texture_error_source = config::NO_BODY; // NO_BODY for creation panel
    inline constexpr auto TEXTURE_FILE_EXTENSIONS = ".png;.jpg;.jpeg;.bmp;.qoi;.gif";
    // Must match raylib's enabled loaders (config.h defaults + SUPPORT_FILEFORMAT_JPG in CMakeLists.txt)

    // Automatic camera fitting (on switching views or centering a body)
    inline std::optional<std::size_t> pending_camera_fit;

    // CSV/JSON Export, JSON import status
    struct FileStatus {
        str text;
        bool failed = false;
    };

    inline FileStatus csv_export_status, json_export_status, import_status;
}

export namespace ui_helpers {
    // Inline functions

    inline bool zoom_key_down(const bool zoom_in) {
#ifdef __EMSCRIPTEN__
        return EM_ASM_INT({return Module.heldKeys[$0] ? 1 : 0; }, zoom_in ? 0 : 1) != 0;
#else
        return IsKeyDown(zoom_in ? config::KEY_ZOOM_IN : config::KEY_ZOOM_OUT);
#endif
    }

    // Pointer movement since the last drag frame
    // GetMouseDelta() breaks on touch: a new touch teleports the cursor from the previous finger position, and that jump would be applied as a drag
    [[nodiscard]] inline Vector2 consume_drag_delta() {
        const Vector2 now = GetMousePosition();
        const Vector2 delta{.x = now.x - ui_config::drag_last_mouse_px.x, .y = now.y - ui_config::drag_last_mouse_px.y};
        ui_config::drag_last_mouse_px = now;
        return delta;
    }

    // Orbits something that itself orbits something (ex. Sun -> planet -> moon)
    [[nodiscard]] inline bool is_moon(const ui_data::RenderSnapshot& snap, const std::size_t i) {
        return depth(snap.hierarchy, i) >= 2;
    }

    [[nodiscard]] inline double measured_simulation_speed() {
        const double seconds = config::timer.seconds();
        return seconds > 0.0 ? simulated_years() / seconds : 0.0;
    }

    [[nodiscard]] inline ImU32 to_imgui_color(const Color color) {
        return IM_COL32(color.r, color.g, color.b, color.a);
    }

    [[nodiscard]] inline std::pair<Vec2, Vec2> center_button_coordinates() {
        return {
            {config::WINDOW_MARGIN + 4 * config::GRID_SPACING, config::WINDOW_MARGIN + 10},
            {config::WINDOW_MARGIN + 5.5 * config::GRID_SPACING, config::WINDOW_MARGIN + 30}
        };
    }

    [[nodiscard]] inline std::pair<Vec2, Vec2> copy_button_coordinates() {
        return {
            {config::WINDOW_MARGIN + 4 * config::GRID_SPACING, config::WINDOW_MARGIN + 30},
            {config::WINDOW_MARGIN + 5.5 * config::GRID_SPACING, config::WINDOW_MARGIN + 50}
        };
    }

    inline void DrawLine(const Vec2& start_pos, const Vec2& end_pos, const float thick, const Color color) {
        DrawLineEx(Vector2(static_cast<float>(start_pos.x), static_cast<float>(start_pos.y)),
                   Vector2(static_cast<float>(end_pos.x), static_cast<float>(end_pos.y)), thick, color);
    }

    inline std::size_t populated_body_count(const ui_data::RenderSnapshot& snap) {
        return static_cast<std::size_t>(std::ranges::count_if(
            snap.bodies,
            [](const auto& body) { return body.has_value(); }
        ));
    }

    [[nodiscard]] inline Color to_color(const float rgb[3]) {
        const auto channel = [](const float c) {
            return static_cast<unsigned char>(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f));
        };
        return {.r = channel(rgb[0]), .g = channel(rgb[1]), .b = channel(rgb[2]), .a = 255};
    }

    inline void to_float3(const Color c, float rgb[3]) {
        rgb[0] = static_cast<float>(c.r) / 255.0f;
        rgb[1] = static_cast<float>(c.g) / 255.0f;
        rgb[2] = static_cast<float>(c.b) / 255.0f;
    }

    // Inline Structs
    struct Pinch {
        bool active = false;
        double log_scale = 0.0; // ln(distance / previous distance): + = fingers apart = zoom in
        Vector2 center{}; // finger midpoint (logical px)
        Vector2 center_delta{}; // midpoint movement since the previous frame (two-finger pan)
    };

    // Two-finger gesture from raylib's touch points (web; desktop GLFW reports no multitouch)
    inline Pinch read_pinch() {
        static bool was_active = false;
        static float previous_distance = 0.0f;
        static Vector2 previous_center{};

        if (GetTouchPointCount() < 2) {
            was_active = false;
            return {};
        }

        const auto [ax, ay] = GetTouchPosition(0);
        const auto [bx, by] = GetTouchPosition(1);
        const float distance = std::hypot(ax - bx, ay - by);
        const Vector2 center{.x = (ax + bx) / 2.0f, .y = (ay + by) / 2.0f};

        Pinch pinch{.active = true, .center = center};
        if (was_active && previous_distance > 0.0f && distance > 0.0f) {
            // First frame only sets the reference
            pinch.log_scale = std::log(distance / previous_distance);
            pinch.center_delta = {.x = center.x - previous_center.x, .y = center.y - previous_center.y};
        }

        was_active = true;
        previous_distance = distance;
        previous_center = center;
        return pinch;
    }
}
