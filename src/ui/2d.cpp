#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <imgui.h>
#include <memory>
#include <raylib.h>
#include <vector>

#include <optional>
#include "orbital_elements.hpp"
#include "screen_utils.hpp"
#include "time_units.hpp"
#include "ui.hpp"

// 2d only

namespace {
    using namespace ui_data;
    using namespace ui_helpers;

    double body_radius_pixels_2d(const RenderSnapshot::Body& body) {
        const double marker_radius = body.radius_2d * ui_config::marker_scale;

        if (ui_config::body_size_mode == ui_config::BodySizeMode::schematic) return marker_radius;

        const double pixels_per_meter = get_viewport_2d().pixels_per_meter;

        switch (ui_config::body_size_mode) {
            case ui_config::BodySizeMode::physical:
                return body.physical_radius_m * pixels_per_meter;
            case ui_config::BodySizeMode::physical_with_markers:
                return std::max(
                    body.physical_radius_m * pixels_per_meter,
                    marker_radius
                );
            default: return 0; // Never gets reached anyways
        }
    }

    void draw_ui_2d(const std::shared_ptr<const RenderSnapshot>& snap) {
        const auto [viewport_width, viewport_height, pixels_per_meter] = get_viewport_2d();

        const Vec2 offset = ui_config::get_2d_offset(snap);

        // Both axes use the same number of meters per grid interval.
        const double step_x = config::GRID_SPACING / pixels_per_meter;
        const double step_y = step_x;

        const double half_width_m = viewport_width / (2.0 * pixels_per_meter);

        const double half_height_m = viewport_height / (2.0 * pixels_per_meter);

        const double min_x = offset.x - half_width_m;
        const double max_x = offset.x + half_width_m;
        const double min_y = offset.y - half_height_m;
        const double max_y = offset.y + half_height_m;

        if (!std::isfinite(min_x) || !std::isfinite(max_x) || !std::isfinite(min_y) || !std::isfinite(max_y)) return;

        // -> largest_coordinate is finite and > 0 (thanks to the zoom clamp)
        const double largest_coordinate = std::max({
            std::abs(min_x), std::abs(max_x),
            std::abs(min_y), std::abs(max_y)
        });

        // Above 2^53, double can no longer represent every possible consecutive grid index
        constexpr double MAX_EXACT_GRID_INDEX = 0x1p53;
        if (largest_coordinate / step_x > MAX_EXACT_GRID_INDEX) return;

        const int axis_exponent = static_cast<int>(std::floor(std::log10(largest_coordinate)));

        const double axis_unit_m = std::pow(10.0, axis_exponent);
        const str scaling_string = to_power_of10(axis_unit_m);

        // first_k_(x | y) could only be summarized into 1 if
        // viewport_width == viewport_height and view_offset_m.x == view_offset_m.y always holds
        const auto first_k_x = static_cast<long long>(std::ceil(min_x / step_x));
        const auto last_k_x = static_cast<long long>(std::floor(max_x / step_x));
        const auto first_k_y = static_cast<long long>(std::ceil(min_y / step_y));
        const auto last_k_y = static_cast<long long>(std::floor(max_y / step_y));

        constexpr float thick = 1.5;
        const Color color = Fade(DARKGRAY, 0.35f);

        // Grid, axes & labels
        for (auto k = first_k_x; k <= last_k_x; k++) {
            const double world_x = static_cast<double>(k) * step_x;

            const auto screen_x = to_raylib(
                Vec3{world_x, 0.0, 0.0},
                ui_config::get_2d_offset(snap)
            ).x;

            DrawLine(
                Vec2{screen_x, config::WINDOW_MARGIN},
                Vec2{screen_x, static_cast<double>(GetScreenHeight() - config::WINDOW_MARGIN)},
                thick,
                color
            );

            const double label_value = world_x / axis_unit_m;

            // Keep labels away from the viewport corners
            if (screen_x > config::WINDOW_MARGIN + 20 &&
                screen_x < static_cast<float>(GetScreenWidth()) - config::WINDOW_MARGIN - 20) {
                draw_imgui_centered_text(
                    round_to_hundreds(label_value),
                    Vec2{screen_x, static_cast<double>(GetScreenHeight() - config::WINDOW_MARGIN + 25)},
                    0,
                    20,
                    BLACK
                );
            }
        }

        for (auto k = first_k_y; k <= last_k_y; k++) {
            const double world_y = static_cast<double>(k) * step_y;

            const auto screen_y = to_raylib(
                Vec3{0.0, world_y, 0.0},
                ui_config::get_2d_offset(snap)
            ).y;

            DrawLine(
                Vec2{config::WINDOW_MARGIN, screen_y},
                Vec2{static_cast<double>(GetScreenWidth() - config::WINDOW_MARGIN), screen_y},
                thick,
                color
            );

            const double label_value = world_y / axis_unit_m;

            // Keep labels away from the viewport corners
            if (screen_y > config::WINDOW_MARGIN + 20 &&
                screen_y < static_cast<float>(GetScreenHeight()) - config::WINDOW_MARGIN - 20) {
                draw_imgui_centered_text(
                    round_to_hundreds(label_value),
                    Vec2{config::WINDOW_MARGIN - 25, screen_y},
                    0,
                    20,
                    BLACK
                );
            }
        }

        draw_imgui_centered_text(
            std::format("Y Position ({} m)", scaling_string),
            {static_cast<double>(config::WINDOW_MARGIN) / 2 - 20, static_cast<double>(GetScreenHeight()) / 2},
            270,
            24,
            BLACK
        );

        draw_imgui_centered_text(
            std::format("X Position ({} m)", scaling_string),
            {
                static_cast<double>(GetScreenWidth()) / 2,
                GetScreenHeight() - static_cast<double>(config::WINDOW_MARGIN) / 2 + 20
            },
            0,
            24,
            BLACK
        );
    }

    void draw_viewport_borders_2d() {
        constexpr auto margin = static_cast<float>(config::WINDOW_MARGIN);

        ImGui::GetBackgroundDrawList()->AddRect(
            {margin, margin},
            {
                static_cast<float>(GetScreenWidth()) - margin,
                static_cast<float>(GetScreenHeight()) - margin
            },
            to_imgui_color(BLACK),
            0.0f,
            ImDrawFlags_None,
            2.0f
        );
    }

    void draw_planets_2d(const std::shared_ptr<const RenderSnapshot>& snap) {
        const std::optional<std::size_t> hovered_body_i = pick_body_at_mouse_2d(snap);

        // Draw moons first, then planets
        for (const bool draw_moons : {true, false}) {
            // snap->bodies positions are already relative to the center body (see publish_snapshot)
            for (std::size_t i = 0; i < snap->bodies.size(); i++) {
                if (is_moon(*snap, i) != draw_moons) continue;

                const auto& body = snap->bodies[i];
                if (!body || !body->rendering_visible || !body->color) continue;

                const double radius_px = body_radius_pixels_2d(*body);
                const Vector2 pos = to_raylib(body->relative_position, ui_config::get_2d_offset(snap));

                if (!circle_intersects_viewport(pos, radius_px)) continue;

                DrawCircleV(pos, static_cast<float>(radius_px), *body->color);

                const Vector2 text_pos = {pos.x - 10, pos.y - 10};
                if (hovered_body_i && i == *hovered_body_i) {
                    draw_imgui_outlined_text(body->name, text_pos, 20, *body->color, {0, 0, 0, 125});
                }
            }
        }
    }

    bool clip_segment_2d(Vec3& start, Vec3& end, const std::shared_ptr<const RenderSnapshot>& snap) {
        // 2 simple inside_screen() checks aren't sufficient, example case:
        // start is outside on the left, end is outside on the top, and the line connecting them is partially inside the viewport
        // This is really visible when you zoom in very close into an orbit

        const Vec3 original_start = start;
        const Vec3 delta_vec = end - start;

        double t_enter = 0.0;
        double t_exit = 1.0;

        auto clip_axis = [&](const double origin, const double delta, const double minimum, const double maximum) {
            if (delta == 0.0) {
                // Parallel to these boundaries: entirely inside or outside.
                return origin >= minimum && origin <= maximum;
            }

            double t1 = (minimum - origin) / delta;
            double t2 = (maximum - origin) / delta;

            if (t1 > t2) std::swap(t1, t2);

            t_enter = std::max(t_enter, t1);
            t_exit = std::min(t_exit, t2);

            return t_enter <= t_exit;
        };

        const auto [width, height, pixels_per_meter] = get_viewport_2d();
        const Vec2 offset = ui_config::get_2d_offset(snap);

        const double half_width_m = width / (2.0 * pixels_per_meter);
        const double half_height_m = height / (2.0 * pixels_per_meter);

        if (!clip_axis(start.x, delta_vec.x, offset.x - half_width_m, offset.x + half_width_m) ||
            !clip_axis(start.y, delta_vec.y, offset.y - half_height_m, offset.y + half_height_m)) {
            return false;
        }

        start = original_start + delta_vec * t_enter;
        end = original_start + delta_vec * t_exit;

        return true;
    }

    void draw_orbits_2d(const std::shared_ptr<const RenderSnapshot>& snap) {
        ui_config::trail_segments_reduced_2d = 0;
        ui_config::trail_segments_submitted_2d = 0;

        if (!ui_config::draw_orbits) return;

        const double pixels_per_meter = get_viewport_2d().pixels_per_meter;

        struct Cache {
            std::shared_ptr<const RenderSnapshot> snapshot;
            double pixels_per_meter = 0.0;
            std::array<std::vector<std::size_t>, NUM_CELESTIAL_BODIES> indices;
        };

        static Cache cache;

        // Resizing or zooming can change the projected point spacing.
        if (cache.snapshot != snap || cache.pixels_per_meter != pixels_per_meter) {
            cache.snapshot = snap;
            cache.pixels_per_meter = pixels_per_meter;

            for (auto& indices : cache.indices) {
                indices.clear();
            }
        }

        constexpr double minimum_distance_px = 1.0;
        constexpr double minimum_distance_squared = minimum_distance_px * minimum_distance_px;
        const Vec2 offset = ui_config::get_2d_offset(snap);

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; ++i) {
            const auto& [points, color] = snap->orbits[i];

            // Moon = current hierarchy depth >= 2, not a fixed index range
            if (!ui_config::draw_moon_orbits && is_moon(*snap, i)) continue;

            if (!color || points.size() < 2 || !snap->bodies[i] || !snap->bodies[i]->rendering_visible) continue;

            auto& indices = cache.indices[i];

            // Build only for trails we actually need
            if (indices.empty()) {
                indices.push_back(0);

                for (std::size_t j = 1; j + 1 < points.size(); ++j) {
                    const Vec3& previous = points[indices.back()];
                    const Vec3& candidate = points[j];

                    const double dx = (candidate.x - previous.x) * pixels_per_meter;
                    const double dy = (candidate.y - previous.y) * pixels_per_meter;

                    if (dx * dx + dy * dy >= minimum_distance_squared) {
                        indices.push_back(j);
                    }
                }

                indices.push_back(points.size() - 1);
            }

            ui_config::trail_segments_reduced_2d += indices.size() - 1;

            const auto original_segment_count = static_cast<float>(points.size() - 1);

            for (std::size_t k = 1; k < indices.size(); ++k) {
                const std::size_t previous_index = indices[k - 1];
                const std::size_t current_index = indices[k];

                Vec3 start = points[previous_index];
                Vec3 end = points[current_index];

                // Keep clipping: reduced segments may cross the viewport
                // even when both endpoints are outside.
                if (!clip_segment_2d(start, end, snap)) continue;

                const float age = static_cast<float>(current_index) / original_segment_count;
                const float alpha = 0.10f + 0.70f * age;

                DrawLineEx(
                    to_raylib(start, offset),
                    to_raylib(end, offset),
                    1.5f,
                    Fade(*color, alpha)
                );

                ui_config::trail_segments_submitted_2d++;
            }
        }
    }

    void draw_create_ghost_2d(const std::shared_ptr<const RenderSnapshot>& snap) {
        const auto ghost = make_create_ghost(*snap);
        if (!ghost) return;

        const Color color = *ghost->color;
        const Vector2 pos = to_raylib(ghost->relative_position, ui_config::get_2d_offset(snap));
        const auto ghost_radius = static_cast<float>(body_radius_pixels_2d(*ghost));

        // Two-body trajectory around the reference (instantaneous conic, reference position = now)
        if (const auto conic = create_ghost_conic_section_path(*snap)) {
            const Vec3 host = snap->bodies[*ui_config::create_body_draft.reference_index]->relative_position;
            const Vec2 offset = ui_config::get_2d_offset(snap);
            const Color line = Fade(color, 0.6f);

            for (std::size_t i = 1; i < conic->samples.size(); i++) {
                Vec3 start = host + conic->samples[i - 1].position;
                Vec3 end = host + conic->samples[i].position;
                if (!clip_segment_2d(start, end, snap)) continue;
                DrawLineEx(to_raylib(start, offset), to_raylib(end, offset), 1.5f, line);
            }

            const double interval = conic->bound ? conic->orbital_period / 8.0 : conic->samples.back().time / 6.0;
            for (const auto& tick : conic_section_ticks(*conic, interval)) {
                const Vector2 p = to_raylib(host + tick.position, offset);
                if (!circle_intersects_viewport(p, ghost_radius)) continue;
                DrawCircleV(p, ghost_radius, ColorAlpha(color, 0.3f));
                draw_imgui_outlined_text(
                    "+" + time_units::format_duration(tick.time, 2),
                    {p.x + 5, p.y - 8},
                    18,
                    color,
                    {0, 0, 0, 125}
                );
            }
        }

        // Translucent fill + solid outline ("not real yet")
        DrawCircleV(pos, ghost_radius, ColorAlpha(color, 0.3f));
        DrawRing(pos, ghost_radius, ghost_radius + 1.5f, 0.0f, 360.0f, 48, color);

        // Velocity direction + physical length
        const Vec3& v = ui_config::create_body_draft.velocity;
        if (const double speed = std::hypot(v.x, v.y); speed > 0.0 && std::isfinite(speed)) {
            const Vec3 tip_m = ghost->relative_position + ui_config::create_body_draft.velocity * placement_tau(*snap);
            const Vector2 tip = to_raylib(tip_m, ui_config::get_2d_offset(snap));
            if (const float dx = tip.x - pos.x, dy = tip.y - pos.y; dx * dx + dy * dy > 4.0f) {
                DrawLineEx(pos, tip, 2.0f, color);
                DrawCircleV(tip, 3.0f, color); // Simple arrowhead; a triangle via DrawTriangle is optional polish
            }
        }

        draw_imgui_outlined_text(ghost->name + " (preview)", {pos.x - 10, pos.y - 10 - ghost_radius}, 18, color,
                                 {0, 0, 0, 125});
    }
}

// Shared 2d

std::optional<std::size_t> ui_helpers::pick_body_at_mouse_2d(const std::shared_ptr<const RenderSnapshot>& snap) {
    if (!snap) return std::nullopt;

    const auto [mx, my] = GetMousePosition();

    std::optional<std::size_t> best;
    float best_dist_sq = 0;

    for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
        const auto& body = snap->bodies[i];
        if (!body || !body->rendering_visible) continue;

        const auto [sx, sy] = to_raylib(body->relative_position, ui_config::get_2d_offset(snap));
        if (!std::isfinite(sx) || !std::isfinite(sy)) continue; // Overflowed/NaN state: Not clickable
        const float dx = mx - sx;
        const float dy = my - sy;
        const float dist_sq = dx * dx + dy * dy;

        const double hit_radius = std::max(body_radius_pixels_2d(*body),
                                           static_cast<double>(ui_config::MIN_CLICK_RADIUS_PX_2D));

        // If cursor is considered too far away from that celestial body, don't consider it
        if (dist_sq > hit_radius * hit_radius) continue;

        bool prefer_candidate = !best.has_value();

        if (best) {
            const bool candidate_is_moon = is_moon(*snap, i);
            const bool best_is_moon = is_moon(*snap, *best);

            // If candidate and best aren't the same type (moon vs. not moon)
            if (candidate_is_moon != best_is_moon) {
                // Prefer the candidate if it isn't a moon
                prefer_candidate = !candidate_is_moon;
            } else {
                // If candidate and best are the same type (both moons / both not moons)
                // Prefer the candidate if it is closer to the cursor
                prefer_candidate = dist_sq < best_dist_sq;
            }
        }

        if (prefer_candidate) {
            best = i;
            best_dist_sq = dist_sq;
        }
    }

    return best;
}

bool ui_helpers::mouse_on_create_ghost_2d(const std::shared_ptr<const RenderSnapshot>& snap) {
    const auto ghost = make_create_ghost(*snap);
    if (!ghost) return false;

    const auto [x, y] = to_raylib(ghost->relative_position, ui_config::get_2d_offset(snap));

    // same minimum hit radius as bodies
    const float r = std::max(static_cast<float>(body_radius_pixels_2d(*ghost)), 8.0f);
    const auto [mx, my] = GetMousePosition();
    return (mx - x) * (mx - x) + (my - y) * (my - y) <= r * r;
}

void ui_helpers::draw_2d(const std::shared_ptr<const RenderSnapshot>& snap) {
    if (snap) {
        draw_orbits_2d(snap);
        draw_planets_2d(snap);
        draw_create_ghost_2d(snap);

        double screen_width = GetScreenWidth();
        double screen_height = GetScreenHeight();

        draw_imgui_rectangle({0, 0}, {config::WINDOW_MARGIN, screen_height}, WHITE);
        draw_imgui_rectangle({0, 0}, {screen_width, config::WINDOW_MARGIN}, WHITE);
        draw_imgui_rectangle({0, screen_height - config::WINDOW_MARGIN}, {screen_width, screen_height}, WHITE);
        draw_imgui_rectangle({screen_width - config::WINDOW_MARGIN, 0}, {screen_width, screen_height}, WHITE);

        draw_toolbar(snap, false);
        draw_ui_2d(snap);
        draw_viewport_borders_2d();
        draw_legend(snap, false);
        draw_planet_info(snap, false);
    }
}
