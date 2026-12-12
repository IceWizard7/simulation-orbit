module;

#include <algorithm> // TODO: NEEDED?
#include <array>  // IWYU pragma: keep
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <imgui.h>
#include <iostream>
#include <optional>
#include <raylib.h>
#include <rlgl.h>
#include <system_error>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

export module orbit.ui.generic_helpers;

import orbit.celestial_bodies;
import orbit.orbital_elements;
import orbit.ui.shared;

export namespace ui_helpers {
    // Absolute position of the snapshot's coordinate origin (zero for None), derived from the snapshot itself
    Vec3 snapshot_origin_absolute(const ui_data::RenderSnapshot& snap) {
        const std::size_t center_index = snap.center_index;

        return center_index < NUM_CELESTIAL_BODIES && snap.bodies[center_index] ? snap.bodies[center_index]->absolute_position : Vec3{0, 0, 0};
    }

    // Ghost position in the snapshot's frame (what renderers draw)
    std::optional<Vec3> create_ghost_preview_position(const ui_data::RenderSnapshot& snap) {
        if (!ui_config::show_create_body) return std::nullopt;

        const auto origin = snapshot_origin_absolute(snap);

        const auto& draft = ui_config::create_body_draft;

        if (draft.reference_index) {
            const auto& ref = snap.bodies[*draft.reference_index];
            return ref ? std::optional{ref->relative_position + draft.position} : std::nullopt;
        }

        return draft.position - origin;
    }

    // Sets draft.position.x/y so the ghost appears at the snapshot-frame point (x, y); z stays
    bool set_draft_xy_from_snapshot_point(const ui_data::RenderSnapshot& snap, const Vec2 point) {
        auto& draft = ui_config::create_body_draft;

        if (draft.reference_index) {
            const auto& ref = snap.bodies[*draft.reference_index];
            if (!ref) return false;
            draft.position.x = point.x - ref->relative_position.x; // ghost_rel = ref_rel + p  =>  p = point - ref_rel
            draft.position.y = point.y - ref->relative_position.y;
            return true;
        }

        const auto origin = snapshot_origin_absolute(snap);
        draft.position.x = point.x + origin.x; // ghost_rel = p - c  =>  p = point + c
        draft.position.y = point.y + origin.y;
        return true;
    }

    void cancel_placement() {
        if (ui_config::body_placement_state == ui_config::BodyPlacementState::idle) return;

        ui_config::create_body_draft = ui_config::body_placement_backup;
        ui_config::body_placement_state = ui_config::BodyPlacementState::idle;
    }
}

export namespace ui_helpers {
    std::optional<ui_data::RenderSnapshot::Body> make_create_ghost(const ui_data::RenderSnapshot& snap) {
        if (!ui_config::show_create_body) return std::nullopt;

        const auto& draft = ui_config::create_body_draft;
        const auto position = create_ghost_preview_position(snap);
        const auto origin = snapshot_origin_absolute(snap);
        if (!position) return std::nullopt;

        // Non-finite drafts (ex. "1e400") would project to inf/NaN pixels
        if (!(position->is_finite()) || !std::isfinite(draft.radius_m)) return std::nullopt;

        const auto* ref = draft.reference_index && snap.bodies[*draft.reference_index] ? &*snap.bodies[*draft.reference_index] : nullptr;

        return ui_data::RenderSnapshot::Body{
            .name              = draft.name,
            .relative_position = *position,
            .absolute_position = *position + origin,
            .velocity          = ref ? ref->velocity + draft.velocity : draft.velocity, // absolute, like real snapshot bodies
            .mass              = draft.mass,
            .physical_radius_m = std::max(0.0, draft.radius_m),
            .radius_2d         = config::CUSTOM_BODY_RADIUS_2D,
            .radius_3d         = config::CUSTOM_BODY_RADIUS_3D,
            .color             = to_color(draft.color),
            .rendering_visible = true,
        };
    }

    std::array<std::optional<PointMass>, NUM_CELESTIAL_BODIES> to_point_masses(const ui_data::RenderSnapshot& snap) {
        std::array<std::optional<PointMass>, NUM_CELESTIAL_BODIES> result;

        for (std::size_t k = 0; k < snap.bodies.size(); k++) {
            if (snap.bodies[k]) {
                result[k] = PointMass{snap.bodies[k]->absolute_position, snap.bodies[k]->velocity, snap.bodies[k]->mass};
            }
        }

        return result;
    }

    void cancel_camera_drag() {
        ui_config::panning_2d = false;
        ui_config::panning_3d = false;
        cancel_placement();
    }

    void reset_view_offsets() {
        ui_config::view_offset_2d_m = {};
        cancel_camera_drag();
    }

    void reset_view() {
        config::SCALING = config::ORIGINAL_SCALING;

        ui_config::followed_celestial_body_index = config::NO_BODY;
        reset_view_offsets();

        if (ui_config::view_3d) {
            // reset azimuth/elevation/distance to defaults
            ui_config::cam_azimuth = config::DEFAULT_CAM_AZIMUTH;
            ui_config::cam_elevation = config::DEFAULT_CAM_ELEVATION;
            ui_config::cam_distance = config::DEFAULT_CAM_DISTANCE;
        }
    }

    void set_coordinate_origin(const ui_data::RenderSnapshot& snap, const std::size_t index) {
        config::center_body_id.store(index < NUM_CELESTIAL_BODIES && snap.bodies[index] ? snap.bodies[index]->id : config::NO_BODY_ID);

        ui_config::pending_camera_fit = index != config::NO_BODY ? std::optional{index} : std::nullopt;

        ui_config::followed_celestial_body_index = config::NO_BODY;

        reset_view_offsets();
        config::republish_needed = true;
    }

#ifdef __EMSCRIPTEN__
    // Appends a download link to the #output panel; The user's click is the gesture Safari requires
    void append_download_link(const str& filename, const str_view contents, const char* mime_type, const str& label) {
        // @formatter:off
        EM_ASM({
            const bytes = HEAPU8.slice($0, $0 + $1); // SharedArrayBuffer -> copy (Blob rejects shared views)
            const link = document.createElement("a");
            link.href = URL.createObjectURL(new Blob([bytes], {type: UTF8ToString($3)})); // Not revoked: the link stays usable
            link.download = UTF8ToString($2);
            link.textContent = UTF8ToString($4);

            const out = document.getElementById("output");
            out.hidden = false;
            out.append("\n");
            out.appendChild(link);
        }, contents.data(), contents.size(), filename.c_str(), mime_type, label.c_str());
        // @formatter:on
    }
#endif

    // Desktop: Writes exports/<filename> and returns that path
    // Web: starts a browser download and returns the filename
    // returns std::nullopt if writing failed
    std::optional<str> save_user_file(const str& filename, const str_view contents, const char* mime_type) {
#ifdef __EMSCRIPTEN__
        // @formatter:off
        // HEAPU8 is a SharedArrayBuffer with pthreads; Blob rejects shared views, so slice() copies first
        EM_ASM({
    const bytes = HEAPU8.slice($0, $0 + $1);
            const link = document.createElement("a");
                   link.href = URL.createObjectURL(new Blob([bytes], {type: UTF8ToString($3)}));
                   link.download = UTF8ToString($2);
                   document.body.appendChild(link);
                   link.click();
                   link.remove();
                   setTimeout(()=> URL.revokeObjectURL(link.href), 1000);
               }, contents.data(), contents.size(), filename.c_str(), mime_type); return filename;
        // @formatter:on
#else
        std::error_code error;
        std::filesystem::create_directories("exports", error);
        if (error) return std::nullopt;

        const std::filesystem::path path = std::filesystem::path("exports") / filename;
        std::ofstream file(path, std::ios::binary);
        file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        file.close(); // Flushes the buffer; A failure here sets std::ofstream::failbit
        if (!file) return std::nullopt;

        return path.string();
#endif
    }

    // After a restore/import: Old drafts refer to a state that no longer exists
    void reset_editor_drafts() {
        for (auto& edit : ui_data::edit_states) {
            const auto reference = edit.reference_index;
            edit = {};
            edit.reference_index = reference;
        }

        cancel_camera_drag();
    }
}
