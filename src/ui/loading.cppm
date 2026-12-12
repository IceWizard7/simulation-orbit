module;

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>  // IWYU pragma: keep
#include <format>
#include <functional>
#include <future>
#include <iostream>
#include <optional>
#include <raylib.h>
#include <vector>  // IWYU pragma: keep

#ifdef __EMSCRIPTEN__
#include <cstring>
#include <emscripten/fetch.h>
#include <fstream>
#include <utility>
#endif

export module orbit.ui.loading;

import orbit.ui.shared;
import orbit.celestial_bodies;
import orbit.planet_visual;

// Startup resource loading: Textures are decoded (CPU, no GL) on decode threads and uploaded on the
// renderer thread, which owns the GL context, while a progress screen keeps the window responsive

export namespace ui_helpers {
    // Renderer thread only (GL): Star sphere from an already decoded image; the caller keeps ownership of `image`
    void upload_star_background(const Image& image) {
        if (ui_config::star_background_loaded) return;

        ui_config::star_model = LoadModelFromMesh(make_equirectangular_sphere_mesh(1.0f, 64, 128));
        ui_config::star_texture = image.data != nullptr ? LoadTextureFromImage(image) : Texture2D{};

        if (ui_config::star_texture.id == 0) {
            std::cerr << "Could not load star background.\n";
            UnloadModel(ui_config::star_model);
            ui_config::star_model = {};
            return;
        }

        GenTextureMipmaps(&ui_config::star_texture);
        SetTextureFilter(ui_config::star_texture, TEXTURE_FILTER_TRILINEAR); // smooth sampling between pixels
        SetMaterialTexture(
            &ui_config::star_model.materials[0],
            MATERIAL_MAP_ALBEDO,
            ui_config::star_texture
        );

        ui_config::star_background_loaded = true;
    }

    // Synchronous decode + upload
    void load_star_background() {
        const Image image = LoadImage(ui_config::STAR_BACKGROUND_PATH);
        upload_star_background(image);
        UnloadImage(image); // the GPU has its own copy now
    }

    void unload_star_background() {
        if (!ui_config::star_background_loaded) return;

        UnloadTexture(ui_config::star_texture);
        UnloadModel(ui_config::star_model);

        ui_config::star_texture = {};
        ui_config::star_model = {};
        ui_config::star_background_loaded = false;
    }
}

namespace {
    struct PendingTexture {
        std::size_t id;
        std::future<Image> decoded;
    };

    std::vector<PendingTexture> pending_textures; // Renderer thread only

    constexpr int MAX_TEXTURE_WIDTH = 4096; // GPU limit safety and VRAM

    // Decode thread: CPU only (decode + downscale), no GL
    Image decode_texture(const str& path) {
        Image image = LoadImage(path.c_str());

        if (image.data && image.width > MAX_TEXTURE_WIDTH) {
            ImageResize(&image, MAX_TEXTURE_WIDTH, image.height * MAX_TEXTURE_WIDTH / image.width);
        }
        return image;
    }

    struct LoadJob {
        str path;
        std::function<void(const Image&)> upload; // Renderer thread only (needs the GL context)
        std::uintmax_t bytes = 0; // progress weight: decode time ~ file size
        std::future<Image> decoded;
        bool done = false;

#ifdef __EMSCRIPTEN__
        emscripten_fetch_t* fetch = nullptr;
        std::uintmax_t downloaded = 0;
        bool size_known = false; // Bytes holds Content-Length (or the fallback 1)
        bool fetched = false; // Success or failure: Decode may start
#endif
    };

#ifdef __EMSCRIPTEN__
    void on_fetch_progress(emscripten_fetch_t* fetch) {
        auto& job = *static_cast<LoadJob*>(fetch->userData);
        if (fetch->totalBytes > 0) job.bytes = fetch->totalBytes;
        job.size_known = true;
        job.downloaded = fetch->dataOffset + fetch->numBytes;
    }

    // Success and error: No file in MEMFS -> LoadImage fails -> body stays untextured
    void on_fetch_done(emscripten_fetch_t* fetch) {
        auto& job = *static_cast<LoadJob*>(fetch->userData);
        if (fetch->status == 200 && fetch->numBytes > 0) {
            std::ofstream(job.path, std::ios::binary).write(fetch->data, static_cast<std::streamsize>(fetch->numBytes));
            job.bytes = fetch->numBytes;
        }
        job.downloaded = job.bytes;
        job.size_known = job.fetched = true;
        emscripten_fetch_close(fetch);
        job.fetch = nullptr;
    }
#endif

    std::vector<LoadJob> make_load_jobs() {
        std::vector<LoadJob> jobs;

        jobs.push_back({
            .path = ui_config::STAR_BACKGROUND_PATH, .upload = [](const Image& image) {
                ui_helpers::upload_star_background(image);
            }
        });

        for (auto& body_texture : ui_config::body_textures) {
            PlanetVisual& visual = body_texture;
            if (!visual.texture_path) continue;

            jobs.push_back({
                .path = *visual.texture_path, .upload = [&body_texture](const Image& image) {
                    body_texture.upload_planet_visual(image);
                }
            });
        }

        for (LoadJob& job : jobs) {
            std::error_code error;
            job.bytes = std::filesystem::file_size(job.path, error);
            if (error || job.bytes == 0) job.bytes = 1; // missing file: still counts as one finished step
        }

        return jobs;
    }

    void draw_centered_text(const Font& font, const str& text, const float y, const float size, const Color color) {
        const Vector2 extent = MeasureTextEx(font, text.c_str(), size, 0.0f);
        DrawTextEx(font, text.c_str(), {.x = (static_cast<float>(GetScreenWidth()) - extent.x) * 0.5f, .y = y}, size, 0.0f, color);
    }

    void draw_loading_frame(const Font& font, const float progress, const str& status_text) {
        // Recomputed every frame: MaximizeWindow() and user resizes change the size during loading
        const auto width = static_cast<float>(GetScreenWidth());
        const auto height = static_cast<float>(GetScreenHeight());
        const float center_x = width * 0.5f;
        const float center_y = height * 0.5f;

        ClearBackground(BLACK); // same as the 3D view

        // "Alive" indicator: keeps moving while a single large texture decodes and the bar can't advance
        constexpr float orbit_radius = 22.0f;
        const Vector2 star{.x = center_x, .y = center_y - 90.0f};
        const auto angle = static_cast<float>(GetTime() * 2.0);
        DrawRing(star, orbit_radius - 0.75f, orbit_radius + 0.75f, 0.0f, 360.0f, 64, {.r = 70, .g = 70, .b = 70, .a = 255});
        DrawCircleV(star, 6.0f, {.r = 255, .g = 230, .b = 40, .a = 255});
        DrawCircleV({.x = star.x + orbit_radius * std::cos(angle), .y = star.y + orbit_radius * std::sin(angle)}, 3.5f, {.r = 40, .g = 120, .b = 204, .a = 255});

        draw_centered_text(font, "simulation-orbit", center_y - 45.0f, 28.0f, RAYWHITE);

        // Progress bar
        const float bar_width = std::min(420.0f, width - 64.0f);
        constexpr float bar_height = 10.0f;
        const Rectangle bar{.x = center_x - bar_width * 0.5f, .y = center_y + 5.0f, .width = bar_width, .height = bar_height};
        DrawRectangleRounded(bar, 1.0f, 8, {.r = 40, .g = 40, .b = 40, .a = 255});

        if (progress > 0.0f) {
            const Rectangle fill{.x = bar.x, .y = bar.y, .width = std::max(bar_height, bar.width * std::clamp(progress, 0.0f, 1.0f)), .height = bar.height};
            DrawRectangleRounded(fill, 1.0f, 8, {.r = 40, .g = 120, .b = 204, .a = 255});
        }

        const int percent = static_cast<int>(std::lround(std::clamp(progress, 0.0f, 1.0f) * 100.0f));
        draw_centered_text(font, std::format("Loading textures... {:3}%", percent), center_y + 30.0f, 18.0f, {.r = 200, .g = 200, .b = 200, .a = 255});
        draw_centered_text(font, status_text, center_y + 54.0f, 14.0f, {.r = 120, .g = 120, .b = 120, .a = 255});
    }

    struct StartupLoader {
        std::vector<LoadJob> jobs = make_load_jobs();
        Font font{};
        bool own_font = false;
        std::size_t next_to_start = 0;
        std::size_t in_flight = 0;
        std::size_t finished = 0;
        std::uintmax_t total_bytes = 0;
        std::uintmax_t finished_bytes = 0;

        str shown_decode; // Last decode name, kept on screen briefly so fast decodes stay readable
        double shown_decode_until = 0.0;

        StartupLoader() {
#ifdef __EMSCRIPTEN__
            for (LoadJob& job : jobs) {
                emscripten_fetch_attr_t attr;
                emscripten_fetch_attr_init(&attr);
                std::strcpy(attr.requestMethod, "GET");
                attr.attributes = EMSCRIPTEN_FETCH_LOAD_TO_MEMORY;
                attr.onprogress = on_fetch_progress;
                attr.onsuccess = on_fetch_done;
                attr.onerror = on_fetch_done;
                attr.userData = &job;
                job.fetch = emscripten_fetch(&attr, job.path.c_str()); // Relative URL = next to index.html
            }
#else
            for (const LoadJob& job : jobs) total_bytes += job.bytes;
#endif

            // Load at the DPI-scaled pixel size and draw at the logical size, otherwise text is blurry on Retina displays
            const float dpi_scale = std::max(1.0f, GetWindowScaleDPI().y);
            font = LoadFontEx("resources/JetBrainsMono-Regular.ttf", static_cast<int>(std::lround(28.0f * dpi_scale)), nullptr, 0);
            own_font = font.texture.id != 0;
            if (own_font) {
                SetTextureFilter(font.texture, TEXTURE_FILTER_BILINEAR);
            } else {
                font = GetFontDefault();
            }
        }

        str status_text() {
            std::size_t downloading = 0;
            std::vector<str> decoding;
            for (const LoadJob& job : jobs) {
                if (job.done) continue;
#ifdef __EMSCRIPTEN__
                if (!job.fetched) {
                    downloading++;
                    continue;
                }
#endif
                if (job.decoded.valid()) decoding.push_back(std::filesystem::path(job.path).filename().string());
            }

            str text;
            if (!decoding.empty()) {
                shown_decode = "Decoding " + decoding.front();
                if (decoding.size() > 1) shown_decode += std::format(" (+{})", decoding.size() - 1); // Desktop: up to 3 in flight
                shown_decode_until = GetTime() + 0.4;
            }

            if (GetTime() < shown_decode_until) text = shown_decode;
            else if (downloading > 0) text = "Waiting for download"; // Network-bound: nothing to decode yet

            if (downloading > 0) {
                if (!text.empty()) text += " | ";
                text += std::format("{} download{} left", downloading, downloading == 1 ? "" : "s");
            }
            return text.empty() ? "Preparing" : text;
        }

        bool draw_next_frame() {
#ifdef __EMSCRIPTEN__
            constexpr std::size_t MAX_IN_FLIGHT = 1;
#else
            constexpr std::size_t MAX_IN_FLIGHT = 3;
#endif

            while (in_flight < MAX_IN_FLIGHT) {
#ifdef __EMSCRIPTEN__
                const auto it = std::ranges::find_if(jobs, [](const LoadJob& j) {
                    return j.fetched && !j.decoded.valid() && !j.done;
                });
                if (it == jobs.end()) break;
                LoadJob& job = *it;
#else
                if (next_to_start >= jobs.size()) break;
                LoadJob& job = jobs[next_to_start++];
#endif
                // launch::async: A deferred task would only run at get(), on the renderer thread
                job.decoded = std::async(std::launch::async, [path = job.path] { return LoadImage(path.c_str()); });
                in_flight++;
            }

            // Upload at most one finished image per frame: An 8k upload + mipmaps takes a noticeable moment
            for (LoadJob& job : jobs) {
                if (job.done || !job.decoded.valid()) continue;
                if (job.decoded.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;

                const Image image = job.decoded.get();
                job.upload(image); // Failed decode (empty image) logs inside and leaves the body untextured
                UnloadImage(image); // The GPU has its own copy now

                job.done = true;
                in_flight--;
                finished++;
                finished_bytes += job.bytes;
                break;
            }

#ifdef __EMSCRIPTEN__
            std::uintmax_t total = 0;
            std::uintmax_t downloaded = 0;
            bool all_known = true;
            for (const LoadJob& job : jobs) {
                total += job.bytes;
                downloaded += job.downloaded;
                all_known = all_known && job.size_known;
            }
            const double progress = all_known ? static_cast<double>(downloaded + finished_bytes) / (2.0 * static_cast<double>(std::max<std::uintmax_t>(total, 1))) : 0.0;
#else
            const double progress = static_cast<double>(finished_bytes) / static_cast<double>(std::max<std::uintmax_t>(total_bytes, 1));
#endif

            BeginDrawing(); // EndDrawing() polls events: The window stays responsive and closable
            draw_loading_frame(font, static_cast<float>(progress), status_text());
            EndDrawing();

            return finished == jobs.size();
        }

        ~StartupLoader() {
            for (LoadJob& job : jobs) {
#ifdef __EMSCRIPTEN__
                if (job.fetch) emscripten_fetch_close(job.fetch);
#endif
                if (job.decoded.valid()) UnloadImage(job.decoded.get());
            }

            if (own_font) UnloadFont(font);
        }
    };
}

export namespace ui_helpers {
#ifdef __EMSCRIPTEN__
    // Draw one startup frame. Returns true after presenting the last loading frame
    bool draw_web_loading_frame() {
        static std::optional<StartupLoader> loader{std::in_place};
        if (loader && loader->draw_next_frame()) loader.reset();
        return !loader.has_value();
    }
#else
    // Draw loading frames until all texture jobs finish or the window is closed
    bool load_resources_with_progress() {
        StartupLoader loader;
        while (!WindowShouldClose()) {
            if (loader.draw_next_frame()) return true;
        }
        return false;
    }
#endif

    void register_catalog_textures(CelestialBodies& bodies) {
        for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
            const auto& path = bodies.catalog_texture_paths[i];
            if (!bodies.enabled[i] || !path) continue;

            bodies.texture_ids[i] = ui_config::body_textures.size();
            ui_config::body_textures.push_back(PlanetVisual{.texture_path = *path});
        }
    }

    // Renderer thread only; Same path -> same ID; std::nullopt if the file can't be decoded/uploaded
    std::optional<std::size_t> register_custom_texture_file(const str& path) {
        for (std::size_t id = 0; id < ui_config::body_textures.size(); id++) {
            const auto& visual = ui_config::body_textures[id];
            // Loaded or still loading: reuse; a failed entry is retried as a new one
            if (visual.texture_path == path && !visual.failed) return id;
        }

        // Cheap synchronous check, so a missing file still fails immediately (drop error, import warning)
        if (!FileExists(path.c_str())) return std::nullopt;

        const std::size_t id = ui_config::body_textures.size();
        ui_config::body_textures.push_back(PlanetVisual{.texture_path = path}); // Placeholder: Drawn untextured until uploaded

#ifdef __EMSCRIPTEN__
        // Web: Synchronous (thread pool is sized for the simulation thread)
        Image image = decode_texture(path);
        ui_config::body_textures[id].upload_planet_visual(image);
        UnloadImage(image);
#else
        // launch::async: Deferred would decode on the renderer thread at get()
        pending_textures.push_back({.id = id, .decoded = std::async(std::launch::async, decode_texture, path)});
#endif

        return id;
    }

    void poll_texture_uploads() {
        // At most 1 upload per frame: An upload + mipmaps of a large image takes a noticeable moment
        for (auto it = pending_textures.begin(); it != pending_textures.end(); ++it) {
            if (it->decoded.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;

            const Image image = it->decoded.get();
            PlanetVisual& visual = ui_config::body_textures[it->id];
            visual.upload_planet_visual(image); // Empty image: logs and stays unloaded
            UnloadImage(image);

            pending_textures.erase(it);
            return;
        }
    }

    void discard_pending_textures() {
        // get() waits for running decodes; their images were never uploaded
        for (auto& pending : pending_textures) {
            UnloadImage(pending.decoded.get());
        }
        pending_textures.clear();
    }
}
