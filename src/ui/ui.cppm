module;

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <imgui.h>
#include <optional>
#include <raylib.h>
#include <rlImGui.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <imgui_internal.h>
#endif

export module orbit.ui;

export import orbit.ui.shared;
export import orbit.ui.generic_helpers;
export import orbit.ui.render_2d;
export import orbit.ui.render_3d;
export import orbit.ui.graphs;
export import orbit.ui.loading;
import orbit.ui.state_io;
import orbit.simulation;
import orbit.ui.windows;

namespace {
#ifdef __EMSCRIPTEN__
    struct TouchScroll {
        ImGuiID window_id = 0;
        ImVec2 press{};
        float start_scroll_y = 0.0f;
        bool dragging = false;
    };

    TouchScroll touch_scroll;

    // After submitting the widgets, we know which control accepted the press
    void begin_touch_scroll() {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        ImGuiWindow* window = g.HoveredWindow;
        if (!g.IO.MouseClicked[ImGuiMouseButton_Left] || !window || !window->Active || window->ScrollMax.y <= 0.0f) return;
        const ImVec2 press = g.IO.MouseClickedPos[ImGuiMouseButton_Left];
        if (!window->InnerClipRect.Contains(press) || !ImGui::IsWindowContentHoverable(window) ||
            (window->Flags & ImGuiWindowFlags_NoScrollWithMouse))
            return;

        if (g.ActiveId == 0) {
            if (g.HoveredId != 0) return;
            // A press in empty list space would otherwise start dragging the whole window at EndFrame
            ImGui::FocusWindow(window);
            ImGui::SetActiveID(window->ID, window);
        } else if (g.ActiveIdWindow != window || g.ActiveId != g.NavId || g.ActiveIdMouseButton != ImGuiMouseButton_Left) {
            // Rows take both button and navigation focus. Scrollbars and resize handles leave navigation focus alone
            // and text inputs and sliders handle the press without ButtonBehavior
            return;
        }
        touch_scroll = {window->ID, press, window->Scroll.y};
    }

    // Before submitting the widgets, cancel a swipe's release before a Selectable can close its popup
    void update_touch_scroll(const bool canceled) {
        if (touch_scroll.window_id == 0) return;
        ImGuiContext& g = *ImGui::GetCurrentContext();
        ImGuiWindow* window = ImGui::FindWindowByID(touch_scroll.window_id);
        if (!window || !window->WasActive || g.IO.MouseClicked[ImGuiMouseButton_Left]) {
            touch_scroll = {};
            return;
        }

        constexpr float SWIPE_THRESHOLD = 8.0f; // Logical pixels
        const float dy = g.IO.MousePos.y - touch_scroll.press.y;
        if (std::abs(dy) >= SWIPE_THRESHOLD && std::abs(dy) > std::abs(g.IO.MousePos.x - touch_scroll.press.x)) {
            touch_scroll.dragging = true;
        }
        if (touch_scroll.dragging || canceled) {
            if (g.ActiveIdWindow == window) ImGui::ClearActiveID();
            if (g.IO.MouseDown[ImGuiMouseButton_Left]) {
                ImGui::SetKeyOwner(ImGuiKey_MouseLeft, window->ID, ImGuiInputFlags_LockUntilRelease);
            } else {
                // Consume this release while leaving the very next press available to another control
                ImGui::SetKeyOwner(ImGuiKey_MouseLeft, ImGuiKeyOwner_NoOwner, ImGuiInputFlags_LockThisFrame);
            }
            if (!canceled) ImGui::SetScrollY(window, std::clamp(touch_scroll.start_scroll_y - dy, 0.0f, window->ScrollMax.y));
        }
        if (canceled || !g.IO.MouseDown[ImGuiMouseButton_Left]) {
            if (g.ActiveId == window->ID) ImGui::ClearActiveID();
            touch_scroll = {};
        }
    }

    // On-screen keyboard bridge (web/shell.html): Pull typed text/keys from the hidden <input> into ImGui
    void forward_on_screen_keyboard() {
        ImGuiIO& io = ImGui::GetIO();

        int c;
        // @formatter:off
        while ((c = EM_ASM_INT({return Module.pendingChars.length ? Module.pendingChars.shift() : 0; })) != 0) {
            // @formatter:on
            io.AddInputCharacter(static_cast<unsigned int>(c));
        }

        int k;
        // @formatter:off
        while ((k = EM_ASM_INT({return Module.pendingKeys.length ? Module.pendingKeys.shift() : 0; })) != 0) {
            // @formatter:on
            const ImGuiKey key = k == 1 ? ImGuiKey_Backspace : k == 2 ? ImGuiKey_Enter : ImGuiKey_Escape;
            io.AddKeyEvent(key, true); // ImGui's event queue trickles press/release over frames
            io.AddKeyEvent(key, false);
        }

        // Publish for the touchend handler; hide the keyboard when the field closes
        static bool was_wanted = false;
        const bool wanted = io.WantTextInput;
        // @formatter:off
        EM_ASM({Module.wantTextInput = !!$0; }, wanted);
        if (was_wanted && !wanted) EM_ASM({document.getElementById("ime").blur(); });
        // @formatter:on
        was_wanted = wanted;
    }
#endif

    // Last pointer was a finger (web/shell.html tracks pointerType). Touch gestures can synthesize right-button
    // events, so touch uses a double tap instead of right-click; a mouse on the same device keeps right-click
    bool touch_pointer() {
#ifdef __EMSCRIPTEN__
        // @formatter:off
        return EM_ASM_INT({ return Module.lastPointerType === "touch" ? 1 : 0; }) != 0;
        // @formatter:on
#else
        return false; // Desktop GLFW reports no touch
#endif
    }

    struct DoubleTap {
        double last_tap_time = -1.0; // Release time of the last short, still tap; -1 = none
        Vector2 last_tap_px{};
        Vector2 press_px{};
        bool press_consumed = false; // This press completed a double tap; Its release must not arm another
    };

    DoubleTap double_tap;

    constexpr double DOUBLE_TAP_SECONDS = 0.30;
    constexpr float DOUBLE_TAP_SLOP_PX = 24.0f; // A finger never lands on the same pixel twice

    float distance_px(const Vector2 a, const Vector2 b) {
        return std::hypot(a.x - b.x, a.y - b.y);
    }

    // True on the press of a second short tap near the first one; pans and pinches never count
    bool detect_double_tap() {
        const Vector2 pointer = GetMousePosition();

        if (GetTouchPointCount() >= 2) {
            double_tap.last_tap_time = -1.0; // A pinch is never part of a double tap
            return false;
        }

        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            double_tap.press_px = pointer;
            const bool second = double_tap.last_tap_time >= 0.0
                                && GetTime() - double_tap.last_tap_time <= DOUBLE_TAP_SECONDS
                                && distance_px(pointer, double_tap.last_tap_px) <= DOUBLE_TAP_SLOP_PX;
            double_tap.press_consumed = second;
            if (second) double_tap.last_tap_time = -1.0; // A third tap starts over
            return second;
        }

        if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) {
            // Only a still tap counts; The release of a pan or of a completed double tap does not
            const bool tap = !double_tap.press_consumed && distance_px(pointer, double_tap.press_px) <= DOUBLE_TAP_SLOP_PX;
            double_tap.last_tap_time = tap ? GetTime() : -1.0;
            double_tap.last_tap_px = pointer;
            double_tap.press_consumed = false;
        }

        return false;
    }

    // Cursor on the placement plane (snapshot-relative meters); z = ghost z
    std::optional<Vec3> cursor_placement_point(const ui_data::RenderSnapshot& snap) {
        const auto ghost = ui_helpers::create_ghost_preview_position(snap);
        if (!ghost) return std::nullopt; // Window closed, no origin, reference missing

        if (ui_config::view_3d) {
            // Ray-plane intersection with the horizontal plane through the ghost
            return ui_helpers::cursor_on_plane_3d(snap, ui_helpers::make_camera_3d(), ghost->z);
        }

        // 2D: the screen is the x/y plane; z is not visible, so keep the ghost's z
        const Vec2 p = screen_to_meters(GetMousePosition(), ui_config::get_2d_offset(snap));
        return Vec3{p.x, p.y, ghost->z};
    }

    void handle_placement_input(const ui_data::RenderSnapshot& snap) {
        using enum ui_config::BodyPlacementState;
        auto& state = ui_config::body_placement_state;

        if (state == idle) {
            // Press on the ghost: Drag its velocity directly (position stays)
            const bool on_ghost = ui_config::view_3d ? ui_helpers::mouse_on_create_ghost_3d(snap, ui_helpers::make_camera_3d()) : mouse_on_create_ghost_2d(snap);

            if (ui_config::show_create_body && IsWindowFocused() && !ImGui::GetIO().WantCaptureMouse && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && on_ghost) {
                ui_config::body_placement_backup = ui_config::create_body_draft; // Escape restores the old velocity
                ui_config::placement_press_px = GetMousePosition();
                state = dragging;
            }

            return;
        }

        // Leaving 2D, closing the window or losing focus ends placement
        if (!ui_config::show_create_body || !IsWindowFocused()) {
            ui_helpers::cancel_placement();
            return;
        }
        if (!ui_config::escape_consumed && !ImGui::GetIO().WantCaptureKeyboard && IsKeyPressed(KEY_ESCAPE)) {
            ui_config::escape_consumed = true;
            ui_helpers::cancel_placement();
            return;
        }

        const auto [mx, my] = GetMousePosition();
        const auto point = cursor_placement_point(snap);
        const bool in_viewport = ui_config::view_3d || // In 3D the entire window is the scene; don't check viewport
                                 (config::WINDOW_MARGIN <= mx && mx <= static_cast<float>(GetScreenWidth()) - config::WINDOW_MARGIN && config::WINDOW_MARGIN <= my && my <= static_cast<float>(GetScreenHeight()) - config::WINDOW_MARGIN);

        if (state == armed) {
            if (!ImGui::GetIO().WantCaptureMouse && in_viewport && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
                if (point && ui_helpers::set_draft_xy_from_snapshot_point(snap, {point->x, point->y})) {
                    ui_config::placement_press_px = {.x = mx, .y = my};
                    state = dragging;
                }
            }
            return;
        }

        // Dragging
        auto& draft = ui_config::create_body_draft;
        const float dx = mx - ui_config::placement_press_px.x;
        const float dy = my - ui_config::placement_press_px.y;
        const bool is_drag = dx * dx + dy * dy > 4.0f * 4.0f; // Under 4 px: a plain click

        if (is_drag && point) {
            // Measured from the ghost's current position: It moves with the reference while the sim runs
            if (const auto anchor = ui_helpers::create_ghost_preview_position(snap)) {
                const double tau = ui_helpers::placement_tau(snap);
                draft.velocity.x = (point->x - anchor->x) / tau;
                draft.velocity.y = (point->y - anchor->y) / tau;
            }
        } else {
            // Click only: Keep the previous velocity
            draft.velocity.x = ui_config::body_placement_backup.velocity.x;
            draft.velocity.y = ui_config::body_placement_backup.velocity.y;
        }

        // Release: Done, values stay in the draft
        if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) state = idle;
    }
}

export void UpdateDrawFrame() {
    using namespace ui_data;
    using namespace ui_helpers;

    const auto unsure_snap = simulation::latest_snapshot();

    if (!unsure_snap) {
        // In practice snap is never null; main.cpp publishes before the loop
        // This check just turns that into a guarantee

        BeginDrawing();
        ClearBackground(ui_config::view_3d ? BLACK : WHITE);
        EndDrawing(); // Polls events: Window stays responsive
        return;
    }

    const RenderSnapshot& snap = *unsure_snap;

#ifdef __EMSCRIPTEN__
    // Web keyboard inputs on touch-only displays
    forward_on_screen_keyboard();
#endif

    // Automatic camera fitting
    if (ui_config::pending_camera_fit && snap.center_index == *ui_config::pending_camera_fit) {
        if (ui_config::view_3d) {
            fit_camera_to_planetary_system_3d(snap, *ui_config::pending_camera_fit);
        }
        ui_config::pending_camera_fit.reset();
    }

    // Reset escape consumed
    ui_config::escape_consumed = false;

#ifdef __EMSCRIPTEN__
    arm_state_file_picker(false);
    receive_picked_state_file();
#endif

    // Handle dropped files
    receive_dropped_file();

    // Finished background decodes -> GPU (At most 1 per frame; needs the GL context, before BeginDrawing)
    poll_texture_uploads();

    BeginDrawing();
    rlImGuiBegin(); // Resolve capture at the current pointer position before handling scene gestures.
    const bool touch = touch_pointer();
#ifdef __EMSCRIPTEN__
    // @formatter:off
    const bool allow_touch_scroll = touch && IsWindowFocused() && !EM_ASM_INT({ return Module.touchScrollCanceled ? 1 : 0; });
    // @formatter:on
    update_touch_scroll(!allow_touch_scroll || !ImGui::IsMousePosValid());
#endif

    // Sync indices of bodies
    sync_body_identities(snap);

    // A followed body that became non-finite can't be followed (its Follow button is disabled too): Stop like "Stop following"
    const std::size_t followed_index = ui_config::followed_celestial_body_index;

    if (followed_index < snap.bodies.size() && snap.bodies[followed_index] && !snap.bodies[followed_index]->relative_position.is_finite()) {
        ui_config::followed_celestial_body_index = config::NO_BODY;
        reset_view_offsets();
    }

    // Some keybinds (0-9, KEY_FOLLOW_NONE)
    if (!ImGui::GetIO().WantCaptureKeyboard) {
        std::optional<std::size_t> new_center_i;

        if (IsKeyPressed(KEY_ZERO)) { new_center_i = 0; }
        if (IsKeyPressed(KEY_ONE)) { new_center_i = 1; }
        if (IsKeyPressed(KEY_TWO)) { new_center_i = 2; }
        if (IsKeyPressed(KEY_THREE)) { new_center_i = 3; }
        if (IsKeyPressed(KEY_FOUR)) { new_center_i = 4; }
        if (IsKeyPressed(KEY_FIVE)) { new_center_i = 5; }
        if (IsKeyPressed(KEY_SIX)) { new_center_i = 6; }
        if (IsKeyPressed(KEY_SEVEN)) { new_center_i = 7; }
        if (IsKeyPressed(KEY_EIGHT)) { new_center_i = 8; }
        if (IsKeyPressed(KEY_NINE)) { new_center_i = 9; }
        if (IsKeyPressed(config::KEY_FOLLOW_NONE)) { new_center_i = config::NO_BODY; }

        // Don't allow bodies that are invisible in rendering
        if (new_center_i && (*new_center_i == config::NO_BODY || (*new_center_i < snap.bodies.size() && snap.bodies[*new_center_i] && snap.bodies[*new_center_i]->rendering_visible))) {
            set_coordinate_origin(snap, *new_center_i);
        }
    }

    handle_placement_input(snap);

    const bool placing_body = ui_config::body_placement_state != ui_config::BodyPlacementState::idle;
    auto [mx, my] = GetMousePosition(); // Later modified to be used with pinch
    const bool in_viewport_2d =
        config::WINDOW_MARGIN <= mx && mx <= static_cast<float>(GetScreenWidth()) - config::WINDOW_MARGIN &&
        config::WINDOW_MARGIN <= my && my <= static_cast<float>(GetScreenHeight()) - config::WINDOW_MARGIN;

    // Scene create menu (2D): right-click with a mouse, double tap with a finger
    const bool double_tapped = touch && !ui_config::view_3d && detect_double_tap();
    const bool open_scene_menu = touch ? double_tapped : IsMouseButtonPressed(MOUSE_BUTTON_RIGHT);

    if (!ui_config::view_3d && !placing_body && !ImGui::GetIO().WantCaptureMouse && in_viewport_2d && open_scene_menu) {
        ui_config::scene_context_menu_requested = true;
        ui_config::scene_context_menu_point_m = screen_to_meters(GetMousePosition(), ui_config::get_2d_offset(snap));
        ui_config::scene_context_menu_body = pick_body_at_mouse_2d(snap);
    }

    // Cancel an existing gesture (3d drag)
    if (!ui_config::view_3d || !IsWindowFocused() || !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
        ui_config::panning_3d = false;
    }

    // Start only on a fresh press outside ImGui (3d drag)
    if (ui_config::view_3d && !placing_body && IsWindowFocused() &&
        !ImGui::GetIO().WantCaptureMouse &&
        IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
        !pick_body_at_mouse_3d(snap, make_camera_3d())) {
        ui_config::panning_3d = true;
        ui_config::drag_last_mouse_px = GetMousePosition();
    }

    // The second tap of a double tap opens the menu; it must not toggle the inspector the first tap opened
    if (!double_tapped && !placing_body && !ImGui::GetIO().WantCaptureMouse && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        std::optional<std::size_t> selected_body_i;

        if (ui_config::view_3d) {
            selected_body_i = pick_body_at_mouse_3d(snap, make_camera_3d());
        } else {
            selected_body_i = pick_body_at_mouse_2d(snap);
        }

        if (selected_body_i) {
            if (config::is_planet_info_selected(*selected_body_i)) {
                config::unhighlight_planet_info(*selected_body_i);
                was_open[*selected_body_i] = false;
            } else {
                config::highlight_planet_info(*selected_body_i);
            }

            // Request new info for DetailedBody
            config::republish_needed = true;
        }
    }

    if (!ImGui::GetIO().WantCaptureKeyboard && IsKeyPressed(config::KEY_RESET)) {
        reset_view();
    }

    if (!ImGui::GetIO().WantCaptureKeyboard && !get_step_progress().busy && IsKeyPressed(config::KEY_RESUME_AND_PAUSE)) {
        if (config::timer.is_running()) {
            config::timer.pause();

            // Last publish, so the UI is up-to-date
            config::republish_needed = true;
        } else {
            if (runtime_config::target_total_simulation_time < 0.0 || runtime_config::target_total_simulation_time > simulated_years()) {
                config::timer.resume();
            }
        }
    }

    if (!ImGui::GetIO().WantCaptureKeyboard && IsKeyPressed(config::KEY_3D_2D_TOGGLE)) {
        ui_config::view_3d = !ui_config::view_3d;
        cancel_camera_drag();

        if (ui_config::view_3d && snap.center_index != config::NO_BODY) {
            ui_config::pending_camera_fit = snap.center_index;
        }
    }

    if (!ImGui::GetIO().WantCaptureKeyboard && IsKeyPressed(config::KEY_LEGEND_TOGGLE)) {
        ui_config::legend_collapsed = !ui_config::legend_collapsed;
        ui_config::legend_collapse_requested = true;
    }

    if (!ImGui::GetIO().WantCaptureKeyboard && IsKeyPressed(config::KEY_ORBIT_TOGGLE)) ui_config::draw_orbits = !ui_config::draw_orbits;
    if (!ImGui::GetIO().WantCaptureKeyboard && IsKeyPressed(config::KEY_MOON_ORBIT_RENDERING_TOGGLE)) ui_config::draw_moon_orbits = !ui_config::draw_moon_orbits;
    if (!ImGui::GetIO().WantCaptureKeyboard && IsKeyPressed(config::KEY_DEBUG_TOGGLE)) ui_config::view_debug = !ui_config::view_debug;

#ifdef __EMSCRIPTEN__
    // Raw browser delta (pixels, + = down), drained every frame
    const double raw_wheel = EM_ASM_DOUBLE({const d = Module.wheelDeltaY; Module.wheelDeltaY = 0; return d; });
    const float wheel = static_cast<float>(-raw_wheel / config::WEB_WHEEL_PIXELS_PER_ZOOM_STEP);
#else
    const float wheel = GetMouseWheelMoveV().y;
#endif

    const float scroll = ImGui::GetIO().WantCaptureMouse ? 0.0f : wheel;

    // Two fingers: Zoom at the midpoint; the first finger must not keep panning/rotating
    const Pinch pinch = read_pinch();
    if (pinch.active) cancel_camera_drag();
    const bool pinch_ok = pinch.active && !ImGui::GetIO().WantCaptureMouse;

    if (pinch.active) {
        mx = pinch.center.x;
        my = pinch.center.y;
    } else {
        mx = GetMousePosition().x;
        my = GetMousePosition().y;
    }

    // Signed zoom amount this frame: + = in, - = out
    const bool keys_ok = !ImGui::GetIO().WantCaptureKeyboard;
    const double zoom_steps = std::clamp(static_cast<double>(scroll), -3.0, 3.0) // limit huge flicks
                              + (pinch_ok ? pinch.log_scale / std::log(config::ZOOM_FACTOR) : 0.0) // fingers track the scene 1:1
                              + (keys_ok && zoom_key_down(true) ? 1.0 : 0.0)
                              - (keys_ok && zoom_key_down(false) ? 1.0 : 0.0);
    const bool shift = std::ranges::any_of(config::KEYS_SHIFT, IsKeyDown);

    if (ui_config::panning_2d && (!IsWindowFocused() || !IsMouseButtonDown(MOUSE_BUTTON_LEFT) || ui_config::view_3d)) {
        ui_config::panning_2d = false;
    }

    if (ui_config::view_3d) {
        bool cam_turned = false;

        if (!ImGui::GetIO().WantCaptureKeyboard) {
            const float drag_summand = std::ranges::any_of(config::KEYS_SHIFT, IsKeyDown) ? config::DRAG_SENSITIVITY * 5 : config::DRAG_SENSITIVITY * 2;

            if (std::ranges::any_of(config::KEYS_DRAG_LEFT, IsKeyDown)) {
                ui_config::cam_azimuth += drag_summand;
                cam_turned = true;
            }
            if (std::ranges::any_of(config::KEYS_DRAG_UP, IsKeyDown)) {
                ui_config::cam_elevation += drag_summand;
                cam_turned = true;
            }
            if (std::ranges::any_of(config::KEYS_DRAG_RIGHT, IsKeyDown)) {
                ui_config::cam_azimuth -= drag_summand;
                cam_turned = true;
            }
            if (std::ranges::any_of(config::KEYS_DRAG_DOWN, IsKeyDown)) {
                ui_config::cam_elevation -= drag_summand;
                cam_turned = true;
            }
        }

        if (ui_config::panning_3d) {
            const auto [x, y] = consume_drag_delta();

            ui_config::cam_azimuth += x * config::DRAG_SENSITIVITY; // left/right = spin
            ui_config::cam_elevation += y * config::DRAG_SENSITIVITY; // up/down = tilt
            cam_turned = true;
        }

        if (cam_turned) {
            // Clamp
            constexpr float lim = 89.0f * DEG2RAD;
            ui_config::cam_elevation = std::clamp(ui_config::cam_elevation, -lim, lim);
        }

        if (zoom_steps != 0.0) {
            const double base = shift ? config::ZOOM_3D_FACTOR * config::ZOOM_3D_FACTOR : config::ZOOM_3D_FACTOR;
            // zoom_steps > 0 -> closer (divide), < 0 -> farther (multiply)
            ui_config::cam_distance *= static_cast<float>(std::pow(base, -zoom_steps));
        }

        ui_config::cam_distance = std::clamp(ui_config::cam_distance, ui_config::MIN_CAM_DISTANCE, ui_config::MAX_CAM_DISTANCE);
        if (!ImGui::GetIO().WantCaptureKeyboard && IsKeyPressed(config::KEY_RESET)) {
            reset_view();
        }
    } else {
        if (!double_tapped && !placing_body && !pinch.active && !ui_config::panning_2d && !ImGui::GetIO().WantCaptureMouse && // Currently not panning, ImGui doesn't consume mouse
            IsWindowFocused() && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && // Window focused & button is pressed
            !pick_body_at_mouse_2d(snap) && // Drag doesn't start on a celestial body
            config::WINDOW_MARGIN <= mx && mx <= static_cast<float>(GetScreenWidth()) - config::WINDOW_MARGIN && // Mouse is in viewport (x & y)
            config::WINDOW_MARGIN <= my && my <= static_cast<float>(GetScreenHeight()) - config::WINDOW_MARGIN) {
            ui_config::panning_2d = true;
            ui_config::drag_last_mouse_px = GetMousePosition();
        }

        if (ui_config::panning_2d) {
            const auto [dx, dy] = consume_drag_delta();
            const double pixels_per_meter = get_viewport_2d().pixels_per_meter;

            ui_config::view_offset_2d_m.x -= dx / pixels_per_meter;
            ui_config::view_offset_2d_m.y -= dy / pixels_per_meter;
        }

        // Two-finger pan: The scene follows the finger midpoint (same sign convention as mouse panning)
        if (pinch_ok) {
            const double pixels_per_meter = get_viewport_2d().pixels_per_meter;
            ui_config::view_offset_2d_m.x -= pinch.center_delta.x / pixels_per_meter;
            ui_config::view_offset_2d_m.y -= pinch.center_delta.y / pixels_per_meter;
        }

        if (zoom_steps != 0.0) {
            const bool zoom_in = zoom_steps > 0;
            const bool anchor_at_mouse = config::WINDOW_MARGIN <= mx && mx <= static_cast<float>(GetScreenWidth()) - config::WINDOW_MARGIN
                                         && config::WINDOW_MARGIN <= my && my <= static_cast<float>(GetScreenHeight()) - config::WINDOW_MARGIN;
            const Vec2 before = screen_to_meters({.x = mx, .y = my}, ui_config::get_2d_offset(snap));
            const double base = shift ? config::ZOOM_FACTOR * config::ZOOM_FACTOR : config::ZOOM_FACTOR;
            const double zoom_factor = std::pow(base, std::abs(zoom_steps));

            // Zoom changes the visible half-extent; clamped in both directions
            const double target = zoom_in ? config::SCALING / zoom_factor : config::SCALING * zoom_factor;

            // The view must stay much wider than one ULP (gap between neighbouring doubles) of the view center
            // Otherwise pans round away and grid lines snap to the double lattice
            const Vec2 center = ui_config::get_2d_offset(snap);
            const double precision_floor = std::max(std::abs(center.x), std::abs(center.y)) * config::MIN_RELATIVE_VIEW_SCALE;
            const double min_scaling = std::min(
                std::max(config::MIN_SCALING_M, precision_floor),
                config::MAX_SCALING_M // Keeps lo <= hi, std::clamp has undefined behavoir otherwise
            );
            config::SCALING = std::clamp(target, min_scaling, config::MAX_SCALING_M);

            if (anchor_at_mouse) {
                const Vec2 after = screen_to_meters({.x = mx, .y = my}, ui_config::get_2d_offset(snap));

                ui_config::view_offset_2d_m.x += before.x - after.x;
                ui_config::view_offset_2d_m.y += before.y - after.y;
            }
        }
    }

    ClearBackground(ui_config::view_3d ? BLACK : WHITE);

    if (ui_config::view_3d) {
        draw_3d(snap);
    } else {
        draw_2d(snap);
    }

    if (populated_body_count(snap) == 0) draw_empty_scene_overlay();

    if (ui_config::view_debug) draw_debug_overlay(snap);

    draw_checkpoint_window(snap, ui_config::view_3d);
    draw_diagnostics_window(snap, ui_config::view_3d);
    draw_graph_windows(snap, ui_config::view_3d);
    draw_create_body_window(snap, ui_config::view_3d);
    draw_scene_context_menu(snap, ui_config::view_3d);

#ifdef __EMSCRIPTEN__
    if (allow_touch_scroll&& GetTouchPointCount()== 1) begin_touch_scroll();
#endif
    rlImGuiEnd();

    // Reads this frame's back buffer, so: After the UI is drawn, before the buffer swap
    // -> Can use the drawn pixels to take screenshots correctly
    capture_pending_graph();

    EndDrawing();
}
