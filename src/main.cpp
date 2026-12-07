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
#endif

namespace {
    std::jthread start_simulation_thread() {
        config::timer.resume();
        simulation::publish_snapshot();
        return std::jthread(simulation::simulate_cpu);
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
#endif
}

int main(const int argc, char* argv[]) {
    const int err = runtime_config::parse_cli_args(argc, argv, simulation::celestial_bodies);
    if (err != 0) return err;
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
        config::timer.resume();

        while (config::steps_simulated.load() < *runtime_config::target_steps) {
            simulation::simulate_step();
        }

        config::timer.pause();
        const bool csv_output_succeeded = simulation::finalize_csv_output();
        simulation::print_final_state();
        return csv_output_succeeded ? 0 : 1;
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
