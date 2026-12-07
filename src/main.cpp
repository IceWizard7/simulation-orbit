#include <cstddef>
#include <imgui.h>
#include <implot.h>
#include <iostream>
#include <raylib.h>
#include <rlImGui.h>
#include <thread>

#include "celestial_bodies.hpp"
#include "config.hpp"
#include "force_pairs.hpp"
#include "planet_visual.hpp"
#include "simulation.hpp"
#include "ui.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <atomic>
#include <format>
#include <fstream>
#endif

namespace {
    std::jthread start_simulation_thread() {
        config::timer.resume();
        simulation::publish_snapshot();
        return std::jthread(simulation::simulate_cpu);
    }

    // Native: The whole run
    // Web: The worker part (finalize/print run on the main thread afterward)
    void simulate_headless() {
        config::timer.resume();

        while (config::steps_simulated.load() < *runtime_config::target_steps) {
            simulation::simulate_step();
        }

        config::timer.pause(); // In the worker, so frame latency doesn't count toward the runtime
    }

#ifdef __EMSCRIPTEN__
    void web_frame() {
        static std::jthread cpu_thread;
        if (cpu_thread.joinable()) {
            ui_helpers::UpdateDrawFrame();
        } else if (ui_helpers::draw_web_loading_frame()) {
            cpu_thread = start_simulation_thread();
        }
    }

    // Terminal-like modes (help, headless): Show the collected stdout instead of the canvas
    void show_output_panel() {
        // @formatter:off
        EM_ASM({ document.getElementById("output").hidden = false; });
        // @formatter:on
    }

    std::jthread headless_worker;
    std::atomic<bool> headless_done = false;

    void show_status(const str& text) {
        // @formatter:off
        EM_ASM({
            if (startupFailed) return; // Keep the first error visible
            const message = UTF8ToString($0);
            const status = document.getElementById("status");
            status.hidden = !message; // "" → hide the box instead of showing it empty
            status.textContent = message;
        }, text.c_str());
        // @formatter:on
    }

    void offer_headless_csv() {
        if (!runtime_config::csv_path) return;

        std::ifstream file(*runtime_config::csv_path, std::ios::binary);
        if (!file) return;

        const str contents{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const str name = runtime_config::csv_path->filename().string();

        ui_helpers::append_download_link(name, contents, "text/csv", std::format("Download {}", name));
    }

    void web_headless_frame() {
        if (!headless_done.load()) {
            const auto target = *runtime_config::target_steps;
            const auto done = config::steps_simulated.load();
            const int percent = target == 0 ? 100 : static_cast<int>(100.0 * static_cast<double>(done) / static_cast<double>(target));

            show_status(std::format("Simulating headlessly… {} %", percent));
            return;
        }

        headless_worker.join();
        emscripten_cancel_main_loop();
        show_status(""); // Hides the progress overlay

        // Main thread: stdout order stays deterministic, MEMFS without proxying
        const bool csv_ok = simulation::finalize_csv_output();
        simulation::print_final_state();
        if (csv_ok) offer_headless_csv();
    }

    void start_web_headless_run() {
        headless_worker = std::jthread([] {
            simulate_headless();
            headless_done.store(true);
        });

        emscripten_set_main_loop(web_headless_frame, 0, 1);
    }
#endif
}

int main(const int argc, char* argv[]) {
    const int err = runtime_config::parse_cli_args(argc, argv, simulation::celestial_bodies);
    if (err != 0) return err;

#ifdef __EMSCRIPTEN__
    if (runtime_config::exit_immediately || runtime_config::headless) show_output_panel();
#endif

    if (runtime_config::exit_immediately) return 0;

    if (runtime_config::body_set == runtime_config::BodySet::planet_systems) {
        simulation::apply_planet_systems_approximation();
    }

    force_pairs::initialize_all_pairs(simulation::celestial_bodies);
    force_pairs::set_interaction_set(simulation::planetary_systems);

    if (!simulation::initialize_csv_output()) return 1;
    simulation::initialize_orbit_sampling();
    simulation::reset_diagnostics_baseline();

    for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; ++i) {
        if (simulation::celestial_bodies.enabled[i]) {
            config::center_body_id = simulation::celestial_bodies.body_ids[i];
            break;
        }
    }

    if (runtime_config::headless) {
#ifdef __EMSCRIPTEN__
        start_web_headless_run(); // Doesn't return (simulate_infinite_loop = 1)
#else
        simulate_headless();
        const bool csv_output_succeeded = simulation::finalize_csv_output();
        simulation::print_final_state();
        return csv_output_succeeded ? 0 : 1;
#endif
    }

    ui_helpers::register_catalog_textures();

    // Save initial checkpoint (0)
    simulation::save_checkpoint();

    // Initial record of graph history
    simulation::graph_history.record(simulation::make_graph_sample());

    SetConfigFlags(FLAG_WINDOW_HIGHDPI | FLAG_MSAA_4X_HINT | FLAG_WINDOW_RESIZABLE);
    InitWindow(config::INITIAL_WINDOW_WIDTH, config::INITIAL_WINDOW_HEIGHT, "simulation-orbit");

#ifndef __EMSCRIPTEN__
    // Desktop only:Oon the web, raylib clamps innerWidth/innerHeight to this, so the canvas overflows small viewports (phones) and gets cut off
    SetWindowMinSize(config::MIN_WINDOW_WIDTH, config::MIN_WINDOW_HEIGHT);

    // Start filling the screen's usable area (minus menu bar/dock/taskbar); un-maximizing returns to the initial size
    MaximizeWindow();
#endif

    SetExitKey(KEY_NULL); // So Escape doesn't close the window, but rather dismisses other ImGui UI actions

#ifndef __EMSCRIPTEN__
    SetTargetFPS(config::TARGET_FPS); // Web: requestAnimationFrame paces frames; Raylib's wait would busy-spin the browser thread
#endif

    rlImGuiSetup(true);
    ImPlot::CreateContext();

#ifdef __EMSCRIPTEN__
    // Touch devices (coarse pointer): enlarge ImGui hit areas without changing the layout
    if (EM_ASM_INT({return matchMedia("(pointer: coarse)").matches ? 1 : 0; }) != 0) {
        ImGui::GetStyle().TouchExtraPadding = {6.0f, 6.0f};
    }
#endif

    // Keep global directional keyboard (ImGuiConfigFlags_NavEnableKeyboard) navigation disabled (causes weird behavior)
    // (ex. ImGui still wants keyboard & mice inputs for no reason)
    // Relevant tab selection (ex. between input fields) still works without this config flag.
    // We do sacrifice some functionality (ex. arrow keys in ImGui::Combo), but that's the better trade for now

    // Loading
    const ImGuiIO& io = ImGui::GetIO();
    config::imgui_ui_font = io.Fonts->AddFontFromFileTTF(
        "resources/JetBrainsMono-Regular.ttf",
        16.0f
    );
    config::imgui_ui_font_small = io.Fonts->AddFontFromFileTTF(
        "resources/JetBrainsMono-Regular.ttf",
        11.0f
    );

#ifdef __EMSCRIPTEN__
    emscripten_set_main_loop(web_frame, 0, 1);
#else
    if (ui_helpers::load_resources_with_progress()) {
        auto cpu_thread = start_simulation_thread();
        while (!WindowShouldClose()) {
            ui_helpers::UpdateDrawFrame();
        }

        cpu_thread.request_stop();
        config::timer.pause();
        cpu_thread.join();
    }
#endif

    // Unloading
    ui_helpers::discard_pending_textures(); // Waits for running decodes and frees their never-uploaded images
    for (PlanetVisual& visual : ui_config::body_textures) visual.unload_planet_visual();
    ui_helpers::unload_star_background();

    ImPlot::DestroyContext();
    rlImGuiShutdown();
    CloseWindow();
    std::cout << '\n';

    const bool csv_output_succeeded = simulation::finalize_csv_output();
    simulation::print_final_state();

    return !csv_output_succeeded;
}
